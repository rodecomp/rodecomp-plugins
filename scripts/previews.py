"""Validate, capture or encode declared preview assets.

python scripts/previews.py --validate
python scripts/previews.py --plugin Grass --encode field.webp --input field.png
python scripts/previews.py --capture --plugin Grass --scene forest --client build/preview-hwnd-dev
python scripts/previews.py --capture --plugin RealTimeShadows --scene town --client PATH --replace

Use an isolated, matched development client only. Capture reuses Replay/SCENE.rrf or creates it
once from previews/scenes.toml. Keep the manager visible and stationary during capture.
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile
import tomllib

import plugin_preview

ROOT = Path(__file__).resolve().parents[1]
SCENES = ROOT / 'previews/scenes.toml'


def _pillow(webp: bool, capture: bool = False):
    try:
        from PIL import Image, features
        if capture:
            from inspect import signature
            from PIL import ImageGrab
            if 'window' not in signature(ImageGrab.grab).parameters:
                raise ValueError('child window capture requires Pillow >= 11.2.1; run python -m pip install -U Pillow')
    except ImportError as error:
        raise ValueError('image processing requires Pillow; run python -m pip install -U Pillow') from error
    if webp and not features.check('webp'):
        raise ValueError('Pillow lacks WebP support; install a Pillow build with libwebp')
    return Image


def _save(image, path, lossless):
    if path.suffix == '.webp':
        image.save(path, lossless=lossless, quality=94, method=6)
    else:
        image.save(path)


def _publish(output, destination, replace):
    if replace:
        output.replace(destination)
    else:
        destination.hardlink_to(output)


def encode(source: Path, destination: Path, lossless: bool, replace: bool):
    if destination.exists() and not replace:
        raise ValueError(f'{destination} exists; use --replace to replace reviewed media')
    destination.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        output = Path(tmp) / destination.name
        if destination.suffix == '.webp':
            with _pillow(webp=True).open(source) as image:
                _save(image, output, lossless)
        elif destination.suffix == '.mp4':
            if lossless:
                raise ValueError('--lossless applies to WebP only')
            ffmpeg = shutil.which('ffmpeg')
            if not ffmpeg:
                raise ValueError('video encoding requires ffmpeg with libx264 on PATH')
            subprocess.run([ffmpeg, '-nostdin', '-v', 'error', '-i', str(source.resolve()), '-map', '0:v:0',
                            '-map_metadata', '-1', '-an', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-movflags',
                            '+faststart', '-crf', '22', str(output)], check=True)
            if output.stat().st_size >= 5_000_000:
                raise ValueError('video must be smaller than 5000000 bytes; shorten the source or reduce resolution')
        else:
            raise ValueError('output must be WebP or MP4')
        _publish(output, destination, replace)


def _capture(args, doc, folder):
    import preview_capture

    entries = doc.get('preview', [])
    if not isinstance(entries, list) or not all(isinstance(entry, dict) for entry in entries):
        raise ValueError('preview must be an array of tables')
    matches = []
    for entry in entries:
        if args.clip_ms:
            if entry.get('type') == 'video' and (not args.asset or entry['source'] == 'preview/' + args.asset):
                list(plugin_preview._references(entry, doc.get('settings', {})))
                matches.append((entry, [entry['source']]))
        elif args.variant:
            key, value = args.variant
            if entry.get('type') == 'variants' and entry.get('setting') == key and value in entry['variants']:
                list(plugin_preview._references(entry, doc.get('settings', {})))
                matches.append((entry, [entry['variants'][value]]))
        elif entry.get('type') in ('image', 'comparison'):
            paths = list(plugin_preview._references(entry, doc.get('settings', {})))
            if not args.asset or 'preview/' + args.asset in paths:
                matches.append((entry, paths))
    if len(matches) != 1:
        raise ValueError('expected one matching preview declaration; select one with --asset FILENAME')
    entry, paths = matches[0]
    if len(set(path.casefold() for path in paths)) != len(paths):
        raise ValueError('comparison must declare two different destinations')
    directory = plugin_preview._media_directory(folder)
    destinations = [folder / path for path in paths]
    for destination in destinations:
        if destination.exists() and not args.replace:
            raise ValueError(f'{destination} exists; use --replace to replace reviewed media')
    # The target files may not exist yet. Validate unrelated media before starting a game and
    # validate both new files together before publishing either half of a comparison.
    plugin_preview.validate(dict(doc, preview=[e for e in entries if e is not entry]), folder, SCENES)
    _pillow(webp=any(p.suffix == '.webp' for p in destinations), capture=True)
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        staging = Path(tmp)
        (staging / 'preview').mkdir()
        for path, frame in zip(paths, preview_capture.capture(args, doc, SCENES, destinations), strict=True):
            if args.clip_ms:
                raw = staging / 'recorded.mp4'
                raw.write_bytes(frame)
                encode(raw, staging / path, False, False)
            else:
                with frame:
                    _save(frame, staging / path, args.lossless)
        check = {'type': 'video' if args.clip_ms else 'image', 'source': paths[0]} if len(paths) == 1 else entry
        plugin_preview.validate(dict(doc, preview=[check]), staging, SCENES)
        directory.mkdir(exist_ok=True)
        for path, destination in zip(paths, destinations):
            _publish(staging / path, destination, args.replace)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--plugin')
    group.add_argument('--validate', '--all', action='store_true')
    parser.add_argument('--strict', action='store_true', help='fail if any non-base plugin lacks previews')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--encode', metavar='FILENAME')
    mode.add_argument('--capture', action='store_true', help='capture a declared image or comparison on Windows')
    parser.add_argument('--scene', metavar='NAME', help='catalog scene identifier, without .rrf')
    parser.add_argument('--client', type=Path, metavar='PATH', help='isolated client folder or game executable')
    parser.add_argument('--manager', type=Path, metavar='PATH', help='ro-plugins.exe (default: local release or debug build)')
    parser.add_argument('--asset', metavar='FILENAME', help='select an image or comparison by a declared filename')
    parser.add_argument('--record-landscape', nargs=3, metavar=('MAP', 'X', 'Y'),
                        help='require a new recording at the catalog location; refuse existing fixtures')
    parser.add_argument('--input', type=Path)
    parser.add_argument('--lossless', action='store_true')
    parser.add_argument('--replace', action='store_true', help='allow replacing declared media, never recordings')
    capture_mode = parser.add_mutually_exclusive_group()
    capture_mode.add_argument('--clip-ms', type=int, help='record a declared MP4 with VideoRecorder (500–10000 ms)')
    capture_mode.add_argument('--variant', nargs=2, metavar=('SETTING', 'VALUE'), help='capture one declared enum variant')
    args = parser.parse_args()
    if args.clip_ms is not None and not 500 <= args.clip_ms <= 10000:
        parser.error('--clip-ms must be between 500 and 10000')
    if not args.capture and (args.clip_ms or args.variant):
        parser.error('--clip-ms and --variant require --capture')
    if args.capture and not (args.plugin and args.scene and args.client):
        parser.error('capture requires --plugin NAME --scene NAME --client PATH')
    if not args.capture and any((args.scene, args.client, args.manager, args.asset, args.record_landscape)):
        parser.error('--scene, --client, --manager, --asset and --record-landscape require --capture')
    if bool(args.encode) != bool(args.input) or (args.encode and not args.plugin):
        parser.error('encoding requires --plugin NAME --encode FILENAME --input CAPTURE')
    documents = {p.parent: tomllib.loads(p.read_text(encoding='utf-8'))
                 for p in sorted((ROOT / 'Plugins').glob('*/*/plugin.toml'))}
    dependencies = {key for doc in documents.values() for key in doc.get('dependencies', {})}
    if args.plugin and not any(p.name == args.plugin for p in documents):
        parser.error(f'unknown plugin: {args.plugin}')
    covered = exempt = missing = errors = size = 0
    for folder, doc in documents.items():
        if args.plugin and folder.name != args.plugin:
            continue
        try:
            if args.encode:
                asset = 'preview/' + args.encode
                if not any(asset in plugin_preview._references(entry, doc.get('settings', {})) for entry in doc.get('preview', [])):
                    raise ValueError('output must be a declared preview asset')
                encode(args.input, plugin_preview._media_directory(folder) / args.encode, args.lossless, args.replace)
            elif args.capture:
                _capture(args, doc, folder)
            assets = plugin_preview.validate(doc, folder, SCENES)
            if plugin_preview.is_base(doc, dependencies):
                exempt += 1
                continue
            # The original schematic cards are not client captures. Never count them, even alongside a live scene.
            if 'preview/example.webp' in assets or (folder / 'preview/example.webp').exists():
                raise ValueError('legacy illustration: replace with client evidence and remove preview/example.webp')
            if not doc.get('preview'):
                missing += 1
                print(f'{folder.name}: no preview')
                continue
            covered += 1
            size += sum((folder / asset).stat().st_size for asset in assets)
            print(f"{folder.name}: {', '.join(e['type'] for e in doc['preview'])}")
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            print(f'{folder.name}: {error}')
            errors += 1
    print(f'{covered} covered, {missing} missing, {exempt} exempt, {errors} errors; {size:,} bytes')
    return int(bool(errors or (args.strict and missing)))


if __name__ == '__main__':
    raise SystemExit(main())
