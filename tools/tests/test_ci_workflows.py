"""Execute the inline admission steps in the shipped Actions workflows."""
from contextlib import redirect_stdout
from copy import deepcopy
from datetime import date, datetime, time, timedelta, timezone
import io
import json
import os
import shutil
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from urllib.error import HTTPError

import yaml


ROOT = Path(__file__).resolve().parents[2]
WORKFLOWS = ROOT / ".github" / "workflows"
MAIN = yaml.safe_load((WORKFLOWS / "ci.yml").read_text(encoding="utf-8"))
ADMISSION = {s["id"]: s["run"] for s in MAIN["jobs"]["changes"]["steps"] if "run" in s}


class WorkflowPolicyTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.output = self.root / "outputs"
        self.event_path = self.root / "event.json"
        self.env = {
            "CHECKOUT_OUTCOME": "success", "GITHUB_OUTPUT": str(self.output), "GITHUB_EVENT_PATH": str(self.event_path),
            "GITHUB_REPOSITORY": "test/repo", "GITHUB_RUN_ID": "123",
            "GITHUB_API_URL": "https://api.github.test", "GH_TOKEN": "test-token",
        }

    def evaluate(self, step, event):
        self.output.unlink(missing_ok=True)
        with patch.dict(os.environ, {**self.env, "GITHUB_EVENT_NAME": event}), redirect_stdout(io.StringIO()):
            exec(compile(ADMISSION[step], f"<ci.yml:{step}>", "exec"), {})
        return self.output.read_text(encoding="utf-8").strip()

    def test_events_schedule_and_off_week_checkout(self):
        events = {p.name: yaml.safe_load(p.read_text(encoding="utf-8"))["on"] for p in WORKFLOWS.glob("*.yml")}
        self.assertEqual(set(events["ci.yml"]), {"push", "schedule"})
        self.assertEqual(set(events["ci-architecture.yml"]), {"push", "workflow_call"})
        self.assertEqual(set(events["line-endings.yml"]), {"push"})
        self.assertEqual(events["ci.yml"]["schedule"], [{"cron": "17 4 * * 1"}])
        self.assertEqual(events["ci.yml"]["push"]["branches"], ["**"])
        jobs = MAIN["jobs"]
        checkout = next(s for s in jobs["changes"]["steps"] if s.get("uses", "").startswith("actions/checkout"))
        self.assertEqual(checkout["if"], "github.event_name == 'push'")
        self.assertIn("needs.changes.outputs.active == 'true'", jobs["scheduled-architecture"]["if"])
        self.assertEqual(jobs["scheduled-architecture"]["uses"], "./.github/workflows/ci-architecture.yml")

    def test_push_without_service_and_metadata_failure(self):
        with patch("urllib.request.urlopen", side_effect=HTTPError("url", 503, "unavailable", {}, None)) as request:
            self.assertEqual(self.evaluate("cadence", "push"), "active=true")
            request.assert_not_called()
            with self.assertRaises(HTTPError):
                self.evaluate("cadence", "schedule")
            request.assert_called_once()
            self.assertFalse(self.output.exists())

    def test_utc_weeks_across_year_boundaries(self):
        first = date(2023, 12, 25)
        previous = None
        for n in range(1050):
            monday = first + timedelta(weeks=n)
            # Model a delayed runner through the run's stable UTC creation time.
            created = datetime.combine(monday, time(4, 17), tzinfo=timezone.utc)
            record = io.BytesIO(json.dumps({"created_at": created.isoformat()}).encode())
            with patch("urllib.request.urlopen", return_value=record) as get:
                active = self.evaluate("cadence", "schedule") == "active=true"
                args, kwargs = get.call_args
                self.assertEqual(args[0].full_url, "https://api.github.test/repos/test/repo/actions/runs/123")
                self.assertEqual(kwargs["timeout"], 15)
            if monday == date(2024, 1, 1):
                self.assertTrue(active)
            if previous is not None:
                self.assertNotEqual(active, previous, monday)
            previous = active

    def test_real_push_diffs_and_new_branch(self):
        repo = self.root / "repo"
        subprocess.run(["git", "init", "-q", repo], check=True)
        def git(*args):
            return subprocess.check_output(["git", "-C", str(repo), "-c", "user.name=test",
                                            "-c", "user.email=test@example.invalid", *args]).decode().strip()

        def classify(base, checkout=repo):
            self.event_path.write_text(json.dumps({"before": base}), encoding="utf-8")
            previous = Path.cwd()
            try:
                os.chdir(checkout)
                return self.evaluate("paths", "push")
            finally:
                os.chdir(previous)

        (repo / "a.c").write_text("test\n", encoding="utf-8")
        git("add", ".")
        git("commit", "-qm", "code")
        base = git("rev-parse", "HEAD")
        (repo / "notes.md").write_text("notes\n", encoding="utf-8")
        git("add", ".")
        git("commit", "-qm", "docs")
        self.assertEqual(classify(base), "native=false")
        shallow = self.root / "shallow"
        subprocess.run(["git", "clone", "-q", "--depth=1", repo.as_uri(), str(shallow)], check=True)
        first = subprocess.run(["git", "-C", str(shallow), "cat-file", "-e", base], capture_output=True)
        self.assertNotEqual(first.returncode, 0)
        self.assertEqual(classify(base, shallow), "native=false")
        subprocess.run(["git", "-C", str(shallow), "cat-file", "-e", base], check=True)
        self.env["CHECKOUT_OUTCOME"] = "failure"
        self.assertEqual(classify(base), "native=true")
        self.env["CHECKOUT_OUTCOME"] = "success"
        prior = git("rev-parse", "HEAD")
        git("mv", "a.c", "a.md")
        git("commit", "-qm", "removed code")
        self.assertEqual(classify(prior), "native=true")
        self.assertEqual(classify("0" * 40), "native=true")
        self.assertEqual(classify("f" * 40), "native=true")
        self.assertEqual(self.evaluate("paths", "schedule"), "native=true")

    def test_optional_steps_cannot_hide_required_failures(self):
        jobs = MAIN["jobs"]
        for name in ("build", "unit-tests", "lint"):
            self.assertNotIn("continue-on-error", jobs[name])
            self.assertNotIn("advisory", jobs[name]["needs"])
        for job in ("build", "unit-tests"):
            for step in jobs[job]["steps"]:
                if step.get("continue-on-error"):
                    self.assertIn(step["name"], {"Restore Conan package cache", "Save Conan package cache",
                                                 "Warm the verified Lua source cache", "Measure built SDK consumers",
                                                 "Upload SDK size reports"})
                    self.assertLessEqual(step["timeout-minutes"], 5)
        windows = next(s for s in jobs["build"]["steps"] if "--smoke" in s.get("run", ""))
        self.assertNotIn("continue-on-error", windows)
        self.assertIn("--profiling off --smoke", windows["run"])
        self.assertIn("github.event.repository.default_branch", windows["if"])
        self.assertNotIn("continue-on-error", jobs["sdk-consumer"])

    def assert_source_checks(self, jobs):
        # The archive supports both an advisory baseline and worktrees that
        # already enforce these checks inside the required lint job.
        gates = {
            "full_lint": ("python tools/lint/run_all.py", 14),
            "audit_units": ('python -m unittest discover -s tools/audit/tests -p "test_*.py" -v', 6),
            "arch_audit": ("python tools/audit/run_architecture_audit.py", 10),
        }
        active = "needs.changes.outputs.active == 'true'"
        self.assertEqual(jobs["lint"]["if"], active)
        advisory = "advisory" in jobs
        owner = "advisory" if advisory else "lint"
        job = jobs[owner]
        steps = job["steps"]
        self.assertEqual(job["needs"], "changes")
        self.assertEqual(job["if"], "github.event_name == 'schedule' && " + active if advisory else active)
        self.assertEqual(job.get("continue-on-error", False), advisory)
        deps = next(s for s in steps if s.get("name") == "Install lint test prerequisites")
        self.assertNotIn("if", deps)
        self.assertNotIn("continue-on-error", deps)
        self.assertIn('"conan>=2.0,<3" "PyYAML>=6,<7"', deps["run"])
        self.assertIn("conan profile detect --force", deps["run"])
        for gate, (command, limit) in gates.items():
            matches = [(key, s) for key, node in jobs.items() for s in node.get("steps", ())
                       if s.get("id") == gate or s.get("run", "").strip() == command]
            self.assertEqual(len(matches), 1, gate)
            key, step = matches[0]
            self.assertEqual((key, step.get("id"), step.get("run")), (owner, gate, command))
            self.assertLess(steps.index(deps), steps.index(step))
            self.assertIs(step.get("continue-on-error"), True)
            self.assertEqual(step["timeout-minutes"], limit)
            if advisory:
                self.assertNotIn("if", step)
            else:
                self.assertEqual(step["if"], "${{ !cancelled() }}")
        summaries = [(key, s) for key, node in jobs.items() for s in node.get("steps", ())
                     if s.get("id") == "source_gate_summary" or s.get("name") == "Summarize advisory diagnostics"]
        self.assertEqual(len(summaries), 1)
        self.assertEqual(summaries[0][0], owner)
        summary = summaries[0][1]
        self.assertIs(summary, steps[-1])
        self.assertNotIn("continue-on-error", summary)
        if advisory:
            self.assertEqual(summary["if"], "${{ !cancelled() }}")
            self.assertIn("::warning::", summary["run"])
        else:
            self.assertEqual(summary["id"], "source_gate_summary")
            self.assertEqual(summary["if"], "${{ always() }}")
            self.assertEqual(summary["shell"], "bash")
            self.assertEqual(summary["env"], {
                name.upper()+"_OUTCOME": "${{ steps."+name+".outcome }}"
                for name in gates
            })

    def test_source_checks_have_one_owner_and_explicit_failure_policy(self):
        self.assert_source_checks(MAIN["jobs"])

    def test_duplicate_disabled_and_demoted_source_checks_are_rejected(self):
        cases = ["duplicate", "skipped", "replaced", "wrong_scope", "demoted_summary"]
        for case in cases:
            jobs = deepcopy(MAIN["jobs"])
            with self.subTest(case=case):
                owner = "advisory" if "advisory" in jobs else "lint"
                checks = jobs[owner]["steps"]
                gate = next(s for s in checks if s.get("id") == "full_lint")
                if case == "duplicate":
                    jobs["duplicate_gate"] = {"steps": [deepcopy(gate)]}
                elif case == "skipped":
                    gate["if"] = "false"
                elif case == "replaced":
                    gate["run"] = "echo skipped"
                elif case == "wrong_scope":
                    jobs[owner]["if"] = "github.event_name == 'pull_request'"
                else:
                    checks[-1]["continue-on-error"] = True
                with self.assertRaises(AssertionError):
                    self.assert_source_checks(jobs)

    def test_source_summary_reports_each_outcome(self):
        jobs = MAIN["jobs"]
        if "advisory" in jobs:
            step = jobs["advisory"]["steps"][-1]
            keys = ("DEPS", "LINT", "UNITS", "AUDIT")
        else:
            step = jobs["lint"]["steps"][-1]
            keys = ("FULL_LINT_OUTCOME", "AUDIT_UNITS_OUTCOME", "ARCH_AUDIT_OUTCOME")
        bash = shutil.which("bash")
        if not bash:
            self.skipTest("the CI summary executes on an Ubuntu runner with Bash")
        summary_path = self.root / "summary"
        for outcome in ("success", "failure", "skipped", "cancelled", ""):
            for key in keys:
                with self.subTest(key=key, outcome=outcome):
                    summary_path.unlink(missing_ok=True)
                    env = {**os.environ, **dict.fromkeys(keys, "success"),
                           "GITHUB_STEP_SUMMARY": str(summary_path), key: outcome}
                    if not outcome:
                        del env[key]
                    p = subprocess.run([bash, "-eo", "pipefail", "-c", step["run"]],
                                       env=env, capture_output=True, text=True)
                    expected_success = outcome == "success" or "advisory" in jobs
                    self.assertEqual(p.returncode == 0, expected_success)
                    message = summary_path.read_text()
                    if "advisory" in jobs:
                        self.assertIn("Full lint:", message)
                        self.assertEqual("::warning::" in p.stdout, outcome != "success")
                    else:
                        self.assertIn(outcome or "missing", message)
                        self.assertEqual("::error" in p.stdout, outcome != "success")

    def test_size_artifacts_measure_successful_scheduled_sdk_outputs(self):
        build = MAIN["jobs"]["build"]
        self.assertEqual(len(build["strategy"]["matrix"]["os"]), 3)
        collect, upload = build["steps"][-2:]
        guard = "success() && github.event_name == 'schedule' && needs.changes.outputs.active == 'true'"
        self.assertEqual(collect["if"], guard)
        self.assertEqual(upload["if"], guard + " && steps.sizes.outcome == 'success'")
        self.assertEqual(collect["id"], "sizes")
        self.assertTrue(collect["continue-on-error"] and upload["continue-on-error"])
        self.assertEqual([collect["timeout-minutes"], upload["timeout-minutes"]], [4, 2])
        folder = "${{ runner.temp }}/jce-consumer-sizes"
        self.assertEqual(collect["run"], f'python tools/collect_binary_sizes.py --output "{folder}"')
        self.assertEqual(upload["uses"], "actions/upload-artifact@v4")
        self.assertEqual(upload["with"]["path"].splitlines(), [f"{folder}/*.json", f"{folder}/overview.md"])
        self.assertEqual(upload["with"]["retention-days"], 30)
        self.assertIn("${{ runner.os }}-${{ runner.arch }}", upload["with"]["name"])
        self.assertIn("${{ github.run_attempt }}", upload["with"]["name"])
        sdk_steps = [s for s in build["steps"] if "scripts/jce.py sdk " in s.get("run", "")]
        self.assertEqual(len(sdk_steps), 2)  # mutually exclusive Windows smoke and ordinary build
        self.assertTrue(all(build["steps"].index(s) < build["steps"].index(collect) for s in sdk_steps))


if __name__ == "__main__":
    unittest.main()
