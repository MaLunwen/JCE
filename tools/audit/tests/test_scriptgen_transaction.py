"""Actual CLI additive-generation controls; selected-file fixtures, no compiler."""
from __future__ import annotations

import copy
import importlib
import io
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[3]
SCRIPTGEN = ROOT / "tools/scriptgen"
sys.path.insert(0, str(SCRIPTGEN))
core = importlib.import_module("scriptgen_core")
bindings = importlib.import_module("gen_script_bindings")
c_abi = importlib.import_module("gen_script_c_abi")


class _FaultingStagingStream:
    """Real temporary storage with explicit write/flush/close return faults."""
    def __init__(self, real, mode):
        self.real, self.mode = real, mode
        self.name = real.name

    def __enter__(self):
        return self

    def __exit__(self, *unused):
        self.close()

    def write(self, data):
        if self.mode == "write_and_close":
            raise OSError("primary write refusal")
        return self.real.write(data)

    def flush(self):
        if self.mode == "flush":
            raise OSError("controlled flush refusal")
        self.real.flush()

    def close(self):
        if self.mode == "still_open":
            raise OSError("controlled close refusal; stream remains open")
        try:
            self.flush()
        finally:
            self.real.close()
        if self.mode == "close":
            raise OSError("controlled close refusal")
        if self.mode == "write_and_close":
            raise OSError("secondary close refusal")


class _RefusingTemporaryUnlink:
    def __init__(self, path):
        self.path = path

    def __str__(self):
        return str(self.path)

    def __fspath__(self):
        return str(self.path)

    def unlink(self, missing_ok=False):
        if self.path.exists():
            raise PermissionError("controlled unlink refusal")
        self.path.unlink(missing_ok=missing_ok)


