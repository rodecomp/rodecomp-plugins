"""Package a release: one .zip with everything a player needs to add plugins to their Ragnarok client.

    python scripts/release.py [--version 2026.11.20] [--out dist]

It takes the current build output (run scripts/build.py first), builds the plugin manager in release mode with the
build machine's paths remapped (cargo's registry and the repository become `cargo/` and `rodecomp-plugins/`, so no
absolute path or user name ships in the exe), and writes dist/rodecomp-plugins-<version>.zip:

    rodecomp-plugins-<version>/
        RO Plugins.exe              the plugin manager (GUI; also the CLI with a command)
        README.txt                  how to use it
        plugins-build/              what the manager installs, in the layout of build/:
            exe/Ragexe.exe          the game exe with the plugin loader
            RoPluginHost.dll
            plugins/<Name>.dll, <Name>.toml
            plugins/<Name>/preview/ declared media only

The manager finds plugins-build/ next to itself. Debug files (.pdb), import libraries and the build's
intermediate files are left out. Packaging stops if a shipped file still contains the repository or cargo home path.
"""

import argparse
import datetime
import os
import subprocess
import sys
import tomllib
import zipfile
from pathlib import Path

import plugin_preview

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
MANAGER_DIR = ROOT / "tools" / "plugin-manager"
MANAGER = MANAGER_DIR / "target" / "release" / "ro-plugins.exe"

README = """RO Plugins {version}
====================

Plugins for Ragnarok Online, and the program that manages them.

Requirements
------------
- Windows 10 or 11.
- A Ragnarok Online client folder (the one with data.grf).
- Microsoft Visual C++ 2015-2022 Redistributable, x86 AND x64:
  https://aka.ms/vs/17/release/vc_redist.x86.exe
  https://aka.ms/vs/17/release/vc_redist.x64.exe

Getting started
---------------
1. Unzip this folder anywhere. Keep "RO Plugins.exe" and "plugins-build" together.
2. Start "RO Plugins.exe" and choose your game's .exe (for example Ragexe.exe in your client folder).
3. Click "Turn on plugins". Your original game is kept as a backup (Ragexe.original.exe).
   The recommended plugins are turned on; turn on the others you want in the list.
4. Click Run.

Going back
----------
Settings menu (gear, top right) > "Go back to the original game". Nothing is deleted.

Updating
--------
Unzip a newer release, start its "RO Plugins.exe", and click "Update available" at the top.

Built from rodecomp-plugins {commit} ({date}).
"""


def cargo_home() -> Path:
    return Path(os.environ.get("CARGO_HOME") or Path.home() / ".cargo").resolve()


def build_manager():
    """`cargo build --release` of the manager with this machine's source paths remapped. RUSTFLAGS is part of
    cargo's fingerprint, so a manager built without the remap is rebuilt."""
    remap = [f"--remap-path-prefix={cargo_home()}=cargo", f"--remap-path-prefix={ROOT}=rodecomp-plugins"]
    env = dict(os.environ, RUSTFLAGS=" ".join(remap))
    subprocess.run(["cargo", "build", "--release", "--locked"], cwd=MANAGER_DIR, env=env, check=True)


def local_paths(path: Path) -> list[str]:
    """The build machine's paths (repository, cargo home) found in a file, case-insensitively."""
    data = path.read_bytes().lower()
    return [str(prefix) for prefix in (ROOT, cargo_home()) if str(prefix).lower().encode() in data]


def git(*args: str) -> str:
    return subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, text=True, check=True).stdout.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--version", default=datetime.date.today().strftime("%Y.%m.%d"))
    parser.add_argument("--out", default=str(ROOT / "dist"))
    args = parser.parse_args()

    exe, host, plugins = BUILD / "exe" / "Ragexe.exe", BUILD / "RoPluginHost.dll", BUILD / "plugins"
    for path in (exe, host, plugins):
        if not path.exists():
            sys.exit(f"missing {path}: run scripts/build.py first")
    if git("status", "--porcelain"):
        sys.exit("the working tree has uncommitted changes: commit them so the release matches a commit")
    build_manager()

    files = [(MANAGER, "RO Plugins.exe"), (exe, "plugins-build/exe/Ragexe.exe"), (host, "plugins-build/RoPluginHost.dll")]
    files.append((ROOT / "previews" / "combat.toml", "combat.toml"))
    # An incremental build can leave retired plugins in the output directory.
    manifests = sorted(plugins / f"{source.parent.name}.toml" for source in (ROOT / "Plugins").glob("*/*/plugin.toml"))
    for toml in manifests:
        if not toml.is_file():
            sys.exit(f"missing {toml.name}: rebuild all plugins")
        dll = toml.with_suffix(".dll")
        if not dll.is_file():
            sys.exit(f"{toml.name} has no {dll.name}: rebuild the plugins")
        files += [(dll, f"plugins-build/plugins/{dll.name}"), (toml, f"plugins-build/plugins/{toml.name}")]
        owner = plugins / toml.stem
        try:
            with toml.open("rb") as stream:
                assets = plugin_preview.validate(tomllib.load(stream), owner, ROOT / "previews" / "scenes.toml")
        except (ValueError, OSError) as error:
            sys.exit(f"{toml}: {error}")
        files.extend((owner / asset, f"plugins-build/plugins/{toml.stem}/{asset}") for asset in assets)
    for source, _ in files:
        if found := local_paths(source):
            sys.exit(f"{source} contains {', '.join(found)}: a build path would ship; nothing was packaged")

    commit = git("rev-parse", "--short", "HEAD")
    readme = README.format(version=args.version, commit=commit, date=git("log", "-1", "--format=%cs"))
    name = f"rodecomp-plugins-{args.version}"
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    archive = out / f"{name}.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zip_file:
        zip_file.writestr(f"{name}/README.txt", readme.replace("\n", "\r\n"))
        for source, target in files:
            zip_file.write(source, f"{name}/{target}")
    plugin_count = len(manifests)
    media_bytes = sum(source.stat().st_size for source, target in files if "/preview/" in target)
    print(f"Preview media: {media_bytes:,} bytes before ZIP compression")
    print(f"{archive} ({archive.stat().st_size / 1e6:.1f} MB): manager, plugin exe, host and {plugin_count} plugins, commit {commit}")


if __name__ == "__main__":
    main()
