"""Exercise the project include after project() has set its version."""
from pathlib import Path
import importlib.util
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which("cmake"), "CMake unavailable")
class AvifCodecTests(unittest.TestCase):
    def configure(self, version, aom, dav1d, expected):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)
            (src / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.18)\n"
                f"project(libavif VERSION {version} LANGUAGES NONE)\n"
                'file(WRITE "${CMAKE_BINARY_DIR}/actual" '
                '"${AVIF_CODEC_AOM},${AVIF_CODEC_DAV1D},${AVIF_CODEC_AOM_DECODE}")\n',
                encoding="utf-8")
            args = ["cmake", "-S", tmp, "-B", str(src / "out"),
                    "-DCMAKE_PROJECT_libavif_INCLUDE=" + (ROOT / "cmake/JCEAvifCodec.cmake").as_posix(),
                    "-DAVIF_CODEC_AOM=" + aom, "-DAVIF_CODEC_DAV1D=" + dav1d,
                    "-DAVIF_CODEC_AOM_DECODE=OFF"]
            if shutil.which("ninja"):
                args += ["-G", "Ninja"]
            result = subprocess.run(args, capture_output=True, text=True, timeout=45)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((src / "out/actual").read_text(), expected + ",OFF")

    def test_recipe_booleans(self):
        self.configure("1.3.0", "ON", "ON", "SYSTEM,SYSTEM")
        self.configure("1.3.0", "ON", "OFF", "SYSTEM,OFF")

    def test_explicit_values_and_other_versions(self):
        self.configure("1.3.0", "LOCAL", "SYSTEM", "LOCAL,SYSTEM")
        self.configure("1.3.1", "ON", "ON", "ON,ON")


@unittest.skipUnless(importlib.util.find_spec("conan"), "Conan Python package unavailable")
class CodecProfileTests(unittest.TestCase):
    def test_target_configuration_preserves_package_overrides(self):
        # Parse the profile without touching the user cache or requiring the cross SDK.
        from conan.api.model import RecipeReference
        from conan.api.subapi.profiles import ProfileLoader
        with tempfile.TemporaryDirectory() as tmp:
            for name in ("windows-x64", "windows-x64-xp-llvm", "macos-arm64", "ios-arm64",
                         "linux-arm64", "android-arm64", "wasm"):
                with self.subTest(profile=name):
                    profile = ROOT / "conan/profiles" / name
                    args = ['tools.info.package_id:confs+=["user.jce:windows_xp"]'] if "xp-" in name else []
                    host = ProfileLoader(tmp).from_cli_args([str(profile)], [], [], args, tmp, "host")

                    def settings(ref):
                        conf = host.conf.get_conanfile_conf(RecipeReference.loads(ref))
                        return (conf.get("tools.cmake.cmaketoolchain:extra_variables", default={}),
                                conf.get("tools.info.package_id:confs", default=[]))

                    flags, keys = settings("libavif/1.3.0")
                    hook = "CMAKE_PROJECT_libavif_INCLUDE"
                    self.assertNotIn(hook, settings("libavif/1.3.1")[0])
                    self.assertEqual("user.jce:avif_codec" in keys, name != "wasm")
                    if name == "wasm":
                        self.assertNotIn(hook, flags)
                        continue
                    self.assertEqual(Path(flags[hook]).resolve(), ROOT / "cmake/JCEAvifCodec.cmake")
                    if "xp-" in name:
                        self.assertIn("user.jce:windows_xp_abi", keys)
                        self.assertIn("user.jce:windows_xp", keys)
                    if name == "linux-arm64":
                        self.assertIn("CMAKE_C_COMPILER", flags)
                    if name.startswith(("macos", "ios")):
                        self.assertIn("CMAKE_POLICY_VERSION_MINIMUM", flags)
                        bgfx, identities = settings("bgfx/1.146.9306-550")
                        self.assertIn("user.jce:apple_renderers", identities)
                        self.assertTrue(bgfx["CMAKE_PROJECT_INCLUDE"].endswith("/JCEBgfxApple.cmake"))


if __name__ == "__main__":
    unittest.main()