class ScriptgenTransactionTest(unittest.TestCase):
    def test_failed_rollback_staging_reports_retained_path_and_publication_cause(self):
        work = ROOT / "build/tests/scriptgen-transaction"
        work.mkdir(parents=True, exist_ok=True)
        native_temporary, native_replace = tempfile.NamedTemporaryFile, core.os.replace
        with tempfile.TemporaryDirectory(prefix="rollback-stage-", dir=work) as directory:
            folder = Path(directory)
            old, new, blocked = folder / "old.txt", folder / "new.txt", folder / "blocked.txt"
            old.write_bytes(b"original\r\n")
            streams, retained = [], []
            replace_count = 0

            def factory(**kwargs):
                # Three original stages succeed. The restoration stage's close
                # then refuses and leaves its real file open.
                mode = "still_open" if len(streams) == 3 else ""
                stream = _FaultingStagingStream(native_temporary(**kwargs), mode)
                streams.append(stream)
                return stream

            def owned_path(name):
                path = Path(name)
                if streams[-1].mode == "still_open":
                    retained.append(path)
                    return _RefusingTemporaryUnlink(path)
                return path

            def fail_third(source, target):
                nonlocal replace_count
                replace_count += 1
                if replace_count == 3:
                    raise OSError("primary publication refusal")
                return native_replace(source, target)

            try:
                with mock.patch.object(core, "tempfile", SimpleNamespace(NamedTemporaryFile=factory)), \
                        mock.patch.object(core, "Path", side_effect=owned_path), \
                        mock.patch.object(core, "os", SimpleNamespace(replace=fail_third)):
                    with self.assertRaisesRegex(OSError, "rollback incomplete") as caught:
                        core.publish_artefacts([(old, "changed\n"), (new, "new\n"), (blocked, "blocked\n")])
                self.assertEqual(str(caught.exception.__cause__), "primary publication refusal")
                self.assertEqual(len(retained), 1)
                self.assertIn(str(retained[0]), str(caught.exception))
                self.assertIn("controlled unlink refusal", str(caught.exception))
                self.assertEqual(old.read_bytes(), b"changed\n")
                self.assertFalse(new.exists())
                self.assertFalse(blocked.exists())
                self.assertEqual(list(folder.glob("*.tmp")), retained)
            finally:
                for stream in streams:
                    stream.real.close()
                for path in folder.glob("*.tmp"):
                    path.unlink()

    def test_writer_reports_cleanup_paths_without_losing_primary_failure(self):
        failure = OSError("primary publication refusal")
        failure.add_note("generated staging cleanup incomplete: retained-output.tmp: controlled unlink refusal")
        with mock.patch.object(core, "publish_artefacts", side_effect=failure), \
                mock.patch.object(sys, "stdout", new_callable=io.StringIO) as output:
            self.assertEqual(bindings.main(["--write"]), 1)
        self.assertIn("publication FAILED: primary publication refusal", output.getvalue())
        self.assertIn("retained-output.tmp", output.getvalue())
        self.assertIn("controlled unlink refusal", output.getvalue())

    def test_staging_flush_close_and_write_failures_publish_nothing(self):
        work = ROOT / "build/tests/scriptgen-transaction"
        work.mkdir(parents=True, exist_ok=True)
        native_temporary = tempfile.NamedTemporaryFile
        for mode in ("flush", "close", "write_and_close"):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory(prefix="stage-fault-", dir=work) as directory:
                folder = Path(directory)
                target = folder / "new.txt"
                old = folder / "old.txt"
                old.write_bytes(b"original\r\n")
                streams = []

                def factory(**kwargs):
                    stream = _FaultingStagingStream(native_temporary(**kwargs), mode)
                    streams.append(stream)
                    return stream

                try:
                    # Patch only this owner's tempfile binding. The stdlib
                    # provider, builtins and Path filesystem remain real.
                    with mock.patch.object(core, "tempfile", SimpleNamespace(NamedTemporaryFile=factory)):
                        message = "primary write refusal" if mode == "write_and_close" else f"controlled {mode} refusal"
                        with self.assertRaisesRegex(OSError, message) as caught:
                            core.publish_artefacts([(target, "new\n"), (old, "changed\n")])
                    self.assertFalse(target.exists())
                    self.assertEqual(old.read_bytes(), b"original\r\n")
                    self.assertEqual(list(folder.glob("*.tmp")), [])
                    if mode == "write_and_close":
                        self.assertIn("secondary close refusal", "\n".join(getattr(caught.exception, "__notes__", [])))
                finally:
                    for stream in streams:
                        stream.real.close()

    def test_staging_cleanup_refusal_preserves_primary_and_reports_owned_path(self):
        work = ROOT / "build/tests/scriptgen-transaction"
        work.mkdir(parents=True, exist_ok=True)
        native_temporary = tempfile.NamedTemporaryFile
        for earlier_stage in (False, True):
            with self.subTest(earlier_stage=earlier_stage), tempfile.TemporaryDirectory(prefix="stage-retained-", dir=work) as directory:
                folder = Path(directory)
                first, failed = folder / "first.txt", folder / "failed.txt"
                streams, owned = [], []

                def factory(**kwargs):
                    mode = "close" if earlier_stage and streams else ""
                    if not earlier_stage:
                        mode = "still_open"
                    stream = _FaultingStagingStream(native_temporary(**kwargs), mode)
                    streams.append(stream)
                    return stream

                def owned_path(name):
                    path = Path(name)
                    if not earlier_stage or path.name.startswith("first.txt."):
                        owned.append(path)
                        return _RefusingTemporaryUnlink(path)
                    return path

                try:
                    # A local path wrapper refuses only the selected owned
                    # temporary. No global Path/builtin IO method is replaced.
                    with mock.patch.object(core, "tempfile", SimpleNamespace(NamedTemporaryFile=factory)), \
                            mock.patch.object(core, "Path", side_effect=owned_path):
                        want = [(first, "first\n"), (failed, "failed\n")] if earlier_stage else [(failed, "failed\n")]
                        with self.assertRaisesRegex(OSError, "controlled close refusal") as caught:
                            core.publish_artefacts(want)
                    self.assertFalse(first.exists())
                    self.assertFalse(failed.exists())
                    self.assertEqual(len(owned), 1)
                    self.assertTrue(owned[0].exists())
                    notes = "\n".join(getattr(caught.exception, "__notes__", []))
                    self.assertIn(str(owned[0]), notes)
                    self.assertIn("cleanup", notes)
                    self.assertIn("controlled unlink refusal", notes)
                    self.assertEqual(list(folder.glob("*.tmp")), owned)
                finally:
                    # Fault quarantine only: retained paths are genuinely
                    # present until the fixture closes/unlinks its own files.
                    for stream in streams:
                        stream.real.close()
                    for path in folder.glob("*.tmp"):
                        path.unlink()

    def test_real_additive_write_both_entrypoints_and_fail_closed_checks(self):
        work = ROOT / "build/tests/scriptgen-transaction"
        work.mkdir(parents=True, exist_ok=True)
        members = core.parse_host_members(core.HEADER.read_text(encoding="utf-8"))
        man = core.load_manifest()
        outputs = [a.path.relative_to(ROOT) for a in bindings.all_artefacts(members, man)]
        outputs += [p.relative_to(ROOT) for p in (c_abi.PUBLIC_H, c_abi.GEN_C,
                    c_abi.DEF_FILE, c_abi.MAP_FILE, c_abi.EXPORTS_H)]
        sources = [p.relative_to(ROOT) for p in SCRIPTGEN.glob("*.py")]
        sources += [core.HEADER.relative_to(ROOT), core.SCRIPT_C.relative_to(ROOT),
                    core.MANIFEST.relative_to(ROOT)]
        sources += [p.relative_to(ROOT) for p in (ROOT / "tests/scripting/cpp").glob("*.cpp")
                    if not p.name.endswith(".gen.cpp")]
        sources += [Path("scripting/cpp/README.md")]
        with tempfile.TemporaryDirectory(prefix="fixture-", dir=work) as directory:
            fixture = Path(directory)
            for rel in dict.fromkeys(sources + outputs):
                if (ROOT / rel).is_file():
                    target = fixture / rel
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(ROOT / rel, target)
            before = {p: (fixture / p).read_bytes() if (fixture / p).exists() else None
                      for p in outputs}
            header = fixture / core.HEADER.relative_to(ROOT)
            header.write_text(header.read_text(encoding="utf-8").replace(
                "} JceScriptHost;", "    char *(*fixture_owned)(void *user);\n"
                "    void (*fixture_release)(void *user, char *payload);\n"
                "    bool (*scriptgen_fixture_probe)(void *user);\n} JceScriptHost;"),
                encoding="utf-8", newline="\n")
            authored = copy.deepcopy(man)
            authored["expose"].append({"name": "fixture_owned", "vtable": "fixture_owned",
                "shape": "owned_string_release", "release": "fixture_release", "since": 1})
            authored["expose"].append({"name": "scriptgen_fixture_probe",
                "vtable": "scriptgen_fixture_probe", "shape": "value_return", "since": 1})
            for key in ("host_members", "members_reached_by_generated"):
                authored["declared_totals"][key] += 3
            for key in ("expose", "table_keys"):
                authored["declared_totals"][key] += 2
            manifest = fixture / core.MANIFEST.relative_to(ROOT)

            def set_manifest(value):
                manifest.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8", newline="\n")

            def run(stem, *args, expected=0):
                result = subprocess.run([sys.executable, "-B", str(fixture / "tools/scriptgen" / (stem + ".py")), *args],
                    cwd=fixture, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                self.assertNotIn("Traceback", result.stdout + result.stderr)
                return result.stdout + result.stderr

            def snapshot():
                return {p: (fixture / p).read_bytes() if (fixture / p).exists() else None for p in outputs}

            def restore_original_outputs():
                for rel, value in before.items():
                    if value is None:
                        (fixture / rel).unlink(missing_ok=True)
                    else:
                        (fixture / rel).write_bytes(value)

            set_manifest(authored)
            for writer in ("gen_script_bindings", "gen_script_c_abi"):
                with self.subTest(writer=writer):
                    restore_original_outputs()
                    # Authored input genuinely grows while every generated output is stale.
                    run(writer, "--write")
                    run("gen_script_bindings")
                    run("gen_script_c_abi")
                    generated = json.loads((fixture / core.API_JSON.relative_to(ROOT)).read_text(encoding="utf-8"))
                    self.assertIn("scriptgen_fixture_probe", [e["name"] for e in generated["expose"]])
                    java_mock = (fixture / "tests/scripting/java/jce_java_diff_host.gen.c").read_text(encoding="utf-8")
                    self.assertIn("mk_fixture_release(void *user, char *payload)", java_mock)
                    self.assertIn("free(payload);", java_mock)
                    cpp_mock = (fixture / "tests/scripting/cpp/test_jce_script_cpp_differential.gen.cpp").read_text(encoding="utf-8")
                    self.assertIn("mk_fixture_release", cpp_mock)
                    python_mock = (fixture / "tests/scripting/python/jce_script_py_mock.gen.c").read_text(encoding="utf-8")
                    self.assertIn("CALL fixture_release(alloc#%d)", python_mock)
                    stamps = {p: (fixture / p).stat().st_mtime_ns for p in outputs}
                    self.assertIn("wrote 0 changed", run(writer, "--write"))
                    self.assertEqual(stamps, {p: (fixture / p).stat().st_mtime_ns for p in outputs})

            # A real renderer omission must fail prospective validation BEFORE publication.
            lua_emitter = fixture / "tools/scriptgen/emit_lua.py"
            original_emitter = lua_emitter.read_text(encoding="utf-8")
            omitted = '    jce_script_register_binding(L, s, "scriptgen_fixture_probe", l_jce_scriptgen_fixture_probe);\n'
            lua_emitter.write_text(original_emitter + "\n_original_emit = emit_bindings_c\n"
                "def emit_bindings_c(members, man):\n"
                f"    return _original_emit(members, man).replace({omitted!r}, '', 1)\n",
                encoding="utf-8", newline="\n")
            held = snapshot()
            self.assertIn("never registered", run("gen_script_bindings", "--write", expected=1))
            self.assertEqual(held, snapshot())
            lua_emitter.write_text(original_emitter, encoding="utf-8", newline="\n")

            abi_emitter = fixture / "tools/scriptgen/gen_script_c_abi.py"
            original_emitter = abi_emitter.read_text(encoding="utf-8")
            abi_emitter.write_text(original_emitter + "\n_original_header = emit_header\n"
                "def emit_header(api):\n"
                "    return ''.join(line for line in _original_header(api).splitlines(keepends=True) "
                "if 'jce_script_api_scriptgen_fixture_probe(' not in line)\n",
                encoding="utf-8", newline="\n")
            self.assertIn("declaration in the C ABI header", run("gen_script_bindings", "--write", expected=1))
            self.assertEqual(held, snapshot())
            abi_emitter.write_text(original_emitter, encoding="utf-8", newline="\n")

            lua = fixture / "engine/src/middleware/script/jce_script_bindings.gen.c"
            original = lua.read_text(encoding="utf-8")
            damaged, count = re.subn(r'^.*register_binding[^\n]*"scriptgen_fixture_probe"[^\n]*\n', "", original, flags=re.M)
            self.assertEqual(count, 1)
            lua.write_text(damaged, encoding="utf-8", newline="\n")
            self.assertIn("never registered", run("gen_script_bindings", expected=1))
            lua.write_text(original, encoding="utf-8", newline="\n")

            abi_header = fixture / c_abi.PUBLIC_H.relative_to(ROOT)
            original = abi_header.read_text(encoding="utf-8")
            damaged, count = re.subn(r'^.*jce_script_api_scriptgen_fixture_probe\([^\n]*\n', "", original, flags=re.M)
            self.assertEqual(count, 1)
            abi_header.write_text(damaged, encoding="utf-8", newline="\n")
            self.assertIn("declaration in the C ABI header", run("gen_script_bindings", expected=1))
            run("gen_script_c_abi", expected=1)
            abi_header.write_text(original, encoding="utf-8", newline="\n")

            cases = [("modifier", "unknown key", lambda m: m["expose"][-1].update(clampmin=0)),
                     ("member", "no_such_member", lambda m: m["expose"][-1].update(vtable="no_such_member")),
                     ("shape", "not_a_shape", lambda m: m["expose"][-1].update(shape="not_a_shape"))]
            for name, message, change in cases:
                invalid = copy.deepcopy(authored)
                change(invalid)
                set_manifest(invalid)
                held = snapshot()
                with self.subTest(invalid=name):
                    self.assertIn(message, run("gen_script_bindings", "--write", expected=1))
                    self.assertEqual(held, snapshot())
                    if name == "modifier":
                        self.assertIn(message, run("gen_script_c_abi", "--write", expected=1))
                        self.assertEqual(held, snapshot())

            removed = copy.deepcopy(authored)
            removed["expose"].pop()
            removed["internal"].append("scriptgen_fixture_probe")
            for key in ("expose", "table_keys", "members_reached_by_generated"):
                removed["declared_totals"][key] -= 1
            removed["declared_totals"]["members_reached_only_by_hand_written"] += 1
            set_manifest(removed)
            held = snapshot()
            self.assertIn("REMOVED expose[scriptgen_fixture_probe]", run("gen_script_bindings", "--write", expected=1))
            self.assertEqual(held, snapshot())
            set_manifest(authored)
            run("gen_script_bindings")
            run("gen_script_c_abi")

    def test_publication_rolls_back_bytes_and_prior_absence_on_io_failure(self):
        work = ROOT / "build/tests/scriptgen-transaction"
        work.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="publish-", dir=work) as directory:
            folder = Path(directory)
            new, old, blocked = folder / "new.txt", folder / "old.txt", folder / "blocked.txt"
            old.write_bytes(b"original\r\n")
            actual_replace = core.os.replace
            calls = 0

            def fail_third(source, target):
                nonlocal calls
                calls += 1
                if calls == 3:
                    raise OSError("controlled publication refusal")
                return actual_replace(source, target)

            with mock.patch.object(core.os, "replace", side_effect=fail_third):
                with self.assertRaisesRegex(OSError, "controlled publication refusal"):
                    core.publish_artefacts([(new, "new\n"), (old, "changed\n"), (blocked, "blocked\n")])
            self.assertFalse(new.exists())
            self.assertFalse(blocked.exists())
            self.assertEqual(old.read_bytes(), b"original\r\n")
            self.assertEqual(list(folder.glob("*.tmp")), [])
            self.assertEqual(core.publish_artefacts([(old, "changed\n")]), [old])
            stamp = old.stat().st_mtime_ns
            self.assertEqual(core.publish_artefacts([(old, "changed\n")]), [])
            self.assertEqual(old.stat().st_mtime_ns, stamp)


if __name__ == "__main__":
    unittest.main()
