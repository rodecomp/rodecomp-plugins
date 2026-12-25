"""One-shot captures from the developer preview. No desktop or manager-window fallback."""

import ctypes as ct
from ctypes import wintypes as win
import os
from pathlib import Path
import re
import subprocess
import tempfile
import time
import tomllib

import plugin_preview


def _scene(catalog: Path, name: str) -> dict:
    with catalog.open('rb') as stream:
        scene = tomllib.load(stream).get(name)
    if not isinstance(scene, dict) or not re.fullmatch(r'[A-Za-z0-9_-]{1,80}', name) or Path(name).is_reserved():
        raise ValueError(f'unknown or invalid scene {name!r} in {catalog}')
    if not isinstance(scene.get('map'), str) or not re.fullmatch(r'[a-z0-9_]{1,19}', scene['map']):
        raise ValueError(f'{name}: expected a lowercase map identifier')
    for key, low, high in [('x', 1, 1023), ('y', 1, 1023), ('rotation', 0, 359),
                           ('distance', 100, 800), ('tilt', 10, 89)]:
        if type(scene.get(key)) is not int or not low <= scene[key] <= high:
            raise ValueError(f'{name}: expected integer {key} in {low}..{high}')
    if not isinstance(scene.get('hud'), bool):
        raise ValueError(f'{name}: expected a boolean hud')
    return scene


def _manager(root: Path, requested: Path | None) -> Path:
    target = root / 'tools/plugin-manager/target'
    candidates = [requested] if requested else [target / profile / 'ro-plugins.exe' for profile in ('release', 'debug')]
    for path in candidates:
        if path.is_file():
            return path.resolve()
    raise ValueError(f'cannot find {requested or "ro-plugins.exe"}; pass --manager PATH or build with '
                     'cargo build --manifest-path tools/plugin-manager/Cargo.toml -p ro-plugins')


def _loaded(scratch: Path, pid: int, required: list[str], excluded: str | None):
    # TMP and TEMP belong to this launch. Match the host header to the HWND owner, not a process name.
    for status in scratch.glob('ro-plugins-preview-state/ro-preview-*/plugins/status.txt'):
        lines = status.read_text(encoding='utf-8').splitlines()
        if not lines or f'pid {pid}' not in lines[0].split('\t'):
            continue
        states = {row[0]: row[2:4] for line in lines[1:] if len(row := line.split('\t')) >= 4}
        for name in required:
            state, reason = states.get(name, ('missing', ''))
            if state != 'loaded':
                raise ValueError(f'{name}: {state} {reason}'.rstrip())
        if excluded and states.get(excluded, [''])[0] == 'loaded':
            raise ValueError(f'{excluded} was unexpectedly active in the baseline')
        return status.parents[1]
    raise ValueError(f'no preview host status matching game PID {pid}; check the manager and RoPluginHost versions')


class _Windows:
    def __init__(self):
        self.user = u = ct.WinDLL('user32', use_last_error=True)
        self.callback = ct.WINFUNCTYPE(win.BOOL, win.HWND, win.LPARAM)
        u.EnumWindows.argtypes = [self.callback, win.LPARAM]
        u.GetWindowThreadProcessId.argtypes = [win.HWND, ct.POINTER(win.DWORD)]
        u.IsWindowVisible.argtypes = u.IsIconic.argtypes = [win.HWND]
        u.FindWindowExW.argtypes = [win.HWND, win.HWND, win.LPCWSTR, win.LPCWSTR]
        u.GetWindow.argtypes = [win.HWND, win.UINT]
        u.FindWindowExW.restype = u.GetWindow.restype = win.HWND
        u.GetWindowRect.argtypes = [win.HWND, ct.POINTER(win.RECT)]
        u.PostMessageW.argtypes = [win.HWND, win.UINT, win.WPARAM, win.LPARAM]
        u.SetProcessDPIAware()

    def owner(self, hwnd):
        pid = win.DWORD()
        self.user.GetWindowThreadProcessId(hwnd, ct.byref(pid))
        return pid.value

    def manager_windows(self, pid):
        windows = []

        @self.callback
        def visit(hwnd, _):
            if self.owner(hwnd) == pid and self.user.IsWindowVisible(hwnd):
                windows.append(hwnd)
            return True

        if not self.user.EnumWindows(visit, 0):
            raise ct.WinError(ct.get_last_error())
        return windows

    def bounds(self, hwnd):
        rect = win.RECT()
        if self.user.GetWindowRect(hwnd, ct.byref(rect)) and rect.right > rect.left and rect.bottom > rect.top:
            return rect.left, rect.top, rect.right, rect.bottom

    def child(self, manager_pid):
        u = self.user
        for window in self.manager_windows(manager_pid):
            if u.IsIconic(window):
                continue
            container = u.FindWindowExW(window, None, 'STATIC', None)
            if not container or self.owner(container) != manager_pid:
                continue
            game = u.GetWindow(container, 5)  # GW_CHILD: the manager's dedicated STATIC has one direct child.
            if not game or not u.IsWindowVisible(game):
                continue
            pid = self.owner(game)
            bounds = self.bounds(game)
            if pid and pid != manager_pid and bounds and bounds == self.bounds(container):
                return game, pid, bounds

    def stop(self, manager):
        if manager.poll() is not None:
            return
        for hwnd in self.manager_windows(manager.pid):
            if self.owner(hwnd) == manager.pid:
                self.user.PostMessageW(hwnd, 0x0010, 0, 0)  # WM_CLOSE: the manager shuts down its own game.
        try:
            manager.wait(timeout=5)
        except subprocess.TimeoutExpired:
            manager.terminate()  # Closing the manager's job terminates just its own preview tree.
            manager.wait(timeout=5)


