"""Validate [[preview]] in source and packaged plugin manifests and copy only referenced assets."""

import re
import shutil
import stat
import tempfile
import tomllib
from pathlib import Path


def is_base(document: dict, dependencies: set[str]) -> bool:
    """Infrastructure-only plugins need no player-facing preview."""
    return document['name'] == 'PreviewScene' or (document['name'] in dependencies and not document.get('settings'))


_IMAGE = ("png", "webp")
_VIDEO = ("mp4",)
_FIELDS = {
    "image": {"source": _IMAGE},
    "comparison": {"before": _IMAGE, "after": _IMAGE},
    "gallery": {"images": _IMAGE},
    "variants": {"setting": None, "variants": _IMAGE},
    "video": {"source": _VIDEO, "poster": _IMAGE},
    "animated-comparison": {"before": _VIDEO, "after": _VIDEO},
    "audio": {"before": ("wav",), "after": ("wav",)},
    "benchmark": {"source": ("json",)},
    "live": {"scene": None},
    "runtime": {},
}


def _dimensions(path: Path) -> tuple[int, int]:
    """The PNG IHDR or WebP canvas, without decoding pixels or requiring an image library."""
    with path.open("rb") as stream:
        h = stream.read(30)
    width = height = 0
    if path.suffix == ".png":
        if len(h) >= 24 and h[:16] == b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR":
            width = int.from_bytes(h[16:20], "big")
            height = int.from_bytes(h[20:24], "big")
    elif h[:4] == b"RIFF" and h[8:12] == b"WEBP":
        chunk = h[12:16]
        if chunk == b"VP8X" and len(h) >= 30:
            width = 1 + int.from_bytes(h[24:27], "little")
            height = 1 + int.from_bytes(h[27:30], "little")
        elif chunk == b"VP8L" and len(h) >= 25 and h[20] == 0x2F:
            bits = int.from_bytes(h[21:25], "little")
            width, height = 1 + (bits & 0x3FFF), 1 + ((bits >> 14) & 0x3FFF)
        elif chunk == b"VP8 " and len(h) >= 30 and h[23:26] == b"\x9d\x01\x2a":
            width = int.from_bytes(h[26:28], "little") & 0x3FFF
            height = int.from_bytes(h[28:30], "little") & 0x3FFF
    if not width or not height:
        raise ValueError(f"cannot read image dimensions: {path.name}")
    return width, height


def _linked(info) -> bool:
    return stat.S_ISLNK(info.st_mode) or bool(getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def _media_directory(owner: Path) -> Path:
    # Reject junctions as well as symlinks before creating or reading anything below the plugin folder.
    directory = owner / "preview"
    for component in (owner, directory):
        try:
            info = component.lstat()
        except FileNotFoundError:
            break
        if _linked(info):
            raise ValueError(f"preview directory escapes plugin: {component}")
    return directory


def _references(entry: dict, settings: dict):
    kind = entry.get("type")
    if not isinstance(kind, str) or kind not in _FIELDS:
        raise ValueError(f"unknown type {kind!r}")
    fields = _FIELDS[kind]
    unknown = entry.keys() - fields.keys() - {"type"}
    if unknown:
        raise ValueError(f"unknown keys {sorted(unknown)}")
    for key, extensions in fields.items():
        if key == "poster" and key not in entry:
            continue
        if key not in entry:
            raise ValueError(f"missing {key}")
        value = entry[key]
        if key == "scene":
            if not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,80}", value):
                raise ValueError("invalid scene identifier")
            continue
        if key == "setting":
            if not isinstance(value, str) or settings.get(value, {}).get("type") != "enum":
                raise ValueError(f"setting {value!r} must name an enum")
            continue
        if key == "variants":
            if not isinstance(value, dict) or not value:
                raise ValueError("variants must be a non-empty table")
            invalid = value.keys() - settings[entry["setting"]]["values"]
            if invalid:
                raise ValueError(f"unknown enum values {sorted(invalid)}")
            paths = value.values()
        elif key == "images":
            if not isinstance(value, list) or not value:
                raise ValueError("images must be a non-empty array")
            paths = value
        else:
            paths = (value,)
        for path in paths:
            if not isinstance(path, str) or not re.fullmatch(r"preview/[A-Za-z0-9_-]+\.[a-z0-9]+", path) or \
                    path.partition(".")[2] not in extensions:
                raise ValueError(f"{key}: expected preview/<filename>.{' or .'.join(extensions)}, got {path!r}")
            yield path


def validate(document: dict, owner: Path, scenes: Path) -> list[str]:
    """Return unique plugin-relative paths in declaration order. The first entry is the default preview."""
    entries = document.get("preview", [])
    if not isinstance(entries, list):
        raise ValueError("preview must be an array of tables")
    assets = {}
    catalog = None
    for index, entry in enumerate(entries, 1):
        try:
            if not isinstance(entry, dict):
                raise ValueError("expected a table")
            for relative in _references(entry, document.get("settings", {})):
                if relative in assets:
                    continue
                if not assets:
                    _media_directory(owner)
                path = owner / relative
                info = path.lstat()
                if _linked(info) or not stat.S_ISREG(info.st_mode):
                    raise ValueError(f"unsafe asset {relative}")
                if path.suffix == ".mp4" and info.st_size >= 5_000_000:
                    raise ValueError(f"{relative} must be smaller than 5000000 bytes")
                assets[relative] = path
            if entry["type"] == "comparison":
                before = _dimensions(assets[entry["before"]])
                after = _dimensions(assets[entry["after"]])
                if before != after:
                    raise ValueError(f"comparison image dimensions differ: {before} and {after}")
            if entry["type"] == "live":
                if catalog is None:
                    with scenes.open("rb") as stream:
                        catalog = tomllib.load(stream)
                if entry["scene"] not in catalog:
                    raise ValueError(f"unknown scene {entry['scene']!r} in {scenes}")
        except (ValueError, OSError) as error:
            raise ValueError(f"preview {index}: {error}") from error
    return list(assets)


def copy_assets(assets: list[str], source: Path, destination: Path):
    """Stage or install validated paths. Never write through a link in the destination."""
    old_manifest = destination.with_suffix('.toml')
    previous = set()
    if old_manifest.is_file():
        try:
            old = tomllib.loads(old_manifest.read_text(encoding='utf-8'))
            if old.get('name') == destination.name:
                previous = {path for entry in old.get('preview', []) if isinstance(entry, dict)
                            for path in _references(entry, old.get('settings', {}))}
        except (ValueError, TypeError, AttributeError):
            # Unreadable declarations are not evidence of ownership.
            previous.clear()
    retained = {path.casefold() for path in assets}
    obsolete = [path for path in previous if path.casefold() not in retained]
    if not assets and not obsolete:
        return
    _media_directory(source)
    directory = _media_directory(destination)
    directory.mkdir(parents=True, exist_ok=True)
    for relative in assets:
        target = destination / relative
        if _linked((source / relative).lstat()):
            raise ValueError(f"unsafe asset {source / relative}")
        # Replace rather than truncate, even when the previous installation used hard links.
        with tempfile.NamedTemporaryFile(dir=directory, delete=False) as stream:
            temporary = Path(stream.name)
        try:
            shutil.copy2(source / relative, temporary)
            temporary.replace(target)
        finally:
            temporary.unlink(missing_ok=True)
    for relative in obsolete:
        target = destination / relative
        if target.is_file() and not _linked(target.lstat()):
            target.unlink()
