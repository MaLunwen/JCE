"""The standalone editor's desktop-open gate requires actual persisted state."""
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.validation import desktop_open_smoke as smoke


class DesktopOpenSmokeControls(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name).resolve()
        self.label = "project-and-preview"
        self.profile = self.root / (self.label + "-profile")
        self.profile.mkdir()
        self.project = self.root / "sample-project"
        self.document = self.root / "资源 café α.txt"
        self.project_state = self.project / ".jce/editor-state.json"
        self.project_state.parent.mkdir(parents=True)
        self.session = self.profile / "editor-session.json"
        self.log = self.root / (self.label + "-engine.log")
        self.log.write_text(f"external file: action=project path='{self.project.as_posix()}'\n"
                            f"external file: action=preview path='{self.document.as_posix()}'\n", encoding="utf-8")

    def result(self, exit_code=0):
        return smoke.inspect_trial(self.root, self.label, exit_code, ["project", "preview"],
                                   "last_project", self.project, self.document)

    def test_markers_require_both_independent_state_owners(self):
        self.assertFalse(self.result()["ok"])
        self.session.write_text(json.dumps({"last_project": str(self.project)}))
        self.assertFalse(self.result()["ok"])
        for data in ([], {"kv": None}, {"kv": {"fileviewer.tab.0": str(self.root / "wrong")}}):
            self.project_state.write_text(json.dumps(data))
            self.assertFalse(self.result()["ok"])
        self.project_state.write_text(json.dumps({"kv": {"fileviewer.tab.0": str(self.document)}}))
        self.assertTrue(self.result()["ok"])
        self.assertFalse(self.result(1)["ok"])
        self.assertFalse(self.result("timeout")["ok"])
        self.log.write_text("external file: action=project path='wrong'\n", encoding="utf-8")
        self.assertFalse(self.result()["ok"])
        self.log.unlink()
        self.assertFalse(self.result()["ok"])

    def test_explicit_paths_and_clean_child_environment(self):
        with mock.patch.dict(os.environ, {"JCE_HEADLESS_BUILD_PROJECT": "bad", "JCE_KPI_AUTOPLAY": "1",
                                          "JCE_DEV_ASSETS": "external", "PATH": "kept"}):
            env = smoke.child_environment(self.profile, "test-engine.log")
        for key in ("JCE_HEADLESS_BUILD_PROJECT", "JCE_KPI_AUTOPLAY", "JCE_DEV_ASSETS"):
            self.assertNotIn(key, env)
        self.assertEqual(env["PATH"], "kept")
        self.assertEqual(env["JCE_EDITOR_PROFILE_DIR"], str(self.profile))
        self.assertEqual(env["JCE_WINDOW_HIDDEN"], "1")
        self.assertEqual(env["JCE_WINDOW_NOT_FOCUSABLE"], "1")
        self.assertEqual(env["JCE_MULTI_INSTANCE"], "1")
        self.assertGreater(float(env["JCE_MAX_SECONDS"]), 0)

    def test_warm_trial_needs_a_receiver_tab_and_an_acknowledged_non_gui_sender(self):
        manifest = self.root / "jce_project.json"
        manifest.write_text("{}")
        cold = [{"ok": True, "profile_locks": ["JCE-profile-1-2"]},
                {"ok": True, "profile_locks": ["JCE-profile-1-3"]}]
        for trial, (ack, client_gui, tab, accepted) in enumerate(
                ((True, False, True, True), (False, False, True, False),
                 (True, True, True, False), (True, False, False, False))):
            directory = self.root / str(trial)
            directory.mkdir()
            def start(cmd, cwd, env, **unused):
                self.assertNotIn("JCE_MULTI_INSTANCE", env)
                self.assertNotIn("JCE_WINDOW_HIDDEN", env)
                self.assertEqual(env["JCE_WINDOW_NOT_FOCUSABLE"], "1")
                profile = Path(env["JCE_EDITOR_PROFILE_DIR"])
                group = profile / "desktop-open-99"
                group.mkdir()
                (group / "owner").write_text("a" * 32)
                project = Path(cmd[-1])
                (profile / "editor-session.json").write_text(json.dumps({"last_project": str(project)}))
                (cwd / "warm-engine.log").write_text(
                    f"external file: action=project path='{project.as_posix()}'\n", encoding="utf-8")
                mock_primary = mock.Mock(returncode=0)
                mock_primary.poll.side_effect = [None, 0]
                return mock_primary
            def send(cmd, cwd, env, **unused):
                self.assertFalse(Path(cmd[-1]).is_absolute())
                self.assertNotIn("JCE_MULTI_INSTANCE", env)
                source = cwd / cmd[-1]
                if tab:
                    state = directory / "warm-project/.jce"
                    state.mkdir()
                    (state / "editor-state.json").write_text(
                        json.dumps({"kv": {"fileviewer.tab.0": str(source)}}))
                with (cwd / "warm-engine.log").open("a", encoding="utf-8") as log:
                    log.write(f"external file: action=preview path='{source.as_posix()}'\n")
                (cwd / "warm-sender-engine.log").write_text(
                    ("Desktop open request acknowledged by existing instance" if ack else "") +
                    ("desktop profile lock: JCE-profile-1-99" if client_gui else ""))
                return subprocess.CompletedProcess(cmd, 0)
            with mock.patch.object(subprocess, "Popen", side_effect=start), \
                    mock.patch.object(subprocess, "run", side_effect=send):
                result = smoke.warm_trial(Path(sys.executable), directory, manifest, cold)
            self.assertEqual(result["ok"], accepted, result)

    def test_clean_process_exit_alone_refuses_both_new_trials(self):
        result = self.root / "fresh"
        with mock.patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 0)) as run:
            with mock.patch.object(sys, "stdout", io.StringIO()):
                self.assertEqual(smoke.main(["--editor", sys.executable, "--output", str(result)]), 1)
            self.assertEqual(run.call_count, 2)
            first, second = run.call_args_list
            self.assertEqual(first.args[0][1], "--")
            self.assertTrue(Path(first.args[0][2]).is_absolute())
            self.assertFalse(Path(second.args[0][2]).is_absolute())
            self.assertEqual(second.kwargs["cwd"], result)
        checks = json.loads((result / "checks.json").read_bytes())
        self.assertFalse(checks["ok"])
        self.assertTrue(all(row["exit"] == 0 and not row["session_matches"] for row in checks["trials"][:2]))
        self.assertEqual(checks["trials"][2]["reason"], "isolated profile locks not proven")
        with self.assertRaises(SystemExit), mock.patch.object(sys, "stderr", io.StringIO()):
            smoke.main(["--editor", sys.executable, "--output", str(result)])
        missing = self.root / "missing"
        with self.assertRaises(SystemExit), mock.patch.object(sys, "stderr", io.StringIO()):
            smoke.main(["--editor", str(missing), "--output", str(self.root / "unused")])
        self.assertFalse((self.root / "unused").exists())


if __name__ == "__main__":
    unittest.main()
