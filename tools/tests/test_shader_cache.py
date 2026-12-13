"""Shader cache invalidation, publication and concurrent ownership controls."""
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import os
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
spec = importlib.util.spec_from_file_location("shader_cache", TOOLS / "shader_cache.py")
cache = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cache)


class ShaderCacheTests(unittest.TestCase):
    def setUp(self):
        directory = TOOLS.parent / "build" / "tests" / "shader-cache"
        directory.mkdir(parents=True, exist_ok=True)
        self.temp = tempfile.TemporaryDirectory(dir=directory)
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.compiler = self.root / "compiler"
        self.source = self.root / "source.sc"
        self.include = self.root / "include.sh"
        self.varying = self.root / "varying.def.sc"
        self.output = self.root / "out.bin"
        for item in (self.compiler, self.source, self.include):
            item.write_bytes(b"initial")
        self.source.write_text('#include "include.sh"\nvoid main() {}\n', encoding="utf-8")
        self.varying.write_text("", encoding="utf-8")
        self.extra_inputs = []
        self.args = ["-f", str(self.source), "-o", str(self.output),
                     "--varyingdef", str(self.varying), "-O", "3"]
        self.calls = 0
        self.guard = threading.Lock()

    def fake_compile(self, command, check):
        self.assertTrue(check)
        with self.guard:
            self.calls += 1
        time.sleep(.02)
        Path(command[command.index("-o") + 1]).write_bytes(b"compiled")

    def invoke(self, args=None):
        return cache.compile_cached(self.compiler, args or self.args,
                                    [self.source, self.include, self.varying, *self.extra_inputs], self.root / "cache")

    @unittest.skipUnless(os.name == "nt", "Windows raw FCPP prefix contract")
    def test_windows_mixed_source_prefix_tracks_raw_fcpp_parent(self):
        nested = self.root / "nested"
        nested.mkdir()
        source = nested / "source.sc"
        source.write_text('#include "shared.sh"\n')
        native = nested / "shared.sh"
        native.write_text("float native_candidate;\n")
        actual = self.root / "shared.sh"
        actual.write_text('#include "raw-child.sh"\n')
        child = self.root / "raw-child.sh"
        child.write_text("float raw_prefix_dependency;\n")
        # Windows opens this source under nested/, but FCPP's final '/' is
        # before nested\\source.sc, so quoted-local shared.sh starts in root/.
        raw = self.root.as_posix() + "/nested\\source.sc"
        args = list(self.args)
        args[args.index("-f") + 1] = raw
        def compile_port(command, check):
            self.assertEqual(command[command.index("-f") + 1], raw)
            self.fake_compile(command, check)
        with patch.object(cache.subprocess, "run", compile_port):
            self.assertEqual(self.invoke(args), "miss")
            self.assertEqual(self.invoke(args), "hit")
            child.write_text("float changed_raw_prefix_dependency;\n")
            self.assertEqual(self.invoke(args), "miss")
            actual.write_text(actual.read_text() + "float changed_actual;\n")
            self.assertEqual(self.invoke(args), "miss")
            native.write_text("float changed_conservative_native;\n")
            self.assertEqual(self.invoke(args), "miss")
        self.assertEqual(self.calls, 4)

    @unittest.skipUnless(os.name == "nt", "Windows raw FCPP prefix contract")
    def test_windows_raw_prefix_creation_and_removal_are_namespace_inputs(self):
        nested = self.root / "nested"
        nested.mkdir()
        source = nested / "source.sc"
        source.write_text('#include "shared.sh"\n')
        native = nested / "shared.sh"
        native.write_text("float same_bytes;\n")
        actual = self.root / "shared.sh"
        args = list(self.args)
        args[args.index("-f") + 1] = self.root.as_posix() + "/nested\\source.sc"
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(args), "miss")
            actual.write_bytes(native.read_bytes())
            self.assertEqual(self.invoke(args), "miss")
            actual.unlink()
            self.assertEqual(self.invoke(args), "hit")
        self.assertEqual(self.calls, 2)

    def test_original_schema2_policy_is_not_admitted_as_current_proof(self):
        # Same dependency record for an include-free shader: only the explicit
        # proof policy separates a verified old-SCHEMA2 blob from the new owner.
        self.source.write_text("void main() {}\n")
        with patch.object(cache.subprocess, "run", self.fake_compile):
            with patch.object(cache, "DEPENDENCY_POLICY", "all-branches-literal-union-v1"):
                self.assertEqual(self.invoke(), "miss")
            self.assertEqual(self.invoke(), "miss")
            self.assertEqual(self.invoke(), "hit")
        self.assertEqual(self.calls, 2)

    def test_unrelated_water_change_keeps_fine_hit_without_compiler(self):
        water = self.root / "unrelated_water.sh"
        water.write_text("float unrelated_water;\n", encoding="utf-8")
        self.extra_inputs.append(water)
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
            water.write_text("float changed_unrelated_water;\n", encoding="utf-8")
            self.assertEqual(self.invoke(), "hit")
        self.assertEqual(self.calls, 1)

    def test_hit_and_different_output(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
            other = list(self.args)
            other[3] = str(self.root / "other.bin")
            self.assertEqual(self.invoke(other), "hit")
        self.assertEqual(self.calls, 1)
        self.assertEqual((self.root / "other.bin").read_bytes(), b"compiled")

    def test_verified_output_keeps_timestamp_on_hit_and_equal_recompile(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
            marker = 1_690_000_000_000_000_000
            os.utime(self.output, ns=(marker, marker))
            before = self.output.stat().st_mtime_ns
            self.assertEqual(self.invoke(), "hit")
            self.assertEqual(self.output.stat().st_mtime_ns, before)
            self.include.write_bytes(b"changed but identical generated bytecode")
            self.assertEqual(self.invoke(), "miss")
            self.assertEqual(self.output.stat().st_mtime_ns, before)
        self.assertEqual(self.calls, 2)

    def test_cache_hit_repairs_corrupt_local_output(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.invoke()
            self.output.write_bytes(b"corrupted")
            self.assertEqual(self.invoke(), "hit")
        self.assertEqual(self.calls, 1)
        self.assertEqual(self.output.read_bytes(), b"compiled")

    def test_each_content_and_flags_invalidates(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.invoke()
            for item in (self.compiler, self.source, self.include, self.varying):
                item.write_bytes(item.read_bytes() + b"\n// changed\n")
                self.assertEqual(self.invoke(), "miss")
            changed = list(self.args)
            changed[-1] = "0"
            self.assertEqual(self.invoke(changed), "miss")
        self.assertEqual(self.calls, 6)

    def test_corrupt_blob_recompiles(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.invoke()
            next((self.root / "cache").glob("*.bin")).write_bytes(b"corrupt")
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.output.read_bytes(), b"compiled")
        self.assertEqual(self.calls, 2)

    def test_concurrent_same_key_compiles_once(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            with ThreadPoolExecutor(max_workers=4) as pool:
                results = list(pool.map(lambda _: self.invoke(), range(4)))
        self.assertEqual(results.count("miss"), 1)
        self.assertEqual(self.calls, 1)

    def test_process_same_key_compiles_once(self):
        # Keep the subprocess protocol identical to the build's shaderc command.
        # Each worker uses its own output and shares the compiler and cache.
        fake = self.root / "fake_shaderc.py"
        counter = fake.with_name("calls.txt")
        fake.write_text(
            "from pathlib import Path\n"
            "import sys, time\n"
            "time.sleep(.05)\n"
            "with Path(__file__).with_name('calls.txt').open('a') as f: f.write('call\\n')\n"
            "Path(sys.argv[sys.argv.index('-o') + 1]).write_bytes(b'compiled')\n",
            encoding="utf-8")
        env = dict(os.environ, JCE_TEST_PYTHON=sys.executable, JCE_TEST_SHADERC=str(fake))
        if os.name == "nt":
            compiler = self.root / "shaderc.cmd"
            compiler.write_bytes(b'@"%JCE_TEST_PYTHON%" "%JCE_TEST_SHADERC%" %*\r\n')
        else:
            compiler = self.root / "shaderc"
            compiler.write_bytes(b'#!/bin/sh\nexec "$JCE_TEST_PYTHON" "$JCE_TEST_SHADERC" "$@"\n')
            compiler.chmod(0o755)

        children = []
        for number in range(4):
            args = [*self.args, "--type", "fragment", "--platform", "linux", "-p", "120", "-i", str(self.root)]
            args[args.index("-o") + 1] = str(self.root / f"process{number}.bin")
            command = [sys.executable, "-B", str(TOOLS / "shader_cache.py"),
                       "--compiler", str(compiler), "--cache", str(self.root / "cache")]
            for dependency in (self.source, self.varying, self.include):
                command.extend(["--input", str(dependency)])
            children.append(subprocess.Popen([*command, "--", *args], env=env,
                                             stdout=subprocess.PIPE,
                                             stderr=subprocess.PIPE, text=True))
        results = [child.communicate(timeout=20) for child in children]
        self.assertEqual([child.returncode for child in children], [0] * 4, results)
        statuses = [stdout.strip() for stdout, _ in results]
        self.assertCountEqual(statuses, ["ShaderCache: miss", *(["ShaderCache: hit"] * 3)])
        self.assertEqual(counter.read_text().splitlines(), ["call"])
        for number in range(4):
            self.assertEqual((self.root / f"process{number}.bin").read_bytes(), b"compiled")

    def test_literal_graph_tracks_nested_search_order_and_header_shadowing(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            incs = root / "includes"
            incs.mkdir()
            source = root / "fs_example.sc"
            header = incs / "shared.sh"
            leaf = incs / "leaf with space.sh"
            varying = root / "varying.def.sc"
            varying.write_text("")
            source.write_text('#include "shared.sh"\n// #include "unrelated.sh"\n')
            header.write_text('#include "leaf with space.sh"\n')
            leaf.write_text("float red = 1;")
            args = ["-f", str(source), "--varyingdef", str(varying), "-i", str(incs)]
            inputs, directories, cacheable = cache.shader_inputs(args)
            self.assertTrue(cacheable)
            self.assertEqual(inputs, {source, varying, header, leaf})
            self.assertIn(root, directories)
            (root / "unrelated.sh").write_text("// unrelated file")
            self.assertEqual(cache.shader_inputs(args)[0], inputs)
            shadow = root / "shared.sh"
            shadow.write_text("float different = 2;")
            self.assertEqual(cache.shader_inputs(args)[0], {source, varying, shadow})
            source.write_text("#include <shared.sh>\n")
            self.assertEqual(cache.shader_inputs(args)[0], inputs)

    def test_dynamic_include_records_native_dependency_and_bypasses_reuse(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            source, leaf, varying = root / "fs_dynamic.sc", root / "leaf.sh", root / "varying.def.sc"
            compiler, output, dep = root / "shaderc", root / "output.bin", root / "shader.d"
            compiler.write_bytes(b"fixture compiler identity")
            source.write_text('#define HEADER "leaf.sh"\n#include HEADER\n')
            leaf.write_text("float red = 1;")
            varying.write_text("")
            args = ["-f", str(source), "-o", str(output), "--type", "fragment", "--platform",
                    "linux", "-p", "120", "--varyingdef", str(varying), "-i", str(root), "-O", "3"]

            def compile_with_dependencies(command, check):
                self.assertTrue(check)
                self.assertIn("--depends", command)
                out = Path(command[command.index("-o") + 1])
                out.write_bytes(b"compiled")
                Path(str(out) + ".d").write_text(str(out) + ": " + chr(92) + "\n " + str(leaf) + "\n")

            with patch.object(cache.subprocess, "run", side_effect=compile_with_dependencies) as shaderc:
                for _ in range(2):
                    self.assertEqual(cache.compile_cached(compiler, args, [], root / "cache", dep), "miss")
                self.assertEqual(shaderc.call_count, 2)
            self.assertIn(leaf.name, dep.read_text())
            self.assertFalse(list((root / "cache").glob("*.bin")))

    def test_failure_preserves_local_and_does_not_publish(self):
        self.output.write_bytes(b"previous")
        with patch.object(cache.subprocess, "run", side_effect=subprocess.CalledProcessError(1, "compiler")):
            with self.assertRaises(subprocess.CalledProcessError):
                self.invoke()
        self.assertEqual(self.output.read_bytes(), b"previous")
        self.assertFalse(list((self.root / "cache").glob("*.bin")))

    def test_input_mutation_during_compile_does_not_publish(self):
        self.output.write_bytes(b"previous")
        def mutate(command, check):
            self.fake_compile(command, check)
            self.include.write_bytes(b"raced")
        with patch.object(cache.subprocess, "run", mutate):
            with self.assertRaisesRegex(RuntimeError, "inputs changed"):
                self.invoke()
        self.assertEqual(self.output.read_bytes(), b"previous")
        self.assertFalse(list((self.root / "cache").glob("*.bin")))

    def test_transitive_all_conditional_branches_and_varying_are_dependencies(self):
        left, right = self.root / "left.sh", self.root / "right.sh"
        left.write_text("float left;\n", encoding="utf-8")
        right.write_text("float right;\n", encoding="utf-8")
        self.include.write_text('#if CHOICE\n#include "left.sh"\n#else\n#include "right.sh"\n#endif\n')
        self.varying.write_text('#include "left.sh"\n')
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
            right.write_text("float right_changed;\n")
            self.assertEqual(self.invoke(), "miss")
            left.write_text("float left_changed;\n")
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.calls, 3)

    def test_new_transitive_include_changes_key(self):
        child = self.root / "new.sh"
        child.write_text("float new_value;\n")
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.invoke()
            self.include.write_text('#include "new.sh"\n')
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.calls, 2)

    def test_higher_priority_header_creation_removal_and_search_reorder_miss(self):
        first, second = self.root / "first", self.root / "second"
        first.mkdir(); second.mkdir()
        (second / "shared.sh").write_text("float shared;\n")
        self.source.write_text('#include <shared.sh>\n')
        args = self.args + ["-i", str(first), "-i", str(second)]
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(args), "miss")
            # Same bytes, different selected path: bytes alone are insufficient.
            (first / "shared.sh").write_text("float shared;\n")
            self.assertEqual(self.invoke(args), "miss")
            reversed_args = self.args + ["-i", str(second), "-i", str(first)]
            self.assertEqual(self.invoke(reversed_args), "miss")
            (first / "shared.sh").unlink()
            self.assertEqual(self.invoke(args), "hit")  # Exact original namespace/key.
        self.assertEqual(self.calls, 3)

    def test_all_existing_candidates_are_hashed_not_just_assumed_first_match(self):
        root = self.root / "headers"; root.mkdir()
        (root / "include.sh").write_text("float root_only;\n")
        args = self.args + ["-i", str(root)]
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.invoke(args)
            (root / "include.sh").write_text("float conservative_candidate_changed;\n")
            self.assertEqual(self.invoke(args), "miss")
            self.include.write_text("float chosen_changed;\n")
            self.assertEqual(self.invoke(args), "miss")
        self.assertEqual(self.calls, 3)

    def test_union_recurses_lower_candidate_and_top_source_implicit_root(self):
        headers, nested = self.root / "headers", self.root / "nested"
        headers.mkdir(); nested.mkdir()
        (headers / "include.sh").write_text('#include <top-only.sh>\n')
        child = self.root / "top-only.sh"
        child.write_text("float implicit_source_directory;\n")
        self.include.write_text('#include "nested/child.sh"\n')
        (nested / "child.sh").write_text('#include <top-only.sh>\n')
        args = self.args + ["-i", str(headers)]
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(args), "miss")
            child.write_text("float changed_implicit_dependency;\n")
            self.assertEqual(self.invoke(args), "miss")
            (headers / "include.sh").write_text("float changed_union_candidate;\n")
            self.assertEqual(self.invoke(args), "miss")
        self.assertEqual(self.calls, 3)

    def test_dot_segment_cli_paths_bypass_instead_of_normalizing_before_symlinks(self):
        for option in ("-f", "--varyingdef", "-i"):
            args = list(self.args)
            if option == "-i":
                args += ["-i", str(self.root) + "/./"]
            else:
                index = args.index(option) + 1
                args[index] = str(self.root) + "/./" + Path(args[index]).name
            with self.subTest(option=option), patch.object(cache.subprocess, "run", self.fake_compile):
                self.assertEqual(self.invoke(args), "bypass")
                self.assertEqual(self.invoke(args), "bypass")
        self.assertEqual(self.calls, 6)
        self.assertFalse(list((self.root / "cache").glob("*.bin")))

    def test_real_symlink_parent_include_tracks_actual_os_file_without_abspath(self):
        local, remote = self.root / "local", self.root / "remote"
        local.mkdir(); remote.mkdir()
        (remote / "deep").mkdir()
        (local / "x.sh").write_text("float local_value;\n")
        (remote / "x.sh").write_text("float remote_value;\n")
        try:
            (local / "link").symlink_to(remote / "deep", target_is_directory=True)
        except OSError as error:
            self.skipTest("local symlink creation unavailable: " + str(error))
        raw = str(local) + "/link/../x.sh"
        actual_bytes = Path(raw).read_bytes()
        actual = next(p for p in (local / "x.sh", remote / "x.sh") if p.read_bytes() == actual_bytes)
        self.source.write_text('#include "local/link/../x.sh"\n')
        record, _ = cache._dependencies.discover(self.args)
        self.assertTrue(any("/../" in p.replace("\\", "/") for p, _ in record["files"]))
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
            actual.write_text("float changed_actual_os_include;\n")
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.calls, 2)

    def test_cycle_is_bounded_and_tracks_each_file(self):
        other = self.root / "other.sh"
        other.write_text('#pragma once\n#include "include.sh"\n')
        self.include.write_text('#pragma once\n#include "other.sh"\n')
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
            self.assertEqual(self.invoke(), "hit")
            other.write_text(other.read_text() + "float changed;\n")
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.calls, 2)

    def test_string_comments_and_splices_do_not_hide_real_includes(self):
        self.source.write_text(
            'const char* url="http://example/*literal*/";\n'
            'const char quote=\'"\';\n'
            '// not an include \\\n#include "absent-ignored.sh"\n'
            '#inc\\\nlude /* comment */ "include.sh"\n')
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
            self.include.write_text("float consumed_changed;\n")
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.calls, 2)

    def test_dynamic_unresolved_volatile_unsupported_sources_never_admit_fine_hit(self):
        cases = ['#include HEADER\n', '#if 0\n#include "absent.sh"\n#endif\n',
                 '#include_next "include.sh"\n', '#pragma include_alias("a","b")\n',
                 '%:include "include.sh"\n', '??=include "include.sh"\n',
                 'const char* stamp=__TIME__;\n', '#if __has_include("x")\n#endif\n',
                 'const char* raw=R"(//)";\n', '#embed "include.sh"\n',
                 '/* unterminated\n']
        with patch.object(cache.subprocess, "run", self.fake_compile):
            for text in cases:
                with self.subTest(source=text):
                    self.source.write_text(text)
                    self.assertEqual(self.invoke(), "bypass")
                    self.assertEqual(self.invoke(), "bypass")
                    self.assertFalse(list((self.root / "cache").glob("*.bin")))
        self.assertEqual(self.calls, 2 * len(cases))

    def test_indirect_or_unknown_cli_refuses_without_compiler_or_output_change(self):
        self.output.write_bytes(b"previous")
        with patch.object(cache.subprocess, "run", self.fake_compile):
            for extra in (["@options.rsp"], ["--unknown-option", "file"], ["--preinclude", "file"]):
                with self.assertRaises(cache._dependencies.UnsafeArguments):
                    self.invoke(self.args + extra)
        self.assertEqual(self.calls, 0)
        self.assertEqual(self.output.read_bytes(), b"previous")

    def test_defines_platform_and_ordered_command_flags_miss(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            for args in (self.args + ["--define", "CHOICE=1"],
                         self.args + ["--define", "CHOICE=0"],
                         self.args + ["--platform", "windows"],
                         self.args + ["--platform", "linux"]):
                self.assertEqual(self.invoke(args), "miss")
        self.assertEqual(self.calls, 4)

    def test_corrupt_checksum_does_not_admit_hit(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.invoke()
            next((self.root / "cache").glob("*.sha256")).write_bytes(b"\xffbad")
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.calls, 2)

    def test_include_namespace_race_preserves_output_and_does_not_publish(self):
        first, second = self.root / "first", self.root / "second"
        first.mkdir(); second.mkdir()
        (second / "shared.sh").write_text("float shared;\n")
        self.source.write_text('#include "shared.sh"\n')
        args = self.args + ["-i", str(first), "-i", str(second)]
        self.output.write_bytes(b"previous")
        def mutate(command, check):
            self.fake_compile(command, check)
            (first / "shared.sh").write_text("float shared;\n")
        with patch.object(cache.subprocess, "run", mutate):
            with self.assertRaisesRegex(RuntimeError, "inputs changed"):
                self.invoke(args)
        self.assertEqual(self.output.read_bytes(), b"previous")
        self.assertFalse(list((self.root / "cache").glob("*.bin")))

    def test_hit_rechecks_inputs_after_blob_verification(self):
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.invoke()
        self.output.write_bytes(b"previous")
        original = cache.valid_blob
        def mutate(*args):
            value = original(*args)
            self.include.write_text("float raced;\n")
            return value
        with patch.object(cache, "valid_blob", mutate):
            with self.assertRaisesRegex(RuntimeError, "inputs changed"):
                self.invoke()
        self.assertEqual(self.output.read_bytes(), b"previous")

    def test_same_bytes_restored_during_compile_still_rejects_race(self):
        original = self.include.read_bytes()
        self.output.write_bytes(b"previous")
        def mutate(command, check):
            self.fake_compile(command, check)
            self.include.write_bytes(b"raced temporary bytes")
            self.include.write_bytes(original)
        with patch.object(cache.subprocess, "run", mutate):
            with self.assertRaisesRegex(RuntimeError, "inputs changed"):
                self.invoke()
        self.assertEqual(self.output.read_bytes(), b"previous")

    def test_parser_budget_never_turns_into_fine_hit(self):
        with patch.object(cache._dependencies, "MAX_SOURCE", 4), \
             patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "bypass")
            self.assertEqual(self.invoke(), "bypass")
        self.assertEqual(self.calls, 2)
        self.assertFalse(list((self.root / "cache").glob("*.bin")))

    def test_schema1_blob_is_not_blindly_seeded(self):
        normalized, _ = cache.output_arguments(self.args)
        files = sorted(str(p.resolve()) for p in [self.source, self.include, self.varying])
        record = {"schema": 1, "compiler": cache.digest(self.compiler), "arguments": normalized,
                  "inputs": [(p, cache.digest(p)) for p in files]}
        import hashlib
        import json
        key = hashlib.sha256(json.dumps(record, sort_keys=True).encode()).hexdigest()
        directory = self.root / "cache"; directory.mkdir()
        (directory / (key + ".bin")).write_bytes(b"old unproven namespace")
        (directory / (key + ".sha256")).write_text(cache.digest(directory / (key + ".bin")))
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.calls, 1)
        self.assertEqual(self.output.read_bytes(), b"compiled")

    def test_symlink_include_keeps_lexical_sibling_search_directory(self):
        target, alias = self.root / "target", self.root / "alias"
        target.mkdir(); alias.mkdir()
        (target / "header.sh").write_text('#include "sibling.sh"\n')
        (target / "sibling.sh").write_text("float wrong_canonical_sibling;\n")
        (alias / "sibling.sh").write_text("float lexical_sibling;\n")
        try:
            (alias / "header.sh").symlink_to(target / "header.sh")
        except OSError as error:
            self.skipTest("local symlink creation unavailable: " + str(error))
        self.source.write_text('#include "alias/header.sh"\n')
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(), "miss")
            (target / "sibling.sh").write_text("float unrelated_canonical_sibling;\n")
            self.assertEqual(self.invoke(), "hit")
            (alias / "sibling.sh").write_text("float changed_lexical_sibling;\n")
            self.assertEqual(self.invoke(), "miss")
        self.assertEqual(self.calls, 2)

    def test_candidate_existence_witness_is_keyed_even_when_chosen_file_is_same(self):
        root = self.root / "headers"; root.mkdir()
        args = self.args + ["-i", str(root)]
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(args), "miss")
            (root / "include.sh").write_bytes(self.include.read_bytes())
            self.assertEqual(self.invoke(args), "miss")
            self.assertEqual(self.invoke(args), "hit")
        self.assertEqual(self.calls, 2)

    def test_bypass_failure_preserves_output_and_never_publishes_blob(self):
        self.source.write_text("float stamp=__TIME__;\n")
        self.output.write_bytes(b"previous")
        with patch.object(cache.subprocess, "run", side_effect=subprocess.CalledProcessError(1, "compiler")):
            with self.assertRaises(subprocess.CalledProcessError):
                self.invoke()
        self.assertEqual(self.output.read_bytes(), b"previous")
        self.assertFalse(list((self.root / "cache").glob("*.bin")))

    def test_implicit_varying_is_explicitly_uncached(self):
        args = self.args[:4] + self.args[6:]
        with patch.object(cache.subprocess, "run", self.fake_compile):
            self.assertEqual(self.invoke(args), "bypass")
            self.assertEqual(self.invoke(args), "bypass")
        self.assertEqual(self.calls, 2)

    def test_fine_source_becoming_dynamic_during_compile_is_a_race_not_bypass(self):
        self.output.write_bytes(b"previous")
        def mutate(command, check):
            self.fake_compile(command, check)
            self.include.write_text("#include DYNAMIC_HEADER\n")
        with patch.object(cache.subprocess, "run", mutate):
            with self.assertRaisesRegex(RuntimeError, "inputs changed"):
                self.invoke()
        self.assertEqual(self.calls, 1)
        self.assertEqual(self.output.read_bytes(), b"previous")
        self.assertFalse(list((self.root / "cache").glob("*.bin")))


class ShaderIncrementalBuildTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("JCE_SHADERC_EXECUTABLE") and
                         os.environ.get("BGFX_SHADER_INCLUDE_PATH") and
                         shutil.which("cmake") and shutil.which("ninja"),
                         "set host shaderc and bgfx include path for the real CMake build")
    def test_build_tracks_only_shader_and_transitive_consumers(self):
        with tempfile.TemporaryDirectory(prefix="jce shader ") as directory:
            project = Path(directory)
            src = project / "shaders"
            shutil.copytree(TOOLS.parent / "tests/cmake/project_shaders/shaders", src)
            vertex, fragment = src / "vs_fixture.sc", src / "fs_fixture.sc"
            header = src / "include/fixture_math.sh"
            leaf = header.with_name("leaf.sh")
            leaf.write_text("#define FIXTURE_Z 0.25\n")
            header.write_text('#include "leaf.sh"\n'
                              'vec3 fixture_colour(vec2 uv) { return vec3(uv, FIXTURE_Z); }\n')
            (project / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.20)\nproject(probe LANGUAGES NONE)\n"
                'set(JCE_SHADER_PROFILES "glsl;essl;spv")\n'
                'set(JCE_SHADER_CACHE_DIR "${CMAKE_BINARY_DIR}/cache")\n'
                f'include("{TOOLS.as_posix()}/compile_shaders.cmake")\n'
                'jce_compile_shaders(REQUIRED TARGET shaders SHADER_DIR "${CMAKE_SOURCE_DIR}/shaders" '
                'OUTPUT_DIR "${CMAKE_BINARY_DIR}/out" INCLUDE_DIRS "${CMAKE_SOURCE_DIR}/shaders/include")\n')
            build_dir = project / "build"
            subprocess.run(["cmake", "-S", str(project), "-B", str(build_dir), "-G", "Ninja",
                            "-DBGFX_SHADER_INCLUDE_PATH=" + os.environ["BGFX_SHADER_INCLUDE_PATH"]],
                           check=True, capture_output=True)

            def build(expected=None, succeeds=True):
                result = subprocess.run(["cmake", "--build", str(build_dir), "--target", "shaders"],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                self.assertEqual(result.returncode == 0, succeeds, result.stdout)
                if expected is not None:
                    self.assertEqual(result.stdout.count("ShaderCache: miss"), expected, result.stdout)
                return result.stdout

            build(6)
            self.assertEqual({p.suffix for p in (build_dir / "out").iterdir()}, {".bin"})
            self.assertNotIn("Shader:", build(0))
            vertex.write_text(vertex.read_text().replace("v_texcoord0 = a_texcoord0;",
                                                          "v_texcoord0 = a_texcoord0 * 0.5;"))
            self.assertNotIn("Shader: fs_fixture", build(3))
            leaf.write_text("#define FIXTURE_Z 0.75\n")
            self.assertNotIn("Shader: vs_fixture", build(3))
            bins = sorted((build_dir / "out").glob("*.bin"))
            before = {path: (path.read_bytes(), path.stat().st_mtime_ns) for path in bins}
            clean = fragment.read_text()
            fragment.write_text(clean.replace("gl_FragColor =", "gl_FragColor INVALID ="))
            build(succeeds=False)
            self.assertEqual(before, {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in bins})
            fragment.write_text(clean)
            build(0)
            (src / "include/unused.sh").write_text("// unused\n")
            build(0)
            (src / "include/unused.sh").write_text("// still unused\n")
            build(0)


if __name__ == "__main__":
    unittest.main()
