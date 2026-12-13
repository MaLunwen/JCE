"""Run renderer selection and shader policy without a graphics device or SDK.

The provider order is deliberately unrelated to JCE's preference order.
Only library, driver and browser availability are simulated.
"""
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
RENDERER = ROOT / "engine/src/renderer"
CHAINS = {
    "WINDOWS": ["D3D12", "D3D11", "Vulkan", "OpenGL"],
    "LINUX": ["Vulkan", "OpenGL"],
    "MACOS": ["Metal", "Vulkan", "OpenGL"],
    "IOS": ["Metal", "Vulkan", "OpenGL ES"],
    "TVOS": ["Metal", "Vulkan", "OpenGL ES"],
    "ANDROID": ["Vulkan", "OpenGL ES"],
    "WEB": ["WebGPU", "OpenGL ES"],
}
SUFFIX = {"D3D12": "dx11", "D3D11": "dx11", "Vulkan": "spv", "OpenGL": "glsl",
          "Metal": "mtl", "OpenGL ES": "essl", "WebGPU": "wgsl"}


def extract(text, start, end="\n}"):
    if text.count(start) != 1:
        raise AssertionError(f"Expected a unique production definition for {start}")
    first = text.index(start)
    return text[first:text.index(end, first) + len(end)]


PORTS = r"""
#include <stdio.h>
typedef enum {
    BGFX_RENDERER_TYPE_NOOP, BGFX_RENDERER_TYPE_OPENGL, BGFX_RENDERER_TYPE_OPENGLES,
    BGFX_RENDERER_TYPE_METAL, BGFX_RENDERER_TYPE_DIRECT3D11, BGFX_RENDERER_TYPE_VULKAN,
    BGFX_RENDERER_TYPE_DIRECT3D12, BGFX_RENDERER_TYPE_WEBGPU, BGFX_RENDERER_TYPE_COUNT
} bgfx_renderer_type_t;
static bool api, provider;
static int vulkan_calls;
static bool jce_web_has_gpu_api(void) { return api; }
static bool jce_renderer_apple_vulkan_available(void) { return api; }
static bool s_probe_vulkan(void) { ++vulkan_calls; return !JCE_PLATFORM_APPLE || api; }
static bool s_probe_gl_version(bgfx_renderer_type_t type) { (void)type; return true; }
static bool jce_library_exists(const char *name) { (void)name; return true; }
static bool jce_library_has_symbol(const char *name, const char *symbol)
{ (void)name; (void)symbol; return true; }
static uint8_t bgfx_get_supported_renderers(uint8_t max, bgfx_renderer_type_t *out)
{
    uint8_t count = 0;
    for (int i = 0; i < BGFX_RENDERER_TYPE_COUNT && count < max; ++i) {
        if (i == BGFX_RENDERER_TYPE_WEBGPU && !provider) continue;
        if (JCE_PLATFORM_APPLE && !provider &&
            (i == BGFX_RENDERER_TYPE_OPENGL || i == BGFX_RENDERER_TYPE_OPENGLES ||
             (JCE_PLATFORM_IOS && i == BGFX_RENDERER_TYPE_VULKAN))) continue;
        out[count++] = (bgfx_renderer_type_t)i;
    }
    return count;
}
"""

MAIN = r"""
int main(int argc, char **argv)
{
    if (argc != 3) return 1;
    api = argv[1][0] == '1';
    provider = argv[2][0] == '1';
    JceRendererBackend order[BACKEND_CHAIN_CAP], menu[BGFX_RENDERER_TYPE_COUNT+1];
    bgfx_renderer_type_t chain[BACKEND_CHAIN_CAP];
    int n = jce_renderer_caps_preferred_chain(order, BACKEND_CHAIN_CAP);
    if (n > BACKEND_CHAIN_CAP || n != jce_renderer_caps_preferred_chain(NULL, 0)) return 2;
    for (int i = 0; i < n; ++i) printf("preferred:%s\n", jce_renderer_backend_name(order[i]));
    n = get_platform_fallback_chain(chain);
    for (int i = 0; i < n; ++i) {
        const char *name = jce_renderer_backend_name(s_from_bgfx(chain[i]));
        const char *suffix = shader_suffix(chain[i]);
        if (!suffix) return 3;
        printf("runtime:%s\nsuffix:%s\n", name, suffix);
        if (backend_probe(chain[i])) printf("admitted:%s\n", name);
    }
    if (JCE_PLATFORM_IOS && !provider && vulkan_calls) return 4;
    n = jce_renderer_caps_list_backends(menu, BGFX_RENDERER_TYPE_COUNT+1);
    for (int i = 0; i < n; ++i) printf("menu:%s\n", jce_renderer_backend_name(menu[i]));
    return 0;
}
"""


