"""Run an isolated JCE Windows GUI test below existing windows, without activation.

This mode deliberately starts the real swapchain hidden. Only a child-owned
SDL window already carrying WS_EX_NOACTIVATE may be shown. Never promote a
foreign window or restore focus. A window behind another app may be occluded.
"""
import ctypes as ct
from ctypes import wintypes as wt
import json
import os
from pathlib import Path
import subprocess
import time


NOACTIVATE = 0x08000000
TOPMOST = 0x00000008
HWND_BOTTOM = 1
# Preserve the configured bounds. Queue the show on the owning GUI thread.
SHOW_FLAGS = (0x0001 | 0x0002 | 0x0010 | 0x0040 | 0x0200 | 0x4000)
# NOSIZE, NOMOVE, NOACTIVATE, SHOWWINDOW, NOOWNERZORDER, ASYNCWINDOWPOS


class Windows:
    def __init__(self):
        if os.name != "nt":
            raise OSError("Passive desktop observation requires Windows")
        user = ct.WinDLL("user32", use_last_error=True)
        self.callback = ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

        def api(name, result, *args):
            fn = getattr(user, name)
            fn.restype, fn.argtypes = result, args
            return fn

        self.enumerate = api("EnumWindows", wt.BOOL, self.callback, wt.LPARAM)
        self.thread = api("GetWindowThreadProcessId", wt.DWORD, wt.HWND, ct.POINTER(wt.DWORD))
        self.name = api("GetClassNameW", ct.c_int, wt.HWND, wt.LPWSTR, ct.c_int)
        self.foreground = api("GetForegroundWindow", wt.HWND)
        self.visible = api("IsWindowVisible", wt.BOOL, wt.HWND)
        self.minimized = api("IsIconic", wt.BOOL, wt.HWND)
        self.style = api("GetWindowLongW", wt.LONG, wt.HWND, ct.c_int)
        self.place = api("SetWindowPos", wt.BOOL, wt.HWND, wt.HWND, ct.c_int, ct.c_int,
                         ct.c_int, ct.c_int, wt.UINT)

    def owner(self, hwnd):
        pid = wt.DWORD()
        if hwnd:
            self.thread(hwnd, ct.byref(pid))
        return pid.value

    def find(self, pid):
        matches = []

        @self.callback
        def visit(hwnd, unused):
            if self.owner(hwnd) == pid:
                name = ct.create_unicode_buffer(128)
                if self.name(hwnd, name, len(name)) and name.value == "SDL_app":
                    # SDL may create a transient, unstyled probe before the
                    # actual window. Never show it or retain its handle. A
                    # visible window must still reach the guard and fail.
                    if not self.visible(hwnd) and self.style(hwnd, -20) == 0:
                        return True
                    matches.append(hwnd)
            return True

        if not self.enumerate(visit, 0):
            raise ct.WinError(ct.get_last_error())
        if len(matches) > 1:
            raise ValueError("Ambiguous SDL windows in test child")
        return matches[0] if matches else None


class ForegroundEvents:
    """Listen only for foreground changes from the test PID, on the runner thread."""

    def __init__(self, pid, stats):
        if not pid:
            raise ValueError("A test process ID is required")
        self.stats = stats
        self.stats.update(foregroundEvents=0, monitoring=False)
        self.pid = pid
        user = ct.WinDLL("user32", use_last_error=True)
        event_proc = ct.WINFUNCTYPE(None, wt.HANDLE, wt.DWORD, wt.HWND, wt.LONG,
                                    wt.LONG, wt.DWORD, wt.DWORD)
        self.callback = event_proc(self.record)
        self.listen = user.SetWinEventHook
        self.listen.argtypes = (wt.DWORD, wt.DWORD, wt.HMODULE, event_proc, wt.DWORD,
                                wt.DWORD, wt.DWORD)
        self.listen.restype = wt.HANDLE
        self.stop = user.UnhookWinEvent
        self.stop.argtypes, self.stop.restype = [wt.HANDLE], wt.BOOL
        self.peek = user.PeekMessageW
        self.peek.argtypes = (ct.POINTER(wt.MSG), wt.HWND, wt.UINT, wt.UINT, wt.UINT)
        self.peek.restype = wt.BOOL

    def record(self, hook, event, hwnd, obj, index, thread, timestamp):
        # PID filtering is done at registration. A dialog may already have
        # disappeared by delivery, so do not rely on its HWND still being valid.
        self.stats["foregroundEvents"] += 1
        self.stats["foregroundObserved"] = True

    def __enter__(self):
        # EVENT_SYSTEM_FOREGROUND only. WINEVENT_OUTOFCONTEXT runs here and
        # loads no code in the test process or in unrelated applications.
        self.handle = self.listen(3, 3, None, self.callback, self.pid, 0, 0)
        if not self.handle:
            raise ct.WinError(ct.get_last_error())
        self.stats["monitoring"] = True
        return self

    def pump(self):
        # PeekMessage dispatches pending out-of-context events. Leave unrelated
        # messages in the queue of the calling thread (PM_NOREMOVE).
        msg = wt.MSG()
        self.peek(ct.byref(msg), None, 0, 0, 0)
        if self.stats["foregroundEvents"]:
            raise ValueError("Test child received a foreground event")

    def __exit__(self, kind, exc, trace):
        if not self.stop(self.handle) and exc is None:
            raise ct.WinError(ct.get_last_error())


