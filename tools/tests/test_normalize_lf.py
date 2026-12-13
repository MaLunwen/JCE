"""Exercise the normalization CLI and plan on actual dirty Git worktrees."""
import importlib.util
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

TOOL = Path(__file__).resolve().parents[1] / "normalize_lf.py"
spec = importlib.util.spec_from_file_location("normalize_lf", TOOL)
lf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lf)


class NormalizeLfTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.git("init", "-q")
        self.git("config", "core.autocrlf", "false")
        self.git("config", "core.excludesFile", str(self.root / "no-global-ignore"))
        self.put(".gitattributes", b"* text=auto eol=lf\n*.[bB][aA][tT] text eol=crlf\n"
                 b"*.[cC][mM][dD] text eol=crlf\n*.blob -text\nlibs/** linguist-vendored\n")
        self.put(".gitignore", b"*.ignored\n")
        self.put("src/old.py", b"base\n")
        self.put("staged.txt", b"staged only\n")
        self.git("add", "--", ".gitattributes", ".gitignore", "src/old.py", "staged.txt")

    def put(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def git(self, *args, data=None):
        return subprocess.run(["git", *args], cwd=self.root, input=data, check=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout

    def cli(self, *args):
        return subprocess.run([sys.executable, "-B", str(TOOL), "--root", str(self.root), *args],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def test_dirty_worktree_index_and_byte_contract(self):
        before = self.git("ls-files", "--stage", "-z")
        self.put("src/old.py", b"\xef\xbb\xbfmodified\r\nlast\runit\n\xe9")
        self.put("tools/build/new.py", b"new\r\n")
        self.put("engine/src/build/new.cpp", b"src\r\n")
        no_change = {"clean": b"ok\n", "empty": b"",
                     "x.BaT": b"@echo off\r\n", "y.cMd": b"echo hi\r\n",
                     "data.blob": b"declared binary\r\n", "v.MiDi": b"printable\r\n",
                     "x.HEIC": b"printable\r\n", "deep/foo.ignored": b"ignored\r\n",
                     "third_party/x.h": b"vendor\r\n", "_workspace/x.h": b"reference\r\n",
                     "libs/copied.txt": b"vendored\r\n", "build/cache.h": b"build\r\n",
                     "UTF16": b"\xff\xfe\xd1\x03\r\n", "utf32": b"\0\0\xfe\xff\r\n",
                     "late-nul": b"a" * 9000 + b"\r\n\0",
                     "late-control": b"a" * 8500 + b"\r\n\x04",
                     "pdf": b"%PDF-1.6\r\n", "staged.txt": b"unstaged without EOL"}
        for name, data in no_change.items():
            self.put(name, data)
        with self.subTest(mode="check"):
            self.assertEqual(self.cli("--check").returncode, 1)
            self.assertIn(b"\r", (self.root / "src/old.py").read_bytes())
        edited = {x[0] for x in lf.plan(self.root, exclude={"tools/build/new.py"})}
        self.assertEqual(edited, {"src/old.py", "engine/src/build/new.cpp"})
        self.assertEqual(self.cli("--fix").returncode, 0)
        self.assertEqual((self.root / "src/old.py").read_bytes(), b"\xef\xbb\xbfmodified\nlast\nunit\n\xe9")
        self.assertEqual((self.root / "tools/build/new.py").read_bytes(), b"new\n")
        for name, data in no_change.items():
            self.assertEqual((self.root / name).read_bytes(), data, name)
        self.assertEqual(self.git("ls-files", "--stage", "-z"), before)
        self.assertEqual(self.git("show", ":staged.txt"), b"staged only\n")
        self.assertEqual(self.cli().returncode, 0)
        self.assertFalse(list(lf.plan(self.root)))

    def test_preserves_mode_and_detects_changed_file(self):
        p = self.put("runner.sh", b"run\r\n")
        p.chmod(0o755)
        name, old, new, mode = next(lf.plan(self.root))
        self.assertEqual(mode, stat.S_IMODE(p.stat().st_mode))
        p.write_bytes(b"concurrent\r\n")
        with self.assertRaisesRegex(RuntimeError, "changed"):
            lf.replace_checked(self.root, name, old, new, mode)
        self.assertEqual(p.read_bytes(), b"concurrent\r\n")
        self.assertEqual(self.cli("--fix").returncode, 0)
        self.assertEqual(stat.S_IMODE(p.stat().st_mode), mode)
        self.assertFalse(list(p.parent.glob(".jce-lf-*")))

    def test_distinct_windows_path_and_handle_metadata(self):
        p = self.put("stable.c", b"unchanged content\r\n")
        real_fstat = os.fstat

        def windows_handle(fd):
            st = real_fstat(fd)
            values = {k: getattr(st, k) for k in lf._STAT_FIELDS}
            # On Windows a stable file's handle may report change time while
            # the pathname reports creation time. Each source remains stable.
            values["st_ctime_ns"] += 10000000
            return SimpleNamespace(**values)

        progress = []
        with mock.patch.object(os, "fstat", windows_handle):
            with p.open("rb") as f:
                self.assertNotEqual(p.lstat().st_ctime_ns, os.fstat(f.fileno()).st_ctime_ns)
            pending = list(lf.plan(self.root, on_progress=lambda n, total: progress.append((n, total))))
            self.assertEqual([x[0] for x in pending], ["stable.c"])
            lf.replace_checked(self.root, *pending[0])
        self.assertEqual(p.read_bytes(), b"unchanged content\n")
        self.assertEqual(progress, [(0, 5), (5, 5)])

    def test_same_size_timestamp_replacement_detected_by_path(self):
        p = self.put("a.c", b"before\r\n")
        fresh = self.put("replacement", b"edited\r\n")
        st = p.lstat()
        os.utime(fresh, ns=(st.st_atime_ns, st.st_mtime_ns))
        real_open = os.open

        def replace_then_open(path, flags, *args):
            os.replace(fresh, p)
            return real_open(path, flags, *args)

        with mock.patch.object(os, "open", replace_then_open):
            with self.assertRaisesRegex(RuntimeError, "path check"):
                lf._read(self.root, "a.c", st)
        self.assertEqual(p.read_bytes(), b"edited\r\n")
        self.assertEqual(p.stat().st_mtime_ns, st.st_mtime_ns)

    def test_handle_detects_in_place_write_during_read(self):
        p = self.put("a.c", b"original\r\n")
        real_fstat = os.fstat
        calls = []

        def fstat_after_edit(fd):
            calls.append(fd)
            if len(calls) == 2:
                p.write_bytes(b"new user edit\r\n")
            return real_fstat(fd)

        with mock.patch.object(os, "fstat", fstat_after_edit):
            with self.assertRaisesRegex(RuntimeError, "handle check.*st_size"):
                lf._read(self.root, "a.c", p.lstat())
        self.assertEqual(p.read_bytes(), b"new user edit\r\n")

    def test_equal_size_restored_mtime_still_checks_exact_bytes_before_write(self):
        p = self.put("a.c", b"before\r\n")
        st = p.stat()
        row, = lf.plan(self.root)
        p.write_bytes(b"edited\r\n")
        os.utime(p, ns=(st.st_atime_ns, st.st_mtime_ns))
        with self.assertRaisesRegex(RuntimeError, "changed since the LF scan"):
            lf.replace_checked(self.root, *row)
        self.assertEqual(p.read_bytes(), b"edited\r\n")

    def test_index_check_is_read_only_and_opt_in(self):
        blob = self.git("hash-object", "-w", "--stdin", data=b"raw\r\n").strip().decode("ascii")
        self.git("update-index", "--add", "--cacheinfo", "100644," + blob + ",src/index.c")
        self.put("src/index.c", b"clean checkout\n")
        before = self.git("ls-files", "--stage", "-z")
        self.assertEqual(self.cli("--check").returncode, 0)
        result = self.cli("--check", "--check-index")
        self.assertEqual(result.returncode, 1)
        self.assertIn(b"index: src/index.c", result.stdout)
        self.assertEqual(self.git("ls-files", "--stage", "-z"), before)

    def test_index_lone_cr_uses_staged_object_and_excludes_binary(self):
        inputs = {"bare.c": b"one\rtwo\r", "binary": b"data\0\r",
                  "legacy.blob": b"opaque\r", "opaque": b"unreadable\x03\r", "good": b"clean\n"}
        for name, data in inputs.items():
            oid = self.git("hash-object", "-w", "--stdin", data=data).strip().decode("ascii")
            self.git("update-index", "--add", "--cacheinfo", "100644," + oid + "," + name)
            self.put(name, b"clean checkout\n")
        self.assertEqual(self.cli("--check").returncode, 0)
        self.assertEqual(list(lf.index_drift(self.root)), ["bare.c"])

    def test_planning_collects_all_path_errors_and_continues(self):
        for name in ("a", "b", "z"):
            self.put(name, b"drift\r\n")
        try:
            for name in ("a", "b"):
                os.link(self.root / name, self.root / (name + ".ignored"))
        except (OSError, NotImplementedError):
            self.skipTest("cannot create hardlinks on this host")
        errors = {}
        pending = list(lf.plan(self.root, on_error=errors.__setitem__))
        self.assertEqual(set(errors), {"a", "b"})
        self.assertEqual([row[0] for row in pending], ["z"])
        self.assertEqual((self.root / "z").read_bytes(), b"drift\r\n")

    def test_nested_repositories_and_checkout_link_placeholders(self):
        self.put("nested/member", b"private\r\n")
        (self.root / "nested/.git").mkdir()
        self.put("link", b"target\r\n")
        blob = self.git("hash-object", "-w", "--stdin", data=b"target").strip().decode("ascii")
        self.git("update-index", "--add", "--cacheinfo", "120000," + blob + ",link")
        tree = self.git("write-tree").strip().decode("ascii")
        commit = self.git("-c", "user.name=test", "-c", "user.email=test@example.invalid",
                          "commit-tree", tree, "-m", "fixture").strip().decode("ascii")
        self.git("update-index", "--add", "--cacheinfo", "160000," + commit + ",module")
        self.put("module", b"submodule placeholder\r\n")
        self.assertEqual(self.cli("--fix").returncode, 0)
        for name in ("link", "nested/member", "module"):
            self.assertIn(b"\r\n", (self.root / name).read_bytes())

    def test_parent_and_leaf_symlinks_protect_external_bytes(self):
        with tempfile.TemporaryDirectory() as outside:
            external = Path(outside) / "external"
            external.write_bytes(b"outside\r\n")
            try:
                (self.root / "alias").symlink_to(external)
                (self.root / "linked_dir").symlink_to(Path(outside), target_is_directory=True)
            except (OSError, NotImplementedError):
                self.skipTest("cannot create symlinks on this host")
            self.assertIsNone(lf._safe_info(self.root, "linked_dir/external"))
            self.assertEqual(self.cli("--fix").returncode, 0)
            self.assertEqual(external.read_bytes(), b"outside\r\n")
            self.assertTrue((self.root / "alias").is_symlink())

    def test_assume_unchanged_and_sparse_entries(self):
        self.put("src/old.py", b"dirty\r\n")
        self.put("staged.txt", b"dirty\r\n")
        self.git("update-index", "--assume-unchanged", "--", "src/old.py")
        self.git("update-index", "--skip-worktree", "--", "staged.txt")
        self.assertEqual(self.cli("--fix").returncode, 0)
        self.assertEqual((self.root / "src/old.py").read_bytes(), b"dirty\r\n")
        self.assertEqual((self.root / "staged.txt").read_bytes(), b"dirty\r\n")

    def test_hard_links_are_refused(self):
        first = self.put("double", b"both\r\n")
        try:
            os.link(first, self.root / "other")
        except (OSError, NotImplementedError):
            self.skipTest("cannot create hardlinks on this host")
        self.assertEqual(self.cli("--fix").returncode, 2)
        self.assertEqual(first.read_bytes(), b"both\r\n")
        self.assertTrue(os.path.samefile(first, self.root / "other"))

    @unittest.skipIf(os.name == "nt", "POSIX raw filename fixture")
    def test_non_utf8_filename(self):
        name = os.fsdecode(b"untracked-\xff\tname")
        self.put(name, b"C\r\n")
        self.assertEqual(self.cli("--fix").returncode, 0)
        self.assertEqual((self.root / name).read_bytes(), b"C\n")


if __name__ == "__main__":
    unittest.main()
