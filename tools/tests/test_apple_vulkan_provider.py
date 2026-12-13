"""Host controls for the private Apple Vulkan provider.

Uses tiny inputs by default. Set JCE_TEST_BGFX_SRC to a pristine pinned
bgfx/src directory to exercise the same controls on the actual staged files.
These tests never load a graphics library or create a native surface.
"""
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "cmake/JCEBgfxAppleVulkan.cmake"
LIBRARIES = ROOT / "engine/src/os/platform/jce_apple_vulkan_libraries.h"
PINNED = os.environ.get("JCE_TEST_BGFX_SRC")

# Minimal transformation boundaries. Only the hashes of the local fixture
# change, and the real module must still refuse drift in either input.
HEADER = """#elif BX_PLATFORM_OSX
VK_USE_PLATFORM_MACOS_MVK
VK_IMPORT_INSTANCE_MACOS
vkCreateMacOSSurfaceMVK
"""
BODY = """#if BX_PLATFORM_OSX
#endif
namespace bgfx { namespace vk
#\telif BX_PLATFORM_OSX
MVK_macos_surface,
{ VK_MVK_MACOS_SURFACE_EXTENSION_NAME, 1, false, false, true, Layer::Count },
m_vulkan1Dll = bx::dlopen("libMoltenVK.dylib");
s_layer[Layer::VK_LAYER_LUNARG_standard_validation].m_device.m_initialize = false;
dumpExtensions(VK_NULL_HANDLE, s_extension);
ici.flags = 0 | (BX_ENABLED(BX_PLATFORM_OSX) ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0);
if (BX_ENABLED(BX_PLATFORM_OSX) )
    enabledExtension[numEnabledExtensions++] = VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME;
for (uint32_t ii = 0; ii < Extension::Count; ++ii)
g_internalData.context = m_device;
#elif BX_PLATFORM_OSX
\t\t{
vkCreateMacOSSurfaceMVK
#elif BX_PLATFORM_NX
"""

# Compile the generated loader loop and surface call against counted ports.
# A missing required export must retire its library before the next attempt.
PROBE = r'''
#include <cassert>
#include <cstring>
#include "jce_apple_vulkan_libraries.h"

static const char *expected[] = {
    "@rpath/MoltenVK.framework/MoltenVK", "@executable_path/Frameworks/MoltenVK.framework/MoltenVK",
    "@rpath/libMoltenVK.dylib", "libMoltenVK.dylib", "@rpath/libvulkan.1.dylib", "libvulkan.1.dylib"
};
static int calls, closes, valid, candidates[6];
namespace bx {
void *dlopen(const char *name) {
    assert(calls < 6 && !std::strcmp(name, expected[calls]));
    return &candidates[calls++];
}
void *dlsym(void *handle, const char *name) {
    return calls == valid && !std::strcmp(name,"required") ? handle : nullptr;
}
void dlclose(void *handle) {
    assert(handle == &candidates[closes++]);
}
}
#define BX_TRACE(...) ((void)0)
#define VK_IMPORT VK_IMPORT_FUNC(false, required); VK_IMPORT_FUNC(true, optional);
using PFN_required = void *;
using PFN_optional = void *;
static void *load() {
    void *m_vulkan1Dll = nullptr, *required = nullptr, *optional = nullptr;
    bool imported = true;
    {
    @LOADER@
    assert(required == m_vulkan1Dll && optional == nullptr);
    return m_vulkan1Dll;
error:
    return nullptr;
}
using CAMetalLayer = void;
struct VkMetalSurfaceCreateInfoEXT { int sType; void *pNext; int flags; const void *pLayer; };
enum { VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT = 42 };
static int layer;
static int create(int instance, const VkMetalSurfaceCreateInfoEXT *s, int allocator, int *out) {
    assert(s->pLayer == &layer && s->sType == 42 && !s->flags && !s->pNext);
    assert(instance == 3 && allocator == 4); *out = 5; return 0;
}
static int surface(void *m_nwh, bool available) {
    int instance = 3, allocatorCb = 4, m_surface = 0, result = -1;
    auto vkCreateMetalSurfaceEXT = available ? create : nullptr;
    @SURFACE@
    assert(m_surface == (result ? 0 : 5));
    return result;
}
int main() {
    const int count = BX_PLATFORM_IOS ? 2 : 6;
    for (valid = 0; valid <= count; ++valid) {
        calls = closes = 0;
        assert(load() == (valid ? &candidates[valid-1] : nullptr));
        assert(calls == (valid ? valid : count));
        assert(closes == (valid ? valid-1 : count));
    }
    assert(surface(&layer, true) == 0);
    assert(surface(nullptr, true) == -1);
    assert(surface(&layer, false) == -1);
}
'''


