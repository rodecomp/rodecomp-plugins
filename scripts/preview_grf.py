"""Build a local-only preview GRF from raw archive lookup traces. Do not distribute it."""

import argparse
import struct
import sys
import zlib
from pathlib import Path
from typing import BinaryIO, NamedTuple

ROOM = Path(__file__).resolve().parents[1] / 'previews' / 'room' / 'data'
HEADER = 46  # All offsets are relative to the end of the header.
V2, V3 = 0x200, 0x300
RECORD = {V2: struct.Struct('<IIIBI'), V3: struct.Struct('<IIIBQ')}
MAX_TABLE = 128 * 1024 * 1024


class Entry(NamedTuple):
    name: bytes
    packed: int
    aligned: int
    original: int
    flags: int
    offset: int


def key(name: bytes) -> bytes:
    return name.replace(b'/', b'\\').lower()


def read_exact(file: BinaryIO, size: int) -> bytes:
    data = file.read(size)
    if len(data) != size:
        raise ValueError('truncated GRF')
    return data


def read_table(file: BinaryIO) -> tuple[int, int, int, bytes]:
    header = read_exact(file, HEADER)
    offset, count, version = struct.unpack_from('<QII', header, 30)
    if version == V2 and header.startswith(b'Master of Magic\0'):
        offset, seed = struct.unpack_from('<II', header, 30)
        count -= seed + 7
    elif version != V3 or not header.startswith(b'Event Horizon\0'):
        raise ValueError('expected standard GRF 0x200 or 0x300')

    length = file.seek(0, 2)
    if HEADER + offset > length:
        raise ValueError('GRF table offset out of bounds')
    file.seek(HEADER + offset)
    auxiliary = int.from_bytes(read_exact(file, 4), 'little') if version == V3 else 0
    packed, size = struct.unpack('<II', read_exact(file, 8))
    if count < 0 or not count * (RECORD[version].size + 2) <= size <= MAX_TABLE:
        raise ValueError('invalid GRF table size or record count')
    if packed > MAX_TABLE or file.tell() + packed + auxiliary > length:
        raise ValueError('GRF table out of bounds')
    decoder = zlib.decompressobj()
    table = decoder.decompress(read_exact(file, packed), size + 1)
    if not decoder.eof or decoder.unused_data or len(table) != size:
        raise ValueError('invalid compressed GRF table')
    return version, offset, count, table


def select(file: BinaryIO, wanted: set[bytes]) -> tuple[int, list[Entry]]:
    version, limit, count, table = read_table(file)
    record = RECORD[version]
    selected = []
    seen = set()
    cursor = 0
    for _ in range(count):
        end = table.find(b'\0', cursor, cursor + 252)  # PakName::m_name includes the terminator.
        if end <= cursor or end + 1 + record.size > len(table):
            raise ValueError('invalid GRF record or name')
        name = table[cursor:end]
        cursor = end + 1 + record.size
        lookup = key(name)
        if lookup == b'__encryption.info':
            raise ValueError('encrypted GRF is not supported')
        if lookup not in wanted:
            continue
        if lookup in seen:
            raise ValueError(f'duplicate GRF dependency: {name!r}')
        seen.add(lookup)
        entry = Entry(name, *record.unpack_from(table, end + 1))
        if entry.flags not in (0, 1):
            print(f'warning: skipping protected or unsupported dependency {name!r} (flags {entry.flags:#x})',
                  file=sys.stderr)
            continue
        if (entry.offset + entry.aligned > limit or entry.packed > entry.aligned or
                entry.original > 0xffffffff - 8 or (entry.flags == 0 and entry.original > entry.aligned)):
            raise ValueError(f'invalid GRF data bounds for {name!r}')
        selected.append(entry)
    if cursor != len(table):
        raise ValueError('GRF table record count mismatch')
    for name in sorted(wanted - seen):
        print(f'warning: missing dependency {name!r}', file=sys.stderr)
    selected.sort(key=lambda entry: entry.offset)
    return version, selected


def write_grf(src: BinaryIO, dst: BinaryIO, version: int, entries: list[Entry], room: dict[bytes, Path]):
    record = RECORD[version]
    table = bytearray()
    dst.seek(HEADER)
    for entry in entries:
        table.extend(entry.name + b'\0')
        table.extend(record.pack(entry.packed, entry.aligned, entry.original, entry.flags, dst.tell() - HEADER))
        src.seek(HEADER + entry.offset)
        left = entry.aligned
        while left:
            chunk = read_exact(src, min(left, 1024 * 1024))
            dst.write(chunk)
            left -= len(chunk)
    for name, path in room.items():
        data = path.read_bytes()
        packed = zlib.compress(data)
        table.extend(name + b'\0')
        table.extend(record.pack(len(packed), len(packed), len(data), 1, dst.tell() - HEADER))
        dst.write(packed)

    offset = dst.tell() - HEADER
    count = len(entries) + len(room)
    compressed = zlib.compress(table)
    if version == V3:
        dst.write(struct.pack('<III', 0, len(compressed), len(table)))  # No auxiliary block.
        header = b'Event Horizon\0c\0' + bytes(range(1, 15)) + struct.pack('<QII', offset, count, version)
    else:
        dst.write(struct.pack('<II', len(compressed), len(table)))
        header = b'Master of Magic\0' + bytes(range(1, 15)) + struct.pack('<IIII', offset, 0, count + 7, version)
    dst.write(compressed)
    dst.seek(0)
    dst.write(header)


def build(source: Path, traces: list[Path], output: Path):
    wanted = set()
    for trace in traces:
        with trace.open('rb') as lines:
            for line in lines:
                name = line.rstrip(b'\r\n')
                if name:
                    wanted.add(key(name))

    room = {}
    room_keys = set()
    for path in sorted(ROOM.rglob('*')):
        if path.is_file():
            name = path.relative_to(ROOM.parent).as_posix().replace('/', '\\').encode('cp949')
            if len(name) >= 252 or key(name) in room_keys:
                raise ValueError(f'invalid or duplicate room path: {path}')
            room[name] = path
            room_keys.add(key(name))
    if not room:
        raise ValueError(f'no preview room files in {ROOM}')
    wanted.difference_update(room_keys)

    with source.open('rb') as src:
        version, entries = select(src, wanted)
        if len(entries) != len(wanted):
            raise ValueError(f'{len(wanted) - len(entries)} dependencies unavailable; keeping the installed archive')
        dst = output.open('xb')  # Never replace the client's GRF, a trace, or an earlier preview.
        try:
            with dst:
                write_grf(src, dst, version, entries, room)
        except BaseException:
            output.unlink(missing_ok=True)
            raise
    print(f'{output}: GRF {version:#x}, {len(entries)} dependencies + {len(room)} room files, '
          f'{output.stat().st_size:,} bytes')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', required=True, type=Path, help='local data.grf')
    parser.add_argument('--trace', required=True, type=Path, action='append', help='raw lookup trace (repeatable)')
    parser.add_argument('--output', required=True, type=Path, help='new GRF path; must not exist')
    args = parser.parse_args()
    try:
        build(args.source, args.trace, args.output)
    except (OSError, ValueError, struct.error, zlib.error) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
