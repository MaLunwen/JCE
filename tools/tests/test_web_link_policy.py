"""Verify JCE's Web link policy with an activated emsdk, Ninja, and real wasm-ld.

The scripting declarations only exercise CMake target options. The two-file
sample really links, reuses its object cache, then changes a translation unit.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
PROJECT = r"""
cmake_minimum_required(VERSION 3.20)
project(ThinCache C)
include("${ROOT}/cmake/JCESDKHelpers.cmake")
include("${ROOT}/scripting/cmake/JCEScriptEnable.cmake")
message(STATUS "IPO flags = ${CMAKE_C_COMPILE_OPTIONS_IPO}")
add_library(jce_script_vm_js INTERFACE)
set(JCE_SDK_WEBGPU_BROWSER ON)
foreach(_app IN ITEMS general sync gl plain)
    add_executable(${_app} EXCLUDE_FROM_ALL main.c)
    if(NOT _app STREQUAL "general")
        set_property(TARGET ${_app} PROPERTY JCE_WEB_SYNCHRONOUS_SCRIPT_HOST ON)
    endif()
    if(_app STREQUAL "gl")
        set(JCE_SDK_WEBGPU_BROWSER OFF)
    elseif(_app STREQUAL "plain")
        set(JCE_SDK_WEBGPU_BROWSER ON)
        set(EMSCRIPTEN OFF)
    endif()
    jce_script_enable(${_app} LANGUAGES js REQUIRED NO_STAGE)
    get_target_property(_opts ${_app} LINK_OPTIONS)
    if(_app STREQUAL "sync")
        if(NOT _opts MATCHES "CONFIG:Release,MinSizeRel")
            message(FATAL_ERROR "Unexpected sync host configuration: ${_opts}")
        endif()
        # The list is a single linker argument. Never exclude indirect calls
        # globally. Browser queue and renderer callbacks can still suspend.
        set(_expected "JS_CallInternal,js_call_c_function,JS_GetPropertyInternal,JS_SetPropertyInternal2")
        string(APPEND _expected ",js_write_float32,js_compose_affine_xyz,js_affine_view")
        string(APPEND _expected ",js_query_intervals_1d,js_separate_circles")
        string(FIND "${_opts}" "-sASYNCIFY_REMOVE=[${_expected}]" _sync)
        if(_sync LESS 0 OR _opts MATCHES "ASYNCIFY_IGNORE_INDIRECT")
            message(FATAL_ERROR "Invalid sync host exclusions: ${_opts}")
        endif()
    elseif(_opts MATCHES "ASYNCIFY_REMOVE")
        message(FATAL_ERROR "Unexpected entry exclusion on ${_app}")
    endif()
endforeach()
set(EMSCRIPTEN ON)
add_executable(sample main.c calc.c)
set_target_properties(sample PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/link.stamp")
_jce_web_thinlto_cache(sample)
add_executable(no_cache EXCLUDE_FROM_ALL main.c calc.c)
set(JCE_WEB_THINLTO_CACHE OFF)
_jce_web_thinlto_cache(no_cache)
get_target_property(_opts no_cache LINK_OPTIONS)
if(_opts MATCHES "thinlto-cache")
    message(FATAL_ERROR "Cache opt-out ignored")
endif()
"""


@unittest.skipUnless(os.environ.get("EMSDK") and shutil.which("cmake") and shutil.which("ninja"),
                     "Activate emsdk and install CMake/Ninja for Web linker checks")
class WebLinkPolicyTests(unittest.TestCase):
    def test_cold_warm_and_changed_link(self):
        toolchain = Path(os.environ["EMSDK"]) / "upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake"
        self.assertTrue(toolchain.is_file(), toolchain)
        output = ROOT / "build/tests/web-link"
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=output) as name:
            src = Path(name)
            obj = src / "build with spaces"
            stamp = src / "link.stamp"
            stamp.touch()
            (src / "CMakeLists.txt").write_text(PROJECT, encoding="utf8")
            (src / "main.c").write_text(
                "extern int calc(int); int main(int argc, char** argv) { return calc(argc); }\n",
                encoding="utf8")
            unit = src / "calc.c"
            unit.write_text("int calc(int x) { return x*x; }\n", encoding="utf8")

            def invoke(*args):
                process = subprocess.run(["cmake", *args], stdout=subprocess.PIPE,
                                         stderr=subprocess.STDOUT, text=True, errors="replace", timeout=180)
                self.assertEqual(process.returncode, 0, process.stdout)
                return process.stdout

            def link():
                log = invoke("--build", str(obj), "--target", "sample", "--verbose")
                self.assertIn("thinlto-cache-dir=", log)
                files = (obj / "CMakeFiles/jce-thinlto").glob("llvmcache-*")
                cache = {f.name: (f.stat().st_size, f.stat().st_mtime_ns) for f in files if f.is_file()}
                self.assertTrue(cache, "Expected real LLD cache entries")
                return (obj / "sample.wasm").read_bytes(), cache

            invoke("-S", str(src), "-B", str(obj), "-G", "Ninja", "-DROOT=" + ROOT.as_posix(),
                   "-DCMAKE_TOOLCHAIN_FILE=" + toolchain.as_posix(), "-DCMAKE_BUILD_TYPE=Release")
            cold, initial = link()
            stamp.touch()
            warm, reused = link()
            self.assertEqual(cold, warm)
            self.assertEqual(initial, reused)
            unit.write_text("int calc(int x) { return x*x+1; }\n", encoding="utf8")
            changed, updated = link()
            self.assertNotEqual(warm, changed)
            self.assertTrue(updated.keys() - reused.keys())


if __name__ == "__main__":
    unittest.main()