def _frame(windows, command, env, required, excluded):
    from PIL import ImageGrab

    with tempfile.TemporaryDirectory() as tmp:
        manager = subprocess.Popen(command, env=dict(env, TMP=tmp, TEMP=tmp, RO_PLUGINS_ONLY=','.join(required)))
        try:
            deadline = time.monotonic() + 35
            previous = None
            while time.monotonic() < deadline:
                if manager.poll() is not None:
                    raise ValueError(f'preview manager exited before capture (code {manager.returncode})')
                current = windows.child(manager.pid)
                now = time.monotonic()
                if current != previous:
                    previous, since = current, now
                # PreviewScene shows the HWND only after world initialization. Let the camera controls
                # settle, resizing finish and asynchronous resources warm up at the final bounds.
                if current and now - since >= 2.0:
                    hwnd, pid, (left, top, right, bottom) = current
                    state = _loaded(Path(tmp), pid, required, excluded)
                    if 'RO_PREVIEW_CLIP_MS' in env:
                        while time.monotonic() < deadline and manager.poll() is None:
                            log = (state / 'RoPluginHost.log').read_text(encoding='utf-8', errors='replace')
                            if 'VideoRecorder: saved ' in log:
                                clips = list(state.glob('*.mp4'))
                                if len(clips) != 1:
                                    raise ValueError('expected one recorded MP4')
                                return clips[0].read_bytes()
                            time.sleep(0.1)
                        raise ValueError('VideoRecorder did not finish in time')
                    image = ImageGrab.grab(window=hwnd)
                    if windows.child(manager.pid) != current or image.size != (right - left, bottom - top):
                        raise ValueError('game window changed during capture; keep the preview visible and stationary')
                    if all(low == high for low, high in image.getextrema()):
                        raise ValueError('blank game surface; check the renderer and keep the preview visible')
                    return image
                time.sleep(0.1)
            raise ValueError('timed out waiting for a visible, stable game child; check the manager preview error, '
                             'installed plugins and replay compatibility')
        finally:
            windows.stop(manager)


def capture(args, doc: dict, catalog: Path, outputs: list[Path]):
    """Yield the baseline (comparison only), then the modified frame, each after manager shutdown."""
    scene = _scene(catalog, args.scene)
    client = args.client.resolve()
    exe = client / 'Ragexe.exe' if client.is_dir() else client
    if not exe.is_file() or exe.suffix.lower() != '.exe':
        raise ValueError(f'--client must name an isolated game executable or its directory: {exe}')
    manager = _manager(catalog.parents[1], args.manager)
    # Leave all the plugin's dependencies in the baseline. The manager resolves their transitive closure.
    common = ['PreviewScene', 'BenchmarkScene', *doc.get('dependencies', {})]
    if args.clip_ms:
        common.append('VideoRecorder')
    name = doc['name']
    if name in common:
        raise ValueError(f'{name} is required for capture and cannot be toggled')
    for component in [*common, name]:
        for suffix in ('.toml', '.dll'):
            path = exe.parent / 'plugins' / (component + suffix)
            if not path.is_file():
                raise ValueError(f'missing {path}; install the matched preview plugins in the isolated client')
    replay = exe.parent / 'Replay'
    recording = replay / (args.scene + '.rrf')
    landscape = [scene['map'], str(scene['x']), str(scene['y'])]
    if args.record_landscape and args.record_landscape != landscape:
        raise ValueError(f'{args.scene}: expected --record-landscape {" ".join(landscape)} from {catalog}')
    for path in (replay, recording):
        try:
            if plugin_preview._linked(path.lstat()):
                raise ValueError(f'refusing a linked replay path: {path}')
        except FileNotFoundError:
            break
    if recording.exists() and (args.record_landscape or not recording.is_file()):
        raise ValueError(f'refusing to overwrite {recording}; omit --record-landscape to reuse a fixture')
    if os.name != 'nt':
        raise ValueError('native preview capture requires Windows')
    windows = _Windows()
    replay.mkdir(exist_ok=True)
    command = [manager, 'preview', exe, '--replay', recording.name]
    record = [] if recording.exists() else ['--record-landscape', *landscape]
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(('RO_BENCH_', 'RO_PREVIEW_', 'RO_PLUGINS_'))}
    env.update(RO_BENCH_ROTATION=str(scene['rotation']), RO_BENCH_ZOOM=str(scene['distance']),
               RO_BENCH_PITCH=str(-scene['tilt']), RO_BENCH_HIDE_HUD='0' if scene['hud'] else '1')
    if args.clip_ms:
        env['RO_PREVIEW_CLIP_MS'] = str(args.clip_ms)
    if args.clip_ms or scene.get('playback') in ('play', 'loop'):
        env['RO_PREVIEW_AUTOPLAY'] = '1'
    if args.variant:
        env.update(RO_PREVIEW_VARIANT_PLUGIN=name, RO_PREVIEW_VARIANT_KEY=args.variant[0], RO_PREVIEW_VARIANT_VALUE=args.variant[1])
    for path in outputs:
        baseline = len(outputs) == 2 and path == outputs[0]
        print(f'{name}: {recording.name} -> {path.name} ({"baseline" if baseline else "modified"})', flush=True)
        yield _frame(windows, command + record, env, common if baseline else [*common, name], name if baseline else None)
        record = []