@unittest.skipUnless(shutil.which("cmake"), "CMake required for provider staging")
class AppleVulkanProvider(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="jce Apple Vulkan ")
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.source = self.work / "src"
        self.source.mkdir()
        self.out = self.work / "staged"
        self.out.mkdir()
        module = MODULE.read_text(encoding="utf-8")
        for ext, body in (("cpp", BODY), ("h", HEADER)):
            file = self.source / f"renderer_vk.{ext}"
            file.write_bytes(body.encode())
            digest = hashlib.sha256(file.read_bytes()).hexdigest()
            module, count = re.subn(rf"set\(sha_{ext} [0-9a-f]{{64}}\)", f"set(sha_{ext} {digest})", module)
            self.assertEqual(count, 1)
        (self.work / "fixture.cmake").write_text(module, encoding="utf-8")
        (self.work / "stage.cmake").write_text(
            'cmake_minimum_required(VERSION 3.20)\ninclude("${MODULE}")\n'
            'jce_bgfx_apple_vulkan("${SOURCE}" "${OUT}")\n', encoding="utf-8")

    def stage(self, source, module, output, expected_error=None):
        run = subprocess.run(["cmake", f"-DMODULE={module}", f"-DSOURCE={source}",
                              f"-DOUT={output}", "-P", "stage.cmake"],
                             cwd=self.work, capture_output=True, text=True, timeout=15)
        if expected_error:
            self.assertNotEqual(run.returncode, 0)
            self.assertIn(expected_error, run.stderr)
        else:
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_refuses_input_drift_and_in_place_staging(self):
        module = self.work / "fixture.cmake"
        self.stage(self.source, module, self.source, "separate build directory")
        for file in self.source.iterdir():
            original = file.read_bytes()
            file.write_bytes(original + b"\n")
            self.stage(self.source, module, self.out, "Requalify")
            self.assertFalse(list(self.out.iterdir()))
            file.write_bytes(original)

    def test_staged_provider(self):
        source = Path(PINNED).resolve() if PINNED else self.source
        module = MODULE if PINNED else self.work / "fixture.cmake"
        files = [source / f"renderer_vk.{ext}" for ext in ("h", "cpp")]
        before = [file.read_bytes() for file in files]
        self.stage(source, module, self.out)
        timestamps = [(self.out / f.name).stat().st_mtime_ns for f in files]
        self.stage(source, module, self.out)
        self.assertEqual(timestamps, [(self.out / f.name).stat().st_mtime_ns for f in files])
        self.assertEqual(before, [file.read_bytes() for file in files])
        header, cpp = [(self.out / f.name).read_text(encoding="utf-8") for f in files]
        self.assertIn("VK_USE_PLATFORM_METAL_EXT", header)
        self.assertIn("vkCreateMetalSurfaceEXT", header)
        self.assertIn("BX_PLATFORM_OSX || BX_PLATFORM_IOS", header)
        self.assertNotIn("vkCreateMacOSSurfaceMVK", cpp + header)
        self.assertIn('#include "jce_apple_vulkan_libraries.h"', cpp)
        self.assertIn("!headless && !s_extension[Extension::EXT_metal_surface].m_supported", cpp)
        self.assertIn("s_extension[Extension::KHR_portability_enumeration].m_supported ? "
                      "VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR", cpp)
        for extension in ("EXT_METAL_SURFACE", "KHR_PORTABILITY_ENUMERATION", "KHR_PORTABILITY_SUBSET"):
            self.assertEqual(cpp.count(f"VK_{extension}_EXTENSION_NAME"), 1)
        self.assertIn("JCE device: vulkan device=", cpp)
        if PINNED:
            self.assertEqual(cpp.count("0 == numPhysicalDevices"), 2)
            self.assertNotIn("BGFX_TEXTURE_RT_MSAA_SHIFT) | BGFX_TEXTURE_RT |", cpp)
        loader = cpp[cpp.index("static const char* const libraries[]"):cpp.index("errorState = ErrorState::LoadedVulkan1;")]
        start = cpp.index("if (NULL != vkCreateMetalSurfaceEXT")
        surface = cpp[start:cpp.index("#elif BX_PLATFORM_NX", start)]
        (self.work / "probe.cpp").write_text(PROBE.replace("@LOADER@", loader).replace("@SURFACE@", surface),
                                               encoding="utf-8")
        self.run_probe()

    def run_probe(self):
        if os.name == "nt":
            spec = importlib.util.spec_from_file_location("apple_vk_driver", ROOT / "tools/build/jce.py")
            driver = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(driver)
            env = driver.msvc_env(driver.resolve_target(None))
            compiler = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I" + str(LIBRARIES.parent)]
            exe, define = self.work / "probe.exe", "/D"
        else:
            cxx = shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
            if not cxx:
                self.skipTest("C++ compiler required for loader and surface controls")
            env, compiler = None, [cxx, "-std=c++17", "-I", str(LIBRARIES.parent), "-o", "probe"]
            exe, define = self.work / "probe", "-D"
        for mobile in (0, 1):
            with self.subTest(mobile=mobile):
                args = [*compiler, f"{define}BX_PLATFORM_IOS={mobile}", "probe.cpp"]
                build = subprocess.run(args, cwd=self.work, env=env, capture_output=True, timeout=45)
                self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
                run = subprocess.run([str(exe)], cwd=self.work, capture_output=True, timeout=10)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
