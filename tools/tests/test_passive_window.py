"""Exercise passive launch decisions without mapping a window or starting a game."""
from pathlib import Path
import runpy
import unittest
from unittest.mock import Mock


tool = runpy.run_path(str(Path(__file__).resolve().parents[1]/"validation/passive_window.py"))
guard = tool["Guard"]
flag = tool["NOACTIVATE"]


class PassiveTests(unittest.TestCase):
    def setUp(self):
        self.win = Mock()
        self.win.find.return_value = 12
        self.win.foreground.return_value = 11
        self.win.owner.side_effect = lambda h: {11: 4, 12: 5, 13: 5}.get(h, 0)
        self.win.style.return_value = flag
        self.win.visible.return_value = False
        self.win.minimized.return_value = False
        self.win.place.return_value = True
        self.g = guard(self.win, 5)

    def test_bottom_without_activation_or_restore(self):
        g, w = self.g, self.win
        g.poll()
        w.visible.return_value = True
        g.poll()
        w.minimized.return_value = True
        g.poll()
        g.validate()
        w.place.assert_called_once_with(12, 1, 0, 0, 0, 0, 0x4253)
        self.assertEqual(g.stats["visibleSamples"], 1)

    def test_hidden_sdl_probe_is_never_presented(self):
        win = self.win
        win.callback = lambda visit: visit
        win.name.side_effect = lambda h, output, size: setattr(output, "value", "SDL_app") or 7
        win.style.side_effect = lambda h, slot: flag if h == 13 else 0
        handles = [12]
        win.enumerate.side_effect = lambda visit, _: all(visit(h, 0) for h in handles)
        win.find.side_effect = lambda pid: tool["Windows"].find(win, pid)
        self.g.poll()
        win.place.assert_not_called()
        with self.assertRaises(ValueError):
            self.g.validate()
        win.visible.return_value = True
        with self.assertRaises(ValueError):
            self.g.poll()
        win.place.assert_not_called()
        win.visible.return_value = False
        handles.append(13)
        self.g.poll()
        win.place.assert_called_once_with(13, 1, 0, 0, 0, 0, 0x4253)

    def test_missing_or_unverified_window(self):
        self.win.find.return_value = None
        self.g.poll()
        with self.assertRaises(ValueError):
            self.g.validate()
        self.win.find.return_value = 11
        with self.assertRaises(ValueError):
            self.g.poll()
        self.win.place.assert_not_called()

    def test_refuse_focusable_topmost_or_previously_visible(self):
        for style, visible in ((0, False), (flag | 8, False), (flag, True)):
            self.win.style.return_value = style
            self.win.visible.return_value = visible
            with self.assertRaises(ValueError):
                self.g.poll()
        self.win.place.assert_not_called()

    def test_foreground_including_child_dialog_invalidates_result(self):
        self.g.poll()
        self.win.visible.return_value = True
        self.g.poll()
        self.win.foreground.return_value = 13
        with self.assertRaises(ValueError):
            self.g.poll()
        with self.assertRaises(ValueError):
            self.g.validate()
        self.assertEqual(self.win.place.call_count, 1)

    def test_teardown_cannot_promote_reused_handle(self):
        self.g.poll()
        self.win.owner.side_effect = lambda hwnd: 6
        self.g.poll()
        self.assertEqual(self.win.place.call_count, 1)
        self.assertEqual(self.g.stats["visibleSamples"], 0)

    def test_private_window_config_and_environment(self):
        import tempfile
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / "app.exe"
            exe.touch()
            out = Path(folder) / "test"
            launch = tool["launch_application"]
            fake = Mock()
            with patch.dict(launch.__globals__, run_passive=fake), patch.dict(
                "os.environ", JCE_LAUNCH_FULLSCREEN="1", JCE_BACKEND="bad", JCE_MULTI_INSTANCE="1"
            ):
                launch(exe, out, 1280, 720, 25, "vulkan", "0x8086:0xA788")
                with self.assertRaises(FileExistsError):
                    launch(exe, out, 1280, 720, 25)
            cmd, work, env, limit = fake.call_args.args
            self.assertEqual(fake.call_count, 1)
            self.assertEqual(cmd, [str(exe.resolve())])
            self.assertEqual(work, out.resolve())
            self.assertEqual(limit, 115)
            self.assertNotIn("JCE_MULTI_INSTANCE", env)
            self.assertNotIn("JCE_LAUNCH_FULLSCREEN", env)
            self.assertEqual(env["JCE_GPU_ADAPTER"], "0x8086:0xA788")
            self.assertEqual(env["JCE_BACKEND"], "vulkan")
            self.assertIn("JCE_FRAME_DT_FIXED", env)
            self.assertEqual(env["JCE_WINDOW_HIDDEN"], "1")
            self.assertIn("fullscreen = false", (out / ".config/jce.ini").read_text())

    def test_invalid_settings_do_not_start_a_child(self):
        with self.assertRaises(ValueError):
            tool["launch_application"]("missing.exe", "missing", 1, 720, 25)

    def test_transient_foreground_event_invalidates_receipt(self):
        kind = tool["ForegroundEvents"]
        events = kind.__new__(kind)
        events.stats = self.g.stats
        events.stats["foregroundEvents"] = 0
        events.peek = Mock()
        self.g.poll()
        self.win.visible.return_value = True
        self.g.poll()
        self.g.validate()
        # Dialog vanished before the next poll. The foreground now belongs
        # to another process, but the child event must still fail the test.
        events.record(1, 3, 0, 0, 0, 99, 100)
        self.g.poll()
        with self.assertRaises(ValueError):
            events.pump()
        with self.assertRaises(ValueError):
            self.g.validate()
        self.assertEqual(events.stats["foregroundEvents"], 1)

    def test_never_monitor_all_processes(self):
        with self.assertRaises(ValueError):
            tool["ForegroundEvents"](0, {})

    def test_style_change_fails_closed(self):
        self.g.poll()
        self.win.style.return_value = 0
        with self.assertRaises(ValueError):
            self.g.poll()
        self.assertEqual(self.win.place.call_count, 1)


if __name__ == "__main__":
    unittest.main()
