"""Run with python -m unittest discover -s scripts -p test_preview_grf.py."""

import contextlib
import io
import struct
import tempfile
import unittest
import zlib
from pathlib import Path

import preview_grf


def archive(version, records, body, count=None):
    fields = '<IIIBI' if version == 0x200 else '<IIIBQ'
    table = b''.join(name + b'\0' + struct.pack(fields, *values) for name, *values in records)
    packed = zlib.compress(table)
    if count is None:
        count = len(records)
    if version == 0x200:
        header = b'Master of Magic\0' + bytes(range(1, 15)) + struct.pack('<IIII', len(body), 17, count + 24, version)
        return header + body + struct.pack('<II', len(packed), len(table)) + packed
    header = b'Event Horizon\0c\0' + bytes(range(1, 15)) + struct.pack('<QII', len(body), count, version)
    return header + body + struct.pack('<III', 3, len(packed), len(table)) + packed + b'aux'


class PreviewGrfTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.source = root / 'data.grf'
        self.output = root / 'preview.grf'
        self.trace = root / 'trace.bin'
        self.trace.write_bytes(b'data/a\n')

    def test_native_tables_preserve_selected_bytes_and_add_room_once(self):
        name = b'Data\\\xb0\xa1.BMP'
        packed = zlib.compress(b'pixels', 0)
        aligned = packed + b'pad'
        second = self.trace.with_name('second.bin')
        second.write_bytes(b'data/\xb0\xa1.bmp\r\n' + name + b'\ndata/RO_LAB.gat\nmissing\nsealed\nlegacy\n')
        body = b'omit' + aligned + b'raw' + b'protected'
        records = [(b'omit', 4, 4, 4, 0, 0), (name, len(packed), len(aligned), 6, 1, 4),
                   (b'data\\a', 3, 3, 3, 0, 4 + len(aligned)), (b'sealed', 9, 9, 8, 0x81, len(body) - 9),
                   (b'legacy', 9, 9, 8, 3, len(body) - 9), (b'data\\ro_lab.gat', 4, 4, 4, 0, 0)]
        for version in (0x200, 0x300):
            with self.subTest(version=version):
                self.source.write_bytes(archive(version, records, body))
                warnings = io.StringIO()
                second.write_bytes(b'data/\xb0\xa1.bmp\r\n' + name + b'\ndata/RO_LAB.gat\nmissing\nsealed\nlegacy\n')
                with contextlib.redirect_stderr(warnings), self.assertRaisesRegex(ValueError, 'dependencies unavailable'):
                    preview_grf.build(self.source, [self.trace, second], self.output)
                self.assertFalse(self.output.exists())
                for missing in ('missing', 'sealed', 'legacy'):
                    self.assertIn(missing, warnings.getvalue())
                self.assertNotIn('ro_lab', warnings.getvalue().lower())
                second.write_bytes(b'data/\xb0\xa1.bmp\r\n' + name + b'\ndata/RO_LAB.gat\n')
                preview_grf.build(self.source, [self.trace, second], self.output)
                result = self.output.read_bytes()
                self.output.unlink()
                offset, count, actual = struct.unpack_from('<QII', result, 30)
                self.assertEqual(actual, version)
                pos = 46 + offset
                if version == 0x300:
                    self.assertEqual(result[:14], b'Event Horizon\0')
                    self.assertEqual(result[pos:pos + 4], bytes(4))
                    pos += 4
                    fields = struct.Struct('<IIIBQ')
                else:
                    self.assertEqual(result[:16], b'Master of Magic\0')
                    count -= 7
                    fields = struct.Struct('<IIIBI')
                length, size = struct.unpack_from('<II', result, pos)
                self.assertEqual(pos + 8 + length, len(result))
                table = zlib.decompress(result[pos + 8:])
                self.assertEqual(len(table), size)
                found = {}
                cursor = 0
                payload = 46
                for _ in range(count):
                    end = table.index(0, cursor)
                    path = table[cursor:end]
                    self.assertNotIn(path, found)
                    compressed, stored, original, flags, start = fields.unpack_from(table, end + 1)
                    cursor = end + 1 + fields.size
                    self.assertEqual(start + 46, payload)
                    found[path] = compressed, original, flags, result[payload:payload + stored]
                    payload += stored
                self.assertEqual(payload, offset + 46)
                self.assertEqual(cursor, size)
                self.assertEqual(found.pop(name), (len(packed), 6, 1, aligned))
                self.assertEqual(found.pop(b'data\\a'), (3, 3, 0, b'raw'))
                for path in preview_grf.ROOM.rglob('*'):
                    if path.is_file():
                        key = path.relative_to(preview_grf.ROOM.parent).as_posix().replace('/', '\\').encode('cp949')
                        compressed, original, flags, data = found.pop(key)
                        self.assertEqual((compressed, original, flags), (len(data), path.stat().st_size, 1))
                        self.assertEqual(zlib.decompress(data), path.read_bytes())
                self.assertFalse(found)

    def test_refuses_ambiguous_encrypted_or_invalid_archives(self):
        entry = (b'data\\a', 1, 1, 1, 0, 0)
        valid = archive(0x300, [entry], b'x')
        for data in (valid[:-1], archive(0x300, [entry], b'x', count=0),
                     archive(0x300, [entry, (b'DATA/A', 1, 1, 1, 0, 0)], b'x'),
                     archive(0x300, [entry, (b'__encryption.info', 1, 1, 1, 0, 0)], b'x'),
                     archive(0x300, [(b'data\\a', 1, 1, 1, 1, 1 << 32)], b'x'),
                     archive(0x200, [(b'data\\a', 2, 1, 1, 1, 0)], b'x')):
            with self.subTest(data=data):
                self.source.write_bytes(data)
                with self.assertRaises(ValueError):
                    preview_grf.build(self.source, [self.trace], self.output)
                self.assertFalse(self.output.exists())

    def test_never_overwrites_existing_files(self):
        self.source.write_bytes(archive(0x200, [(b'data\\a', 1, 1, 1, 0, 0)], b'x'))
        self.output.write_bytes(b'previous')
        for path in (self.source, self.trace, self.output):
            before = path.read_bytes()
            with self.assertRaises(FileExistsError):
                preview_grf.build(self.source, [self.trace], path)
            self.assertEqual(path.read_bytes(), before)
