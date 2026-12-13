"""Exercise the opt-in configure receipt with an actual CMake/Ninja graph."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.build.editor_iteration import Iteration


@unittest.skipUnless(all(shutil.which(tool) for tool in ("git", "ninja", "cmake")),
                     "requires CMake, Ninja and Git")
class EditorIterationTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        temp = Path(work.name).resolve()
        self.root = temp / "source"
        self.build = temp / "out"
        self.toolchain = temp / "generators/conan_toolchain.cmake"
        self.toolchain.parent.mkdir()
        self.toolchain.write_text("# fixture\n")
        (self.toolchain.parent / ".jce-embedded-conan.json").write_text("{}")
        self.source("contracts/vendor-sources.json", "{}")
        self.source("tools/build/fetch_vendor_sources.py", "# fixture\n")
        self.source("editor/asset.txt", "one")
        self.source("version.txt", "v1")
        self.script = self.source("CMakeLists.txt", """cmake_minimum_required(VERSION 3.20)
project(iteration NONE)
file(REAL_PATH "${CMAKE_CURRENT_BINARY_DIR}" resolved_build)
file(READ "${CMAKE_SOURCE_DIR}/version.txt" version)
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/version" CONTENT "@version@")
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/payload"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_SOURCE_DIR}/editor/asset.txt" "${CMAKE_BINARY_DIR}/payload"
    DEPENDS "${CMAKE_SOURCE_DIR}/editor/asset.txt" VERBATIM)
add_custom_target(editor ALL DEPENDS "${CMAKE_BINARY_DIR}/payload")
""")
        self.run_command(["git", "init", "-q"], cwd=self.root)
        self.run_command(["git", "add", "."], cwd=self.root)
        self.run_command(["git", "-c", "user.name=Fixture", "-c", "user.email=test@jce.invalid",
                          "commit", "-qm", "fixture"], cwd=self.root)
        self.command = [shutil.which("cmake"), "-S", str(self.root), "-B", str(self.build),
                        "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                        "-DCMAKE_MAKE_PROGRAM=" + shutil.which("ninja"),
                        "-DCMAKE_TOOLCHAIN_FILE=" + str(self.toolchain)]
        self.logs = []
        self.driver = SimpleNamespace(ROOT=self.root, log=self.logs.append, run=self.run_command)

    @staticmethod
    def run_command(argv, **kwargs):
        result = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, errors="replace", **kwargs)
        if result.returncode:
            raise AssertionError(result.stdout)

    def source(self, relative, content):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
        return path

    def build_once(self, *, reuse, conan_reused=True, complete=True):
        self.logs.clear()
        iteration = Iteration()
        iteration.configure(self.driver, self.command, self.build, dict(os.environ),
                            self.toolchain, conan_reused)
        self.assertEqual(any("graph (reuse)" in line for line in self.logs), reuse, self.logs)
        if complete:
            self.run_command([self.command[0], "--build", str(self.build)])
            iteration.commit(self.driver.log)

    def test_native_build_and_configure_invalidation(self):
        self.build_once(reuse=False)
        self.build_once(reuse=True)
        self.source("editor/asset.txt", "two")
        self.build_once(reuse=True)
        self.assertEqual((self.build / "payload").read_text(), "two")
        self.source("version.txt", "v2")
        self.build_once(reuse=False)
        self.assertEqual((self.build / "version").read_text(), "v2")
        (self.build / "version").unlink()
        self.build_once(reuse=False)
        self.build_once(reuse=True, complete=False)
        self.build_once(reuse=False)
        self.build_once(reuse=False, conan_reused=False)
        self.build_once(reuse=True)

    def test_build_directory_churn_and_explicit_timestamp(self):
        # Real JCE resolves the object directory when recording stock shaders.
        # Receipt creation and Ninja logs mutate children of that directory.
        self.build = self.root / "build/objects"
        self.command[self.command.index("-B") + 1] = str(self.build)
        with self.script.open("a", encoding="utf-8") as script:
            script.write('file(TIMESTAMP "${CMAKE_SOURCE_DIR}/version.txt" clock "%s" UTC)\n')
        self.build_once(reuse=False)
        self.build_once(reuse=True)
        scratch = self.build / "temporary-build-output"
        scratch.write_text("scratch", encoding="utf-8")
        self.build_once(reuse=True)
        scratch.unlink()
        self.build_once(reuse=True)
        stamp = self.root / "version.txt"
        old = stamp.stat()
        os.utime(stamp, ns=(old.st_atime_ns, old.st_mtime_ns - 10000000000))
        self.build_once(reuse=False)
        self.build_once(reuse=True)

    def test_unknown_configure_program_defers_to_full_configuration(self):
        with self.script.open("a", encoding="utf-8") as script:
            script.write('execute_process(COMMAND "${CMAKE_COMMAND}" -E echo fixture)\n')
        self.build_once(reuse=False)
        self.build_once(reuse=False)
        self.assertTrue(any("untracked configure-time program" in line for line in self.logs))


if __name__ == "__main__":
    unittest.main()