def fixture(platform, old_menu):
    caps = (RENDERER / "jce_renderer_caps.c").read_text(encoding="utf-8")
    renderer = (RENDERER / "jce_renderer.c").read_text(encoding="utf-8")
    shaders = (RENDERER / "jce_shaders.c").read_text(encoding="utf-8")
    enabled = {platform}
    if platform in ("MACOS", "IOS", "TVOS"):
        enabled.add("APPLE")
    if platform == "TVOS":
        enabled.add("IOS")
    parts = ["#include <jce/renderer/jce_renderer_caps.h>"]
    for key in (*CHAINS, "APPLE"):
        parts.append(f"#undef JCE_PLATFORM_{key}\n#define JCE_PLATFORM_{key} {int(key in enabled)}")
    parts.append(PORTS)
    for signature in ("const char *jce_renderer_backend_name(", "static enum JceRendererBackend s_from_bgfx(",
                      "int jce_renderer_caps_preferred_chain(", "int jce_renderer_caps_list_backends("):
        parts.append(extract(caps, signature))
    if old_menu:
        # Model a menu that exposes WebGPU whenever compiled, even with no browser API.
        guard = "b == JCE_BACKEND_WEBGPU && !jce_web_has_gpu_api()"
        if parts[-1].count(guard) != 1:
            raise AssertionError("Web menu control drifted")
        parts[-1] = parts[-1].replace(guard, "false")
    probes = renderer.split("#else /* POSIX: Linux, macOS, Android,")
    if len(probes) != 2:
        raise AssertionError("Platform probe split drifted")
    parts.extend([extract(renderer, "static bool renderer_compiled("),
                  extract(probes[0 if platform == "WINDOWS" else 1], "static bool backend_probe("),
                  extract(renderer, "static bgfx_renderer_type_t to_bgfx_type("),
                  extract(renderer, "static bool webgpu_backend_available(void)\n{"),
                  extract(renderer, "enum { BACKEND_CHAIN_CAP =", "};"),
                  extract(renderer, "static int get_platform_fallback_chain("),
                  extract(shaders, "static const char *shader_suffix("), MAIN])
    return "\n".join(parts)


def compiler():
    includes = str(ROOT / "engine/include")
    if os.name == "nt":
        spec = importlib.util.spec_from_file_location("chain_driver", ROOT / "tools/build/jce.py")
        driver = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(driver)
        return (["cl", "/nologo", "/std:c11", "/utf-8", "/I" + includes, "probe.c"],
                driver.msvc_env(driver.resolve_target(None)))
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        raise unittest.SkipTest("Platform chain checks require a host C compiler")
    return [cc, "-std=c11", "-I", includes, "probe.c", "-o", "probe"], None


class RendererPlatformChain(unittest.TestCase):
    def test_selection(self):
        command, env = compiler()
        for platform, preferred in CHAINS.items():
            for old_menu in ([False, True] if platform == "WEB" else [False]):
                with self.subTest(platform=platform, old_menu=old_menu), tempfile.TemporaryDirectory() as tmp:
                    (Path(tmp) / "probe.c").write_text(fixture(platform, old_menu), encoding="utf-8")
                    build = subprocess.run(command, cwd=tmp, env=env, capture_output=True, timeout=45)
                    self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
                    exe = Path(tmp) / ("probe.exe" if os.name == "nt" else "probe")
                    for flags in (["00", "01", "10", "11"] if platform in ("WEB", "MACOS", "IOS", "TVOS") else ["11"]):
                        result = subprocess.run([str(exe), *flags], cwd=tmp, capture_output=True,
                                                text=True, timeout=10)
                        self.assertEqual(result.returncode, 0, result.stderr)
                        rows = {}
                        for line in result.stdout.splitlines():
                            key, value = line.split(":", 1)
                            rows.setdefault(key, []).append(value)
                        runtime = ["OpenGL ES"] if platform == "WEB" and flags != "11" else preferred
                        admitted = runtime
                        if platform in ("MACOS", "IOS", "TVOS"):
                            admitted = ["Metal"]
                            if flags[0] == "1" and (flags[1] == "1" or platform == "MACOS"):
                                admitted.append("Vulkan")
                            if flags[1] == "1":
                                admitted.append(preferred[-1])
                        self.assertEqual(rows["preferred"], preferred)
                        self.assertEqual(rows["runtime"], runtime, flags)
                        self.assertEqual(rows["suffix"], [SUFFIX[x] for x in runtime])
                        self.assertEqual(rows["admitted"], admitted)
                        if old_menu and flags == "01":
                            self.assertEqual(rows["menu"], ["Auto", "WebGPU", "OpenGL ES"])
                            self.assertNotEqual(rows["menu"], ["Auto", *admitted])
                        else:
                            self.assertEqual(rows["menu"], ["Auto", *admitted], flags)

    def test_shader_profiles(self):
        cmake = shutil.which("cmake")
        if not cmake:
            self.skipTest("CMake required for shader profiles")
        helpers = (ROOT / "cmake/JCESDKHelpers.cmake").read_text(encoding="utf-8")
        # Only the production functions are scriptable. The full SDK enables ASM.
        parts = ["cmake_minimum_required(VERSION 3.20)"]
        for name in ("jce_shader_profiles", "jce_shader_pak_exclude_flags"):
            parts.append(extract(helpers, f"function({name} OUT_VAR)", "\nendfunction()"))
        parts.extend(["jce_shader_profiles(profiles)", "jce_shader_pak_exclude_flags(excludes)",
                      'message("profiles=${profiles}|${excludes}")'])
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "check.cmake").write_text("\n".join(parts), encoding="utf-8")
            for platform, chain in CHAINS.items():
                keys = ["", "JCE_WEBGPU_BROWSER", "JCE_SDK_WEBGPU_BROWSER"] if platform == "WEB" else [""]
                for key in keys:
                    with self.subTest(platform=platform, enable=key):
                        target = "IOS" if platform == "TVOS" else platform
                        args = [cmake, f"-DJCE_PLATFORM_{target}=ON"]
                        if key:
                            args.append(f"-D{key}=ON")
                        run = subprocess.run([*args, "-P", "check.cmake"], cwd=tmp,
                                             capture_output=True, text=True, timeout=15)
                        self.assertEqual(run.returncode, 0, run.stderr)
                        text, excluded = run.stderr.split("profiles=")[1].strip().split("|")
                        required = {SUFFIX[x] for x in chain if key or x != "WebGPU"}
                        self.assertEqual(set(text.split(";")), required)
                        self.assertEqual(set(re.findall(r"_(\w+)\.bin", excluded)),
                                         (set(SUFFIX.values()) | {"essl1"}) - required)


if __name__ == "__main__":
    unittest.main()
