"""Real Git hook/index controls for one-authority JCE release versioning.

Tests run in temporary repositories; never touch the caller's Git index.
"""
from pathlib import Path
import contextlib
import importlib.util
import io
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]


class ReleaseSingleSourceControls(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="jce-version-fixture-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.environment = dict(os.environ)
        for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE"):
            self.environment.pop(name, None)
        for name in ("tools/lint/check_release_version.py", "tools/lint/sync_release_mirrors.py",
                     "tools/hooks/commit-msg", "tools/hooks/pre-commit"):
            dest = self.root / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / name, dest)
            if name.startswith("tools/hooks/"):
                dest.chmod(0o755)
        self.cmake = self.root / "CMakeLists.txt"
        self.cmake.write_text("cmake_minimum_required(VERSION 3.27)\nproject(JCE VERSION 0.14.0 LANGUAGES C)\n", encoding="utf-8")
        self.java = self.root / "engine/java/com/jce/JceRuntime.java"
        self.java.parent.mkdir(parents=True)
        self.java.write_text("package com.jce;\npublic final class JceRuntime {\n"
                             "    private static final int EXPECTED_API_VERSION = 0x000E0000;\n}\n", encoding="utf-8")
        self.readme = self.root / "README.md"
        self.readme.write_text("# JCE\n| Version | `0.14.0` (authoritative: `CMakeLists.txt`) |\n", encoding="utf-8")
        (self.root / ".gitignore").write_text("__pycache__/\n", encoding="utf-8")
        self.git("init", "-q")
        self.git("config", "user.name", "JCE Version Fixture")
        self.git("config", "user.email", "jce-version-fixture@example.invalid")
        self.git("config", "core.autocrlf", "false")
        self.git("add", ".")
        # Bootstrap HEAD, then turn on hooks. HEAD is a required input of
        # the original release gate; no external checkout or toolchain needed.
        self.git("-c", "core.hooksPath=nonexistent-hooks", "commit", "-qm", "v-0.14.0")
        self.git("config", "core.hooksPath", "tools/hooks")

    def git(self, *args, check=True, input=None, env=None):
        result = subprocess.run(["git", *args], cwd=self.root, capture_output=True, text=True,
                                input=input, env=self.environment if env is None else env)
        if check and result.returncode:
            self.fail("git " + " ".join(args) + " failed:\n" + result.stdout + "\n" + result.stderr)
        return result

    def tool(self, *args, env=None):
        return subprocess.run([sys.executable, str(self.root / "tools/lint/sync_release_mirrors.py"), *args],
                              cwd=self.root, capture_output=True, text=True,
                              env=self.environment if env is None else env)

    def tracked_state(self):
        return tuple(path.read_bytes() for path in
                     (self.cmake, self.java, self.readme, self.root / ".git/index"))

    def assert_refused_without_changes(self, *args, message):
        before = self.tracked_state()
        result = self.tool(*args)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(message, result.stderr)
        self.assertEqual(self.tracked_state(), before)

    def assert_mirror_contents(self, staged, working):
        for name, expected in staged.items():
            actual = subprocess.run(["git", "show", ":" + name], cwd=self.root,
                                    env=self.environment, capture_output=True, check=True).stdout
            self.assertEqual(actual, expected, "unrelated staged content changed: " + name)
        for name, expected in working.items():
            self.assertEqual((self.root / name).read_bytes(), expected,
                             "unrelated worktree content changed: " + name)

    def load_sync_owner(self):
        source = self.root / "tools/lint/sync_release_mirrors.py"
        spec = importlib.util.spec_from_file_location("release_sync_fixture", source)
        owner = importlib.util.module_from_spec(spec)
        with mock.patch.object(sys, "path", [str(source.parent), *sys.path]):
            spec.loader.exec_module(owner)
        self.assertEqual(owner.ROOT, self.root.resolve())
        return owner

    def stage_new_version(self):
        self.cmake.write_text(self.cmake.read_text().replace("0.14.0", "0.14.1"), encoding="utf-8")
        self.git("add", "CMakeLists.txt")

    def test_only_staged_cmake_change_commits_all_mirrors(self):
        self.stage_new_version()
        result = self.git("commit", "-m", "v-0.14.1, source version update", check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        # Git may suppress hook stdout on successful commits; verify the actual commit tree.
        self.assertIn("0x000E0100", self.git("show", "HEAD:engine/java/com/jce/JceRuntime.java").stdout)
        self.assertIn("| Version | `0.14.1`", self.git("show", "HEAD:README.md").stdout)
        self.assertFalse(self.git("status", "--porcelain").stdout.strip())

    def test_existing_commit_message_contract_not_bypassed(self):
        self.stage_new_version()
        result = self.git("commit", "-m", "ordinary fix", check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("commit subject must start v-0.14.1", result.stdout + result.stderr)
        self.assertEqual(self.git("log", "-1", "--format=%s").stdout.strip(), "v-0.14.0")
        self.assertIn("0x000E0100", self.git("show", ":engine/java/com/jce/JceRuntime.java").stdout)

    def test_unstaged_content_is_not_silently_added(self):
        self.stage_new_version()
        self.java.write_text(self.java.read_text() + "// intentionally unstaged change\n", encoding="utf-8")
        self.readme.write_text(self.readme.read_text() + "Unstaged design notes\n", encoding="utf-8")
        result = self.git("commit", "-m", "v-0.14.1", check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("intentionally unstaged", self.git("show", "HEAD:engine/java/com/jce/JceRuntime.java").stdout)
        self.assertNotIn("Unstaged design", self.git("show", "HEAD:README.md").stdout)
        self.assertIn("intentionally unstaged", self.java.read_text())
        self.assertIn("Unstaged design", self.readme.read_text())
        self.assertIn(" M engine/java/com/jce/JceRuntime.java", self.git("status", "--short").stdout)

    def test_readonly_check_does_not_write_or_stage(self):
        self.stage_new_version()
        index_before = (self.root / ".git/index").read_bytes()
        before = (self.java.read_bytes(), self.readme.read_bytes())
        files_before = {path.relative_to(self.root): (path.read_bytes(), path.stat().st_mtime_ns)
                        for path in self.root.rglob("*") if path.is_file()}
        for mode in ("--staged", "--working"):
            with self.subTest(mode=mode):
                result = self.tool(mode, "--check")
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(index_before, (self.root / ".git/index").read_bytes())
                self.assertEqual(before, (self.java.read_bytes(), self.readme.read_bytes()))
                files_after = {path.relative_to(self.root): (path.read_bytes(), path.stat().st_mtime_ns)
                               for path in self.root.rglob("*") if path.is_file()}
                self.assertEqual(files_after, files_before)

    def test_partial_staged_cmake_version_is_refused_without_mutation(self):
        self.stage_new_version()
        self.cmake.write_text(self.cmake.read_text().replace("0.14.1", "0.14.2"), encoding="utf-8")
        before = self.git("ls-files", "--stage").stdout
        result = self.tool("--staged")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("staged and worktree CMake versions differ", result.stderr)
        self.assertEqual(before, self.git("ls-files", "--stage").stdout)

    def test_idempotence_and_negative_jni_binding_control(self):
        self.stage_new_version()
        self.assertEqual(self.tool("--staged").returncode, 0)
        before = self.git("ls-files", "--stage").stdout
        self.assertEqual(self.tool("--staged").returncode, 0)
        self.assertEqual(before, self.git("ls-files", "--stage").stdout)
        self.assertEqual(self.tool("--staged", "--check").returncode, 0)
        self.java.write_text(self.java.read_text().replace("0x000E0100", "0x000E0000"), encoding="utf-8")
        self.git("add", "engine/java/com/jce/JceRuntime.java")
        msg = self.root / "COMMIT_MSG"
        msg.write_text("v-0.14.1", encoding="utf-8")
        gate = subprocess.run([sys.executable, "tools/lint/check_release_version.py",
                               "--commit-message-file", str(msg)], cwd=self.root,
                              capture_output=True, text=True)
        self.assertNotEqual(gate.returncode, 0)
        self.assertIn("0x000E0100", gate.stdout)

    def test_working_mode_preserves_crlf_and_never_stages(self):
        self.cmake.write_bytes(self.cmake.read_bytes().replace(b"0.14.0", b"0.14.1"))
        java = self.java.read_bytes().replace(b"\n", b"\r\n") + b"// unstaged Java text\r\n"
        readme = self.readme.read_bytes().replace(b"\n", b"\r\n") + b"Unstaged notes\r\n"
        self.java.write_bytes(java)
        self.readme.write_bytes(readme)
        index_before = (self.root / ".git/index").read_bytes()
        result = self.tool("--working")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.java.read_bytes(), java.replace(b"000E0000", b"000E0100"))
        self.assertEqual(self.readme.read_bytes(), readme.replace(b"`0.14.0`", b"`0.14.1`"))
        self.assertEqual((self.root / ".git/index").read_bytes(), index_before)
        before = self.tracked_state()
        self.assertEqual(self.tool("--working", "--check").returncode, 0)
        self.assertEqual(self.tool("--working").returncode, 0)
        self.assertEqual(self.tracked_state(), before)

    def test_staged_and_unstaged_bodies_and_index_mode_are_preserved(self):
        names = ("engine/java/com/jce/JceRuntime.java", "README.md")
        staged = {name: (self.root / name).read_bytes().replace(b"\n", b"\r\n")
                  + b"// staged body\r\n" for name in names}
        for name, data in staged.items():
            (self.root / name).write_bytes(data)
        self.git("add", "--", *names)
        self.git("update-index", "--chmod=+x", names[0])
        working = {name: data + b"// intentionally unstaged body\r\n" for name, data in staged.items()}
        for name, data in working.items():
            (self.root / name).write_bytes(data)
        self.stage_new_version()
        staged_cmake = self.git("show", ":CMakeLists.txt").stdout
        working_cmake = self.cmake.read_bytes() + b"# intentionally unstaged CMake setting\n"
        self.cmake.write_bytes(working_cmake)
        result = self.tool("--staged")
        self.assertEqual(result.returncode, 0, result.stderr)
        expected_index = {name: data.replace(b"000E0000", b"000E0100").replace(b"`0.14.0`", b"`0.14.1`")
                          for name, data in staged.items()}
        expected_work = {name: data.replace(b"000E0000", b"000E0100").replace(b"`0.14.0`", b"`0.14.1`")
                         for name, data in working.items()}
        self.assert_mirror_contents(expected_index, expected_work)
        self.assertTrue(self.git("ls-files", "--stage", "--", names[0]).stdout.startswith("100755 "))
        self.assertEqual(self.git("show", ":CMakeLists.txt").stdout, staged_cmake)
        self.assertEqual(self.cmake.read_bytes(), working_cmake)

    def test_whole_workfile_staging_mutation_is_rejected_by_body_oracle(self):
        self.stage_new_version()
        name = "engine/java/com/jce/JceRuntime.java"
        staged = self.java.read_bytes()
        working = staged + b"// must remain unstaged\n"
        self.java.write_bytes(working)
        source = self.root / "tools/lint/sync_release_mirrors.py"
        text = source.read_text(encoding="utf-8")
        old = 'updated_index = mirrors(staged, value, "staged")'
        self.assertEqual(text.count(old), 1)
        source.write_text(text.replace(old, 'updated_index = mirrors(work, value, "staged")'), encoding="utf-8")
        result = self.tool("--staged")
        self.assertEqual(result.returncode, 0, result.stderr)
        with self.assertRaisesRegex(AssertionError, "unrelated staged content changed"):
            self.assert_mirror_contents({name: staged.replace(b"000E0000", b"000E0100")},
                                        {name: working.replace(b"000E0000", b"000E0100")})

    def test_unrecognized_and_duplicate_sources_refuse_before_any_write(self):
        self.stage_new_version()
        paths = (self.cmake, self.java, self.readme)
        original = {path: path.read_bytes() for path in paths}
        for storage in ("worktree", "index"):
            for path in paths:
                for duplicate in (False, True):
                    with self.subTest(storage=storage, path=path.name, duplicate=duplicate):
                        for name, data in original.items():
                            name.write_bytes(data)
                        self.git("add", "--", *(str(name.relative_to(self.root)) for name in paths))
                        path.write_bytes(original[path] * 2 if duplicate else b"unrecognizable version source\n")
                        if storage == "index":
                            self.git("add", "--", str(path.relative_to(self.root)))
                            path.write_bytes(original[path])
                        self.assert_refused_without_changes("--staged", message="expected exactly one")

    def test_version_components_outside_packed_abi_are_refused(self):
        original = self.cmake.read_bytes()
        for value in (b"256.0.0", b"0.256.0", b"0.0.256"):
            with self.subTest(value=value):
                self.cmake.write_bytes(original.replace(b"0.14.0", value))
                self.git("add", "CMakeLists.txt")
                self.assert_refused_without_changes("--staged", message="8-bit ABI field")

    def test_invalid_java_literal_suffix_is_not_partially_rewritten(self):
        self.stage_new_version()
        original = self.java.read_bytes()
        for suffix in (b"0", b"L", b"_00"):
            with self.subTest(suffix=suffix):
                self.java.write_bytes(original.replace(b"0x000E0000", b"0x000E0000" + suffix))
                self.assert_refused_without_changes("--staged", message="unrecognizable Java ABI literal")

    def test_symlink_workfile_is_refused_without_touching_target(self):
        self.stage_new_version()
        target = self.root / "foreign-readme"
        target.write_bytes(self.readme.read_bytes())
        self.readme.unlink()
        try:
            self.readme.symlink_to(target)
        except (OSError, NotImplementedError) as error:
            self.skipTest("symlink creation unavailable: " + str(error))
        before = target.read_bytes()
        self.assert_refused_without_changes("--staged", message="symlink")
        self.assertTrue(self.readme.is_symlink())
        self.assertEqual(target.read_bytes(), before)

    def test_symlink_worktree_parent_is_refused(self):
        self.stage_new_version()
        parent = self.root / "engine/java"
        target = self.root / "saved-java"
        parent.rename(target)
        try:
            parent.symlink_to(target, target_is_directory=True)
        except (OSError, NotImplementedError) as error:
            self.skipTest("symlink creation unavailable: " + str(error))
        self.assert_refused_without_changes("--staged", message="symlink")
        self.assertTrue(parent.is_symlink())

    def test_index_symlink_mode_is_refused_even_when_workfile_is_regular(self):
        self.stage_new_version()
        oid = self.git("hash-object", "-w", "--stdin", input="foreign-readme").stdout.strip()
        self.git("update-index", "--cacheinfo", "120000," + oid + ",README.md")
        for mode in ("--working", "--staged"):
            self.assert_refused_without_changes(mode, message="symlink")

    def test_merge_conflicted_index_is_refused_in_both_modes(self):
        self.stage_new_version()
        oid = self.git("rev-parse", "HEAD:README.md").stdout.strip()
        records = "0 " + "0" * len(oid) + "\tREADME.md\n"
        records += "".join(f"100644 {oid} {stage}\tREADME.md\n" for stage in (1, 2, 3))
        self.git("update-index", "--index-info", input=records)
        self.assertTrue(self.git("ls-files", "--unmerged").stdout)
        for mode in ("--working", "--staged"):
            self.assert_refused_without_changes(mode, message="merge-conflicted")

    def test_existing_index_lock_is_preserved_and_refuses_before_workfile_changes(self):
        self.stage_new_version()
        lock = self.root / ".git/index.lock"
        lock.write_bytes(b"owned by another Git operation\n")
        self.assert_refused_without_changes("--staged", message="index.lock")
        self.assertEqual(lock.read_bytes(), b"owned by another Git operation\n")

    def test_explicit_alternate_index_is_the_only_index_updated(self):
        alternate = self.root / "alternate-index"
        primary = self.root / ".git/index"
        shutil.copy2(primary, alternate)
        before = primary.read_bytes()
        environment = {**self.environment, "GIT_INDEX_FILE": str(alternate)}
        self.cmake.write_bytes(self.cmake.read_bytes().replace(b"0.14.0", b"0.14.1"))
        self.git("add", "CMakeLists.txt", env=environment)
        result = self.tool("--staged", env=environment)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(primary.read_bytes(), before)
        self.assertIn("0x000E0100", self.git("show", ":engine/java/com/jce/JceRuntime.java", env=environment).stdout)
        self.assertIn("`0.14.1`", self.git("show", ":README.md", env=environment).stdout)
        self.assertFalse(alternate.with_name(alternate.name + ".lock").exists())

    def test_mid_write_and_index_publish_failures_restore_original_tracked_state(self):
        self.stage_new_version()
        owner = self.load_sync_owner()
        original_write = owner.replace_work_file
        original_replace = os.replace

        def fail_second_mirror(name, expected, updated):
            if name == owner.README_PATH:
                raise OSError("injected second mirror failure")
            original_write(name, expected, updated)

        def fail_index_publish(source, destination):
            if Path(destination) == self.root / ".git/index":
                raise OSError("injected index publish failure")
            return original_replace(source, destination)

        for target, attribute, replacement in ((owner, "replace_work_file", fail_second_mirror),
                                                (owner.os, "replace", fail_index_publish)):
            with self.subTest(attribute=attribute):
                before = self.tracked_state()
                output = io.StringIO()
                with mock.patch.dict(os.environ, self.environment, clear=True), \
                     mock.patch.object(target, attribute, side_effect=replacement), \
                     contextlib.redirect_stderr(output):
                    self.assertEqual(owner.main(["--staged"]), 1)
                self.assertIn("injected", output.getvalue())
                self.assertEqual(self.tracked_state(), before)
                self.assertFalse((self.root / ".git/index.lock").exists())

    def test_two_mib_source_limit_covers_working_inputs_and_index_blobs(self):
        self.stage_new_version()
        paths = (self.cmake, self.java, self.readme)
        original = {path: path.read_bytes() for path in paths}
        for storage, mode in (("worktree", "--working"), ("worktree", "--staged"), ("index", "--staged")):
            for path in paths:
                with self.subTest(storage=storage, mode=mode, path=path.name):
                    for name, data in original.items():
                        name.write_bytes(data)
                    self.git("add", "--", *(str(name.relative_to(self.root)) for name in paths))
                    data = original[path]
                    path.write_bytes(data + b" " * (2 * 1024 * 1024 + 1 - len(data)))
                    if storage == "index":
                        self.git("add", "--", str(path.relative_to(self.root)))
                        path.write_bytes(data)
                    self.assert_refused_without_changes(mode, message="source exceeds 2 MiB")

    def test_exactly_two_mib_source_is_admitted_and_preserves_body(self):
        self.stage_new_version()
        original = self.readme.read_bytes()
        source = original + b" " * (2 * 1024 * 1024 - len(original))
        self.readme.write_bytes(source)
        self.git("add", "README.md")
        result = self.tool("--staged")
        self.assertEqual(result.returncode, 0, result.stderr)
        expected = source.replace(b"`0.14.0`", b"`0.14.1`")
        self.assert_mirror_contents({"README.md": expected}, {"README.md": expected})

    def test_derived_size_growth_is_refused_before_any_write(self):
        self.cmake.write_bytes(self.cmake.read_bytes().replace(b"0.14.0", b"0.14.10"))
        original = self.readme.read_bytes()
        self.readme.write_bytes(original + b" " * (2 * 1024 * 1024 - len(original)))
        self.git("add", "CMakeLists.txt", "README.md")
        owner = self.load_sync_owner()
        for mode in ("--working", "--staged"):
            with self.subTest(mode=mode):
                before = self.tracked_state()
                output = io.StringIO()
                with mock.patch.dict(os.environ, self.environment, clear=True), \
                     mock.patch.object(owner, "git", wraps=owner.git) as commands, \
                     contextlib.redirect_stderr(output):
                    self.assertEqual(owner.main([mode]), 1)
                self.assertIn("source exceeds 2 MiB", output.getvalue())
                self.assertFalse(any(call.args[0] in ("hash-object", "update-index")
                                     for call in commands.call_args_list))
                self.assertEqual(self.tracked_state(), before)
                self.assertFalse((self.root / ".git/index.lock").exists())

    def test_source_limit_does_not_reject_a_large_valid_git_index(self):
        self.stage_new_version()
        self.git("config", "index.version", "2")
        self.git("config", "core.splitIndex", "false")
        oid = self.git("rev-parse", "HEAD:README.md").stdout.strip()
        records = "".join(f"100644 {oid}\tindex-size-fixture/{'x' * 80}/{number:05d}.txt\n"
                          for number in range(16000))
        self.git("update-index", "--index-info", input=records)
        self.assertGreater((self.root / ".git/index").stat().st_size, 2 * 1024 * 1024)
        before = self.git("ls-files", "--stage", "--", "index-size-fixture").stdout
        result = self.tool("--staged")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.git("ls-files", "--stage", "--", "index-size-fixture").stdout, before)
        self.assertIn("0x000E0100", self.git("show", ":engine/java/com/jce/JceRuntime.java").stdout)

    def test_source_growth_after_stat_uses_a_bounded_read(self):
        self.stage_new_version()
        original = self.java.read_bytes()
        self.java.write_bytes(original + b" " * (2 * 1024 * 1024 + 100 - len(original)))
        before = self.tracked_state()
        owner = self.load_sync_owner()
        original_stat, original_open = Path.lstat, Path.open
        requested_sizes = []

        def stale_size(path, *args, **kwargs):
            observed = original_stat(path, *args, **kwargs)
            if path == self.java:
                return SimpleNamespace(st_mode=observed.st_mode, st_size=len(original), st_file_attributes=0)
            return observed

        @contextlib.contextmanager
        def bounded_source(stream):
            with stream:
                class Reader:
                    def read(inner, size=-1):
                        self.assertGreater(size, 0, "source read was unbounded")
                        self.assertLessEqual(size, 2 * 1024 * 1024 + 1)
                        requested_sizes.append(size)
                        return stream.read(size)
                yield Reader()

        def open_port(path, *args, **kwargs):
            stream = original_open(path, *args, **kwargs)
            return bounded_source(stream) if path == self.java else stream

        output = io.StringIO()
        with mock.patch.dict(os.environ, self.environment, clear=True), \
             mock.patch.object(Path, "lstat", stale_size), mock.patch.object(Path, "open", open_port), \
             contextlib.redirect_stderr(output):
            self.assertEqual(owner.main(["--staged"]), 1)
        self.assertTrue(requested_sizes)
        self.assertIn("source exceeds 2 MiB", output.getvalue())
        self.assertEqual(self.tracked_state(), before)

    def test_controlled_windows_reparse_metadata_refuses_file_and_parent(self):
        """Real fixture bytes with a Windows stat-attribute port, not a Windows junction run."""
        self.stage_new_version()
        owner = self.load_sync_owner()
        original_stat = Path.lstat
        for target in (self.java, self.java.parents[2], self.root / ".git/index"):
            with self.subTest(target=target):
                before = self.tracked_state()
                def reparse_stat(path, *args, **kwargs):
                    observed = original_stat(path, *args, **kwargs)
                    if path == target:
                        return SimpleNamespace(st_mode=observed.st_mode, st_size=observed.st_size,
                            st_file_attributes=getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400))
                    return observed
                output = io.StringIO()
                with mock.patch.dict(os.environ, self.environment, clear=True), \
                     mock.patch.object(Path, "lstat", reparse_stat), contextlib.redirect_stderr(output):
                    self.assertEqual(owner.main(["--staged"]), 1)
                self.assertIn("reparse", output.getvalue())
                self.assertEqual(self.tracked_state(), before)

    def test_existing_release_gate_rejects_bad_derived_value_before_writes(self):
        self.stage_new_version()
        owner = self.load_sync_owner()
        original_mirror = owner.mirror_bytes
        def wrong_value(data, pattern, value, label):
            result = original_mirror(data, pattern, value, label)
            if pattern is owner.JAVA:
                self.assertIn(b"0x000E0100", result)
                result = result.replace(b"0x000E0100", b"0x000E0200")
            return result
        for mode in ("--working", "--staged"):
            with self.subTest(mode=mode):
                before = self.tracked_state()
                output = io.StringIO()
                with mock.patch.dict(os.environ, self.environment, clear=True), \
                     mock.patch.object(owner, "mirror_bytes", side_effect=wrong_value), \
                     mock.patch.object(owner, "git", wraps=owner.git) as commands, \
                     contextlib.redirect_stderr(output):
                    self.assertEqual(owner.main([mode]), 1)
                self.assertIn("existing release gate", output.getvalue())
                self.assertFalse(any(call.args[0] in ("hash-object", "update-index")
                                     for call in commands.call_args_list))
                self.assertEqual(self.tracked_state(), before)

    def test_prepared_index_gate_and_body_check_refuse_corruption_before_publish(self):
        self.stage_new_version()
        owner = self.load_sync_owner()
        original_git = owner.git
        for corruption in ("version", "body"):
            with self.subTest(corruption=corruption):
                before = self.tracked_state()
                def corrupt_private_index(*args, **kwargs):
                    result = original_git(*args, **kwargs)
                    if args[:3] == ("update-index", "-z", "--index-info") and kwargs.get("index"):
                        bad = self.java.read_bytes().replace(b"0x000E0000", b"0x000E0100")
                        bad = bad.replace(b"0x000E0100", b"0x000E0200") if corruption == "version" else bad + b"// unexpected staged body\n"
                        oid = original_git("hash-object", "-w", "--stdin", data=bad).strip().decode("ascii")
                        original_git("update-index", "--cacheinfo", "100644," + oid + "," + owner.JAVA_PATH,
                                     index=kwargs["index"])
                    return result
                output = io.StringIO()
                with mock.patch.dict(os.environ, self.environment, clear=True), \
                     mock.patch.object(owner, "git", side_effect=corrupt_private_index), \
                     contextlib.redirect_stderr(output):
                    self.assertEqual(owner.main(["--staged"]), 1)
                message = "existing release gate" if corruption == "version" else "reviewed version spans"
                self.assertIn(message, output.getvalue())
                self.assertEqual(self.tracked_state(), before)
                self.assertFalse((self.root / ".git/index.lock").exists())


if __name__ == "__main__":
    unittest.main()