class Guard:
    def __init__(self, win, pid):
        self.win, self.pid = win, pid
        self.handle = None
        self.stats = dict(childPid=pid, polls=0, showRequests=0, visibleSamples=0,
                          foregroundObserved=False, mode="passive", noActivateVerified=False)

    def poll(self):
        w, receipt = self.win, self.stats
        receipt["polls"] += 1
        if w.owner(w.foreground()) == self.pid:
            receipt["foregroundObserved"] = True
            raise ValueError("Test child became foreground")
        hwnd = self.handle or w.find(self.pid)
        if not hwnd:
            return
        if w.owner(hwnd) != self.pid:
            if self.handle:
                return  # Teardown. Never search for or show a replacement.
            raise ValueError("Window ownership changed before show")
        style = w.style(hwnd, -20)  # GWL_EXSTYLE
        if not style & NOACTIVATE or style & TOPMOST:
            if w.owner(hwnd) != self.pid and self.handle:
                return
            raise ValueError("Refused a focusable or topmost test window")
        receipt["noActivateVerified"] = True
        if self.handle is None:
            if w.visible(hwnd) or w.minimized(hwnd) or w.owner(hwnd) != self.pid:
                raise ValueError("Expected a hidden, child-owned SDL window")
            if not w.place(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SHOW_FLAGS):
                raise OSError("Failed to show the passive window")
            self.handle = hwnd
            receipt["showRequests"] += 1
        elif w.visible(hwnd) and not w.minimized(hwnd):
            receipt["visibleSamples"] += 1

    def validate(self):
        if (self.stats["showRequests"] != 1 or not self.stats["visibleSamples"]
                or self.stats["foregroundObserved"]):
            raise ValueError("No verified passive presentation window")


def run_passive(command, cwd, env, timeout):
    """Only for a test child in a private working directory with windowed config."""
    win = Windows()
    cwd = Path(cwd)
    settings = dict(env, JCE_WINDOW_HIDDEN="1", JCE_WINDOW_NOT_FOCUSABLE="1")
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    deadline = time.monotonic() + timeout
    with (cwd / "process.log").open("xb") as output:
        with subprocess.Popen(command, cwd=cwd, env=settings, stdout=output, stderr=subprocess.STDOUT,
                              startupinfo=startup, creationflags=subprocess.CREATE_NO_WINDOW) as child:
            guard = Guard(win, child.pid)
            try:
                with ForegroundEvents(child.pid, guard.stats) as events:
                    while child.poll() is None:
                        if time.monotonic() >= deadline:
                            raise subprocess.TimeoutExpired(command, timeout)
                        events.pump()
                        guard.poll()
                        time.sleep(.05)
                    events.pump()
                if child.returncode:
                    raise subprocess.CalledProcessError(child.returncode, command)
                guard.validate()
            except BaseException as exc:
                guard.stats["error"] = str(exc)
                if child.poll() is None:
                    child.terminate()
                    child.wait(timeout=5)
                raise
            finally:
                guard.stats["exitCode"] = child.returncode
                (cwd / "passive.json").write_text(json.dumps(guard.stats, indent=2))


def launch_application(exe, output, width, height, seconds, backend=None, adapter=None):
    """Start only a trusted JCE build supporting hidden and nonfocusable windows."""
    if not (8 <= width <= 8192 and 8 <= height <= 8192 and 1 <= seconds <= 3600):
        raise ValueError("Use dimensions 8..8192 and duration 1..3600 seconds")
    exe = Path(exe).resolve(strict=True)
    if not exe.is_file() or exe.suffix.lower() != ".exe":
        raise ValueError("Expected a JCE Windows executable")
    work = Path(output).resolve()
    work.mkdir(parents=True, exist_ok=False)
    (work / ".config").mkdir()
    (work / ".config/jce.ini").write_text(
        f"[window]\nwidth = {width}\nheight = {height}\nmaximized = false\nfullscreen = false\n")
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(("JCE_", "CINDERWATCH_"))}
    # Only the standalone test command pins the clock. Benchmarks supplying
    # their own environment to run_passive retain their chosen frame pacing.
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    try:
        from jce_determinism import DETERMINISM
    finally:
        sys.path.pop(0)
    env.update(DETERMINISM)
    env.update(JCE_MAX_SECONDS=str(seconds), JCE_LOG_FILE=str(work / "engine.log"))
    if backend:
        env["JCE_BACKEND"] = backend
    if adapter:
        env["JCE_GPU_ADAPTER"] = adapter
    run_passive([str(exe)], work, env, seconds+90)


def main():
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--desktop", type=Path, required=True, help="Trusted JCE application EXE")
    parser.add_argument("--output", type=Path, required=True, help="Fresh test directory")
    parser.add_argument("--size", default="1280x720", help="Requested window dimensions")
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--backend", help="JCE_BACKEND override")
    parser.add_argument("--adapter", help="JCE_GPU_ADAPTER override, for example 0x8086:0xA788")
    args = parser.parse_args()
    try:
        width, height = map(int, args.size.lower().split("x"))
        launch_application(args.desktop, args.output, width, height, args.seconds,
                           args.backend, args.adapter)
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        parser.exit(1, f"Passive GUI test failed. {exc}\n")


if __name__ == "__main__":
    main()
