"""Author measured benchmark previews for Performance plugins from paired /optimize off/on runs.

    python scripts/performance_previews.py --client build/preview-hwnd-dev --manager path/to/ro-plugins.exe [--plugin ActorLookup] [--publish]

For each plugin, the manager's `preview` command runs the matched client in the developer room with the
BenchmarkScene crowd (RO_BENCH_ACTORS copies of the room's Poring). PreviewScene alternates /optimize off and on in
paired windows of the same scene (order swapped every pair) and writes main-thread CPU time and wall time per frame
to RO_PREVIEW_BENCH_OUT. Only a complete file with every window measured is accepted. With --publish, each plugin
whose runs all succeeded gets preview/benchmark.json and a benchmark [[preview]] ahead of its runtime entry, with
a patch version bump. Nothing is published for a failed or incomplete plugin.

Only plugins that follow OptimizeSwitch can be compared this way; the others keep their runtime preview.
"""

import argparse
import json
import os
import platform
import re
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PERFORMANCE = ROOT / "Plugins" / "Performance"
# Follow OptimizeSwitch_Enabled and have no visible live scene of their own.
PLUGINS = [
    "ActorInstances", "ActorLookup", "ActorPickPool", "BatchedCastingCircles", "EffectParticlePool",
    "FastSoundUpdate", "FixNameBalloonFps", "FixSkillWindowFps", "PacketPacing", "ResourceNameCache",
    "ResourcePrefetch", "SimulationClock", "TerrainPickCache", "TextWidthCache", "UiDrawCache",
]
SCENE = """map = "ro_lab"
x = 20
y = 20
rotation = 45
distance = 285
tilt = 38
min_distance = 150
max_distance = 480
hud = true
playback = "play"

[[steps]]
at_ms = 0
action = "spawn"
monster = 1002
x = 22
y = 20
"""
TIMEOUT_S = 120


def hardware():
    def query(command):
        out = subprocess.run(["powershell", "-NoProfile", "-Command", command], capture_output=True, text=True,
                             check=True).stdout
        return " / ".join(line.strip() for line in out.splitlines() if line.strip())
    cpu = query("(Get-CimInstance Win32_Processor).Name")
    gpu = query("Get-CimInstance Win32_VideoController | Select-Object -ExpandProperty Name")
    memory = int(query("(Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory")) // 2**30
    return f"{cpu}, {gpu}, {memory} GiB, Windows {platform.version()}"


def run(manager, exe, plugin, script, actors, output):
    env = dict(os.environ, RO_PREVIEW_BENCH_OUT=str(output), RO_BENCH_ACTORS=str(actors), RO_BENCH_JOB="1002")
    process = subprocess.Popen([str(manager), "preview", str(exe), "--plugin", plugin, "--script", str(script)], env=env)
    deadline = time.monotonic() + TIMEOUT_S
    try:
        while time.monotonic() < deadline and process.poll() is None and not output.exists():
            time.sleep(0.5)
    finally:
        process.terminate()
        try:
            process.wait(10)
        except subprocess.TimeoutExpired:
            process.kill()
    if not output.exists():
        raise RuntimeError(f"{plugin}: no complete benchmark within {TIMEOUT_S} s (exit {process.returncode})")
    data = json.loads(output.read_text(encoding="utf-8"))
    windows = data["windows"]
    if data["plugin"] != plugin or len(windows) < 2 or any(w["frames"] < 30 for w in windows):
        raise RuntimeError(f"{plugin}: incomplete benchmark windows in {output}")
    if {w["optimized"] for w in windows} != {False, True}:
        raise RuntimeError(f"{plugin}: benchmark lacks one arm")
    return data


def per_frame(data, optimized):
    """Main-thread CPU microseconds per frame, per window of one arm (cycle counts converted with the TSC rate)."""
    frequency = data["frequency"]
    cpu, wall, fps = [], [], []
    for w in data["windows"]:
        if w["optimized"] == optimized:
            seconds = w["ticks"] / frequency
            wall.append(seconds * 1e6 / w["frames"])
            fps.append(w["frames"] / seconds)
            cpu.append(w["cycles"] / w["frames"])
    return cpu, wall, fps


def report(plugin, runs, actors, machine):
    rows = []
    for label, index, unit, digits in [("main-thread CPU per frame", 0, "kilocycles", 1),
                                       ("frame time", 1, "µs", 1), ("frames per second", 2, "FPS", 0)]:
        before = [v for data in runs for v in per_frame(data, False)[index]]
        after = [v for data in runs for v in per_frame(data, True)[index]]
        scale = 1000 if index == 0 else 1
        rows.append({"metric": f"{label}, median of {len(before)} windows", "unit": unit,
                     "before": round(statistics.median(before) / scale, digits),
                     "after": round(statistics.median(after) / scale, digits)})
    windows = runs[0]["windows"]
    conditions = (f"Developer room, {actors} standing Porings (BenchmarkScene) plus Magnum Break every second, HUD shown, "
                  f"uncapped frames. {len(runs)} client runs of {len(windows)} alternating {runs[0]['window_ms']} ms "
                  f"windows each (first {runs[0]['settle_ms']} ms discarded): before = /optimize off, after = "
                  f"/optimize on, same process and scene. CPU excludes sleeping.")
    return {"plugin": plugin, "hardware": machine, "conditions": conditions, "measurements": rows}


def publish(plugin, data):
    folder = PERFORMANCE / plugin
    (folder / "preview").mkdir(exist_ok=True)
    (folder / "preview" / "benchmark.json").write_text(json.dumps(data, indent=1, ensure_ascii=False) + "\n",
                                                       encoding="utf-8", newline="\n")
    manifest = folder / "plugin.toml"
    text = manifest.read_text(encoding="utf-8")
    entry = '[[preview]]\ntype = "benchmark"\nsource = "preview/benchmark.json"\n\n'
    if entry not in text:
        text = text.replace("[[preview]]\n", entry + "[[preview]]\n", 1)
        text = re.sub(r'^version = "(\d+)\.(\d+)\.(\d+)"', lambda m: f'version = "{m[1]}.{m[2]}.{int(m[3]) + 1}"',
                      text, count=1, flags=re.M)
        manifest.write_text(text, encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--client", type=Path, required=True, help="isolated matched client folder")
    parser.add_argument("--manager", type=Path, required=True, help="ro-plugins.exe built with that client")
    parser.add_argument("--exe", default="Ragexe.exe")
    parser.add_argument("--plugin", action="append", choices=PLUGINS)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--actors", type=int, default=400)
    parser.add_argument("--publish", action="store_true", help="write preview/benchmark.json and manifests")
    args = parser.parse_args()
    exe = (args.client / args.exe).resolve()
    machine = hardware()
    failed = []
    with tempfile.TemporaryDirectory(prefix="ro-performance-") as scratch:
        scratch = Path(scratch)
        script = scratch / "bench.toml"
        script.write_text(SCENE, encoding="utf-8")
        for plugin in args.plugin or PLUGINS:
            try:
                runs = [run(args.manager.resolve(), exe, plugin, script, args.actors, scratch / f"{plugin}-{i}.json")
                        for i in range(args.runs)]
            except (RuntimeError, OSError, ValueError, KeyError) as error:
                print(f"skip {error}", file=sys.stderr)
                failed.append(plugin)
                continue
            data = report(plugin, runs, args.actors, machine)
            print(json.dumps(data, ensure_ascii=False))
            if args.publish:
                publish(plugin, {k: v for k, v in data.items() if k != "plugin"})
    if failed:
        print("not published: " + ", ".join(failed), file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
