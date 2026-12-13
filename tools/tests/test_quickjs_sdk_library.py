"""Reconfigure the actual JS backend against a second static QuickJS package."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "requires CMake and Ninja")
class QuickJsArchive(unittest.TestCase):
    def test_cached_sdk_follows_current_package(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            (root / "CMakeLists.txt").write_text(
                """cmake_minimum_required(VERSION 3.20)
project(ArchiveProbe NONE)
# Configure only. No C compiler, archiver or toolchain should be required.
set(CMAKE_C_ARCHIVE_CREATE "<CMAKE_COMMAND> -E true")
set(CMAKE_C_ARCHIVE_FINISH "<CMAKE_COMMAND> -E true")
function(jce_target_warnings)
endfunction()
set(CMAKE_FIND_LIBRARY_PREFIXES "lib")
set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")
add_subdirectory("${BACKEND}" js)
set_property(TARGET jce_script_vm_js PROPERTY LINKER_LANGUAGE C)
file(WRITE "${CMAKE_BINARY_DIR}/chosen" "${JCE_QUICKJS_LIBRARY}")
""", encoding="utf-8")
            build = root / "obj"
            for package in ("first", "second", "missing"):
                folder = root / package
                folder.mkdir()
                (folder / "quickjs-ng-config.cmake").write_text(
                    "add_library(quickjs-ng::quickjs-ng INTERFACE IMPORTED)\n"
                    'set(quickjs-ng_LIB_DIRS_RELEASE "${CMAKE_CURRENT_LIST_DIR}")\n',
                    encoding="utf-8")
                archive = folder / "libqjs.a"
                if package != "missing":
                    archive.touch()
                result = subprocess.run([
                    "cmake", "-G", "Ninja", "-S", str(root), "-B", str(build),
                    f"-DBACKEND={(ROOT / 'scripting/js').as_posix()}",
                    f"-Dquickjs-ng_DIR={folder.as_posix()}",
                ], capture_output=True, text=True, timeout=40)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                selected = (build / "chosen").read_text(encoding="utf-8")
                if package == "missing":
                    self.assertTrue(selected.endswith("-NOTFOUND"), selected)
                else:
                    self.assertEqual(Path(selected), archive)


if __name__ == "__main__":
    unittest.main()
