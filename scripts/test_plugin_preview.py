"""Run with python -m unittest discover -s scripts -p test_plugin_preview.py."""

import struct
import tempfile
import tomllib
import unittest
import zlib
from pathlib import Path

import build
import plugin_preview
import plugin_toml


def png(width, height):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes((width + 1) * height))) + chunk(b"IEND", b""))


class PreviewTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(dir=build.ROOT)
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.owner = self.root / "Graphics" / "Water"
        self.media = self.owner / "preview"
        self.media.mkdir(parents=True)
        self.catalog = self.root / "scenes.toml"
        self.settings = {"Style": {"type": "enum", "values": ["A", "B"], "default": "A"},
                         "Amount": {"type": "int", "default": 2}}

    def validate(self, *entries):
        return plugin_preview.validate({"preview": list(entries), "settings": self.settings}, self.owner, self.catalog)

    def test_build_install_keeps_order_values_and_only_declared_media(self):
        image = png(3, 5)
        (self.media / "a.png").write_bytes(image)
        (self.media / "unused.png").write_bytes(image)
        entries = [{"type": "variants", "setting": "Style", "variants": {"B": "preview/a.png"}},
                   {"type": "gallery", "images": ["preview/a.png"]}]
        document = {"name": "Water", "category": "Graphics", "version": "1.0.0",
                    "settings": self.settings, "preview": entries}
        (self.owner / "plugin.toml").write_text(plugin_toml.dumps(document), encoding="utf-8")
        plugin = build.load_manifest(self.owner)
        staged = self.root / "build" / "plugins" / "Water"
        installed = self.root / "client" / "plugins" / "Water"
        plugin_preview.copy_assets(plugin.assets, plugin.directory, staged)
        staged.with_suffix(".toml").write_text(plugin_toml.dumps(build.installed_manifest(plugin)), encoding="utf-8")
        plugin_preview.copy_assets(plugin.assets, staged, installed)
        old = installed.with_suffix(".toml")
        old.write_text('[settings.Style]\nvalue = "B"\n', encoding="utf-8")
        merged = tomllib.loads(build.merge_installed(staged.with_suffix(".toml"), old)[0])
        self.assertEqual(merged["preview"], entries)
        self.assertEqual(merged["settings"]["Style"]["value"], "B")
        for directory in (staged, installed):
            self.assertEqual((directory / "preview/a.png").read_bytes(), image)
            self.assertFalse((directory / "preview/unused.png").exists())

    def test_live_upgrade_retires_only_old_declared_images(self):
        target = self.root / 'installed' / 'Water'
        (target / 'preview').mkdir(parents=True)
        target.with_suffix('.toml').write_text('name="Water"\n[[preview]]\ntype="image"\nsource="preview/old.webp"\n')
        for file in ('old.webp', 'personal.webp'):
            (target / 'preview' / file).write_bytes(b'image')
        plugin_preview.copy_assets([], self.owner, target)
        self.assertFalse((target / 'preview/old.webp').exists())
        self.assertEqual((target / 'preview/personal.webp').read_bytes(), b'image')

    def test_video_limit_also_applies_to_second_animated_clip(self):
        (self.media / "a.mp4").write_bytes(b"video")
        with (self.media / "b.mp4").open("wb") as stream:
            stream.truncate(4_999_999)
        self.validate({"type": "video", "source": "preview/b.mp4"})
        with (self.media / "b.mp4").open("ab") as stream:
            stream.write(b"x")
        with self.assertRaisesRegex(ValueError, "5000000"):
            self.validate({"type": "animated-comparison", "before": "preview/a.mp4", "after": "preview/b.mp4"})
        with (self.media / "b.mp4").open("ab") as stream:
            stream.write(b"x")
        with self.assertRaisesRegex(ValueError, "5000000"):
            self.validate({"type": "video", "source": "preview/b.mp4"})

    def test_comparison_checks_both_axes_across_formats(self):
        # A lossless 1x1 WebP.
        (self.media / "a.webp").write_bytes(bytes.fromhex(
            "524946461a000000574542505650384c0d0000002f00000010071011118888fe0700"))
        pair = {"type": "comparison", "before": "preview/a.webp", "after": "preview/b.png"}
        (self.media / "b.png").write_bytes(png(1, 1))
        self.validate(pair)
        for invalid in (png(1, 2), png(2, 1), b"not an image"):
            (self.media / "b.png").write_bytes(invalid)
            with self.assertRaisesRegex(ValueError, "dimensions"):
                self.validate(pair)

    def test_live_requires_top_level_catalog_entry(self):
        self.catalog.write_text('[forest]\nwater = "fixture.rrf"\n', encoding="utf-8")
        self.assertEqual(self.validate({"type": "live", "scene": "forest"}), [])
        for scene in ("water", "../forest", "a" * 81, "", 1):
            with self.subTest(scene=scene), self.assertRaisesRegex(ValueError, "scene"):
                self.validate({"type": "live", "scene": scene})

    def test_runtime_evidence_cannot_specify_arbitrary_log_files(self):
        self.assertEqual(self.validate({'type': 'runtime'}), [])
        with self.assertRaisesRegex(ValueError, 'unknown keys'):
            self.validate({'type': 'runtime', 'source': '../private.log'})

    def test_strict_keys_types_and_local_references(self):
        (self.media / "a.png").write_bytes(png(2, 2))
        for bad in ({"type": "image", "source": "preview/a.png", "poster": "preview/a.png"},
                    {"type": "gallery", "images": []}, {"type": "gallery", "images": [7]},
                    {"type": "variants", "setting": "Style", "variants": {}},
                    {"type": "variants", "setting": "Amount", "variants": {"2": "preview/a.png"}},
                    {"type": "variants", "setting": "Style", "variants": {"C": "preview/a.png"}},
                    {"type": "image", "source": "preview/../preview/a.png"},
                    {"type": "image", "source": "preview/missing.png"},
                    {"type": "benchmark", "source": "preview/a.png"},
                    {"type": "audio", "before": "preview/a.png", "after": "preview/a.png"}):
            with self.subTest(entry=bad), self.assertRaises(ValueError):
                self.validate(bad)

    def test_link_cannot_escape_source_or_destination(self):
        outside = self.root / "outside.png"
        outside.write_bytes(png(2, 3))
        try:
            (self.media / "link.png").symlink_to(outside)
        except OSError as error:
            self.skipTest(f"symlinks unavailable: {error}")
        with self.assertRaisesRegex(ValueError, "unsafe"):
            self.validate({"type": "image", "source": "preview/link.png"})
        (self.media / "a.png").write_bytes(png(1, 2))
        client = self.root / "client"
        client.mkdir()
        (client / "preview").symlink_to(self.root, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "escapes"):
            plugin_preview.copy_assets(["preview/a.png"], self.owner, client)
        self.assertFalse((self.root / "a.png").exists())


if __name__ == "__main__":
    unittest.main()
