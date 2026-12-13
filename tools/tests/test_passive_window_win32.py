"""Check real USER32 flags using a child inside a never-shown test parent."""
import os
import runpy
from pathlib import Path
import ctypes as ct
from ctypes import wintypes as wt
import unittest


class PassiveWin32(unittest.TestCase):
    def hidden_control(self, m):
        user = ct.WinDLL("user32", use_last_error=True)
        create = user.CreateWindowExW
        create.argtypes = (wt.DWORD, wt.LPCWSTR, wt.LPCWSTR, wt.DWORD, ct.c_int, ct.c_int,
                           ct.c_int, ct.c_int, wt.HWND, wt.HMENU, wt.HINSTANCE, ct.c_void_p)
        create.restype = wt.HWND
        destroy = user.DestroyWindow
        destroy.argtypes, destroy.restype = [wt.HWND], wt.BOOL
        # No WS_VISIBLE. Only the 1x1 child is allowed to receive SWP_SHOWWINDOW.
        parent = create(m["NOACTIVATE"] | 0x80, "STATIC", None, 0x80000000,
                        0, 0, 1, 1, None, None, None, None)
        self.assertTrue(parent)
        return user, parent

    @unittest.skipUnless(os.name == "nt", "Win32")
    def test_event_delivery_without_foreground_change(self):
        # Exercise the real out-of-context delivery and pump without switching
        # the foreground. Observe a hidden STATIC control's name change.
        import time
        m = runpy.run_path(str(Path(__file__).resolve().parents[1]/"validation/passive_window.py"))
        stats = {}
        monitor = m["ForegroundEvents"](os.getpid(), stats)
        listen = monitor.listen
        private_event = 0x800C  # EVENT_OBJECT_NAMECHANGE
        def substitute(start, end, module, proc, pid, tid, flags):
            self.assertEqual((start, end, module, pid, tid, flags),
                             (3, 3, None, os.getpid(), 0, 0))
            return listen(private_event, private_event, module, proc, pid, tid, flags)
        monitor.listen = substitute
        user, control = self.hidden_control(m)
        try:
            set_text = user.SetWindowTextW
            set_text.argtypes = (wt.HWND, wt.LPCWSTR)
            set_text.restype = wt.BOOL
            with monitor:
                self.assertTrue(set_text(control, "passive event test"))
                with self.assertRaisesRegex(ValueError, "foreground event"):
                    for _ in range(50):
                        monitor.pump()
                        time.sleep(.005)
                self.assertGreaterEqual(stats["foregroundEvents"], 1)
        finally:
            user.DestroyWindow(control)

    @unittest.skipUnless(os.name == "nt", "Win32")
    def test_observe_self_without_activating_windows(self):
        m = runpy.run_path(str(Path(__file__).resolve().parents[1]/"validation/passive_window.py"))
        stats = {}
        with m["ForegroundEvents"](os.getpid(), stats) as monitor:
            monitor.pump()
            self.assertTrue(stats["monitoring"])
            self.assertEqual(stats["foregroundEvents"], 0)

    @unittest.skipUnless(os.name == "nt", "Win32")
    def test_child_only_no_visible_top_level(self):
        m = runpy.run_path(str(Path(__file__).resolve().parents[1]/"validation/passive_window.py"))
        w = m["Windows"]()
        user, parent = self.hidden_control(m)
        create, destroy = user.CreateWindowExW, user.DestroyWindow
        try:
            self.assertFalse(w.visible(parent))
            child = create(m["NOACTIVATE"], "STATIC", None, 0x40000000,
                           0, 0, 1, 1, parent, None, None, None)
            self.assertTrue(child)
            self.assertTrue(w.style(child, -16) & 0x40000000)
            w.find = lambda pid: child
            guard = m["Guard"](w, os.getpid())
            guard.poll()
            self.assertEqual(guard.stats["showRequests"], 1)
            self.assertTrue(w.style(child, -16) & 0x10000000)
            self.assertFalse(w.visible(child))
            self.assertFalse(w.visible(parent))
            guard.poll()
            self.assertFalse(guard.stats["foregroundObserved"])
            with self.assertRaises(ValueError):
                guard.validate()  # A hidden ancestor cannot prove visible presentation.
        finally:
            destroy(parent)


if __name__ == "__main__":
    unittest.main()
