"""Exercise the real JCE SDK install rules with an isolated, compiler-free prefix."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = ROOT / "engine/cmake/JCESDKInstall.cmake"
FDK_PATHS = ("lib/fdk-aac.lib", "lib/libfdk-aac.a", "include/fdk-aac/user.h",
             "lib/cmake/fdk-aac/config.cmake", "lib/pkgconfig/fdk-aac.pc")


@unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "CMake and Ninja required")
class SdkCodecInstallTests(unittest.TestCase):
    def setUp(self):
        scratch = ROOT / "build/tests"
        scratch.mkdir(parents=True, exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=scratch)
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.build = self.root / "build"
        self.prefix = self.root / "shared prefix"
        self.env = os.environ.copy()
        self.env.pop("DESTDIR", None)

        # Only the toolchain, metadata, archives and upstream install payload
        # are fixtures. Run the producer's actual subdirectory and SDK rules.
        source = (ROOT / "engine/CMakeLists.txt").read_text(encoding="utf-8")
        self.add_fdk = re.search(r'add_subdirectory\(\s*"\$\{_JCE_FDKAAC_DIR\}"[^)]*\)', source)[0]
        for name in ("include/jce/fixture.h", "cmake/JCEVerifyCodecLink.cmake",
                     "engine/shaders/include/fixture.sh", "engine/shaders/pbr/fixture.sh",
                     "engine/shaders/ssr/screen_reconstruct.sh", "engine/shaders/stock_profiles.json",
                     "build/include/jce/jce_version.h", "build/sdk_merge/Release/jce_engine_core.a",
                     "build/sdk_merge/Release/jce_engine_deps.a", "check.cmake", "metadata.json",
                     "engine/shaders/standard/sky_cloud_geometry.sh", "engine/shaders/standard/sky_preetham_math.sh",
                     "engine/shaders/standard/sky_stylise.sh", "fixture.a", "codec/NOTICE"):
            path = self.root / name
            path.parent.mkdir(exist_ok=True, parents=True)
            path.touch()
        (self.root / "cmake/JCESDKTarget.cmake").write_text("""
function(jce_sdk_generate_target_metadata dir owners metadata check)
    set(${metadata} "${CMAKE_SOURCE_DIR}/metadata.json" PARENT_SCOPE)
    set(${check} "${CMAKE_SOURCE_DIR}/check.cmake" PARENT_SCOPE)
endfunction()
""", encoding="utf-8")
        (self.root / "codec/CMakeLists.txt").write_text("""
add_library(fdk-aac INTERFACE)
install(FILES NOTICE DESTINATION include/fdk-aac)
install(FILES NOTICE DESTINATION lib RENAME libfdk-aac.a)
""", encoding="utf-8")

    def cmake(self, *args):
        return subprocess.run(["cmake", *args], cwd=self.root, env=self.env,
                              capture_output=True, text=True, timeout=30)

    def configure(self, subdirectory):
        script = """cmake_minimum_required(VERSION 3.20)
project(SdkInstall NONE)
set(MSVC TRUE)
set(CMAKE_STATIC_LIBRARY_SUFFIX .a)
set(CMAKE_INSTALL_LIBDIR lib)
set(JCE_ENABLE_SDK_INSTALL ON)
set(JCE_PATENTED_CODECS_ENABLED ON)
set(_JCE_FDKAAC_DIR "${CMAKE_SOURCE_DIR}/codec")
""" + subdirectory + """
add_library(JCE INTERFACE)
target_link_libraries(JCE INTERFACE fdk-aac)
foreach(name dav1d::dav1d jce_pak_key_defaults)
    add_library(${name} STATIC IMPORTED)
    set_target_properties(${name} PROPERTIES IMPORTED_LOCATION "${CMAKE_SOURCE_DIR}/fixture.a")
endforeach()
include("${SDK_MODULE}")
jce_register_sdk_install()
"""
        (self.root / "CMakeLists.txt").write_text(script, encoding="utf-8")
        return self.cmake("-G", "Ninja", "-S", self.root, "-B", self.build, "-DCMAKE_BUILD_TYPE=Release",
                          f"-DSDK_MODULE={SDK.as_posix()}", f"-DCMAKE_INSTALL_PREFIX={self.prefix.as_posix()}")

    def test_additive_install_preserves_unowned_codec_files(self):
        result = self.configure(self.add_fdk)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for name in FDK_PATHS:
            path = self.prefix / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"independent codec")
        for prefix in (self.prefix, self.root / "fresh"):
            result = self.cmake("--install", self.build, "--prefix", prefix)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue((prefix / "lib/Release/jce_engine_core.a").is_file())
            self.assertFalse((prefix / "include/fdk-aac/NOTICE").exists())
            self.assertNotIn("fdk-aac", (self.build / "install_manifest.txt").read_text(encoding="utf-8"))
            for name in FDK_PATHS:
                if prefix == self.prefix:
                    self.assertEqual((prefix / name).read_bytes(), b"independent codec")
                else:
                    self.assertFalse((prefix / name).exists())

    def test_public_codec_install_is_rejected_before_writing(self):
        result = self.configure(self.add_fdk.replace("EXCLUDE_FROM_ALL", ""))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("fdk-aac must be EXCLUDE_FROM_ALL", result.stderr)
        self.assertFalse(self.prefix.exists())


if __name__ == "__main__":
    unittest.main()
