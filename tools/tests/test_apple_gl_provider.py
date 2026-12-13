"""Headless Apple GL provider checks. JCE_TEST_BGFX_SRC enables full bgfx/src compilation."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "cmake/JCEBgfxAppleGL.cmake"
ADAPTER = ROOT / "cmake/toolchains/jce-apple-gl-context.inc.h"
BRIDGE = ROOT / "engine/src/os/platform/jce_apple_gl_bridge.h"
PINNED = os.environ.get("JCE_TEST_BGFX_SRC")

# Emulate bgfx's repeated X-macro expansion for declarations, imports and release.
IMPORTS = r'''
#ifdef GL_EXTENSION
# define GL_IMPORT GL_EXTENSION
#endif
GL_IMPORT(false, GetInt, glGetIntegerv, glGetIntegerv);
GL_IMPORT(false, GetString, glGetString, glGetString);
GL_IMPORT(false, JceAppleGlProc, glAttachShader, glAttachShader);
GL_IMPORT(false, JceAppleGlProc, glViewport, glViewport);
GL_IMPORT(true, JceAppleGlProc, glBindFramebuffer, glBindFramebuffer);
GL_IMPORT(true, JceAppleGlProc, glGenFramebuffers, glGenFramebuffers);
GL_IMPORT(true, JceAppleGlProc, glDeleteFramebuffers, glDeleteFramebuffers);
GL_IMPORT(true, JceAppleGlProc, glCheckFramebufferStatus, glCheckFramebufferStatus);
GL_IMPORT(true, JceAppleGlProc, glFramebufferTexture2D, glFramebufferTexture2D);
GL_IMPORT(true, JceAppleGlProc, glGenVertexArrays, glGenVertexArrays);
GL_IMPORT(true, JceAppleGlProc, glDeleteVertexArrays, glDeleteVertexArrays);
GL_IMPORT(true, JceAppleGlProc, glGetStringi, glGetStringi);
GL_IMPORT(true, JceAppleGlProc, glBindVertexArray, glBindVertexArray);
#ifdef GL_EXTENSION
GL_EXTENSION(true, JceAppleGlProc, glBindVertexArray, glBindVertexArrayOES);
#endif
#undef GL_EXTENSION
#undef GL_IMPORT
'''

CONTROL = r'''
#include <cassert>
#include <cstring>
#include "jce_apple_gl_bridge.h"
#define BX_TRACE(...) ((void)0)
#define BGFX_RESET_VSYNC 1
using GLint = int;
using GetInt = void (*)(int, GLint*);
using GetString = const char* (*)(int);
enum { GL_CONTEXT_PROFILE_MASK, GL_CONTEXT_CORE_PROFILE_BIT = 1, GL_VERSION };
static bool matches = true;
static void getInt(int key, GLint* value) {
    assert(key == GL_CONTEXT_PROFILE_MASK);
    *value = matches ? GL_CONTEXT_CORE_PROFILE_BIT : 2;
}
static const char* getString(int key) {
    assert(key == GL_VERSION);
    return matches ? "OpenGL ES 3.0" : "4.1";
}
struct Resolution { int reset; };
struct SwapChainGL;
static struct { void *context; } g_platformData;
#include "jce-apple-gl-context.inc.h"

struct State {
    const char *missing = "";
    bool current = true;
    int interval = -1, swaps = 0, aliases = 0;
    uint32_t fbo = 0;
};
static void stub() {}
static JceAppleGlProc proc(void* user, const char* name) {
    auto* s = static_cast<State*>(user);
    if (!strcmp(name, "glGetIntegerv")) return reinterpret_cast<JceAppleGlProc>(getInt);
    if (!strcmp(name, "glGetString")) return reinterpret_cast<JceAppleGlProc>(getString);
    if (!strcmp(s->missing, name) || !strcmp(name, "glBindVertexArray")) return nullptr;
    if (!strcmp(name, "glBindVertexArrayOES")) ++s->aliases;
    return stub;
}
int main() {
    GlContext gl;
    State s;
    JceAppleGlBridge bridge = {
        &s, [](void* p){return static_cast<State*>(p)->current;},
        [](void* p){++static_cast<State*>(p)->swaps; return true;}, proc,
        [](void* p){return static_cast<State*>(p)->fbo;},
        [](void* p, int i){static_cast<State*>(p)->interval = i; return false;}
    };
    assert(!gl.create({0}));
    g_platformData.context = &bridge;
    s.current = false;
    assert(!gl.create({0}));
    s.current = true;
    if (BGFX_CONFIG_RENDERER_OPENGLES) {
        assert(!gl.create({0}));
        s.fbo = 9;
    }
    matches = false;
    assert(!gl.create({0}) && !gl.isValid() && !glAttachShader);
    matches = true;
    s.missing = "glViewport";
    assert(!gl.create({0}) && !gl.isValid() && !glAttachShader);
    s.missing = "glBindFramebuffer";
    assert(!gl.create({0}) && !gl.isValid() && !glViewport);
    s.missing = "";
    s.aliases = 0;
    assert(gl.create({1}) && gl.isValid() && gl.m_defaultFbo == s.fbo);
    assert(s.interval == 1 && s.aliases == 1 && glBindVertexArray == stub);
    assert(!gl.getCaps() && !gl.createSwapChain(nullptr, 1, 1));
    gl.resize({0});
    assert(!s.interval);
    gl.swap();
    assert(s.swaps == 1);
    s.fbo = UINT32_MAX;
    assert(!gl.beginFrame());
    s.current = false;
    s.fbo = 13;
    assert(!gl.beginFrame());
    s.current = true;
    assert(gl.beginFrame() && gl.m_defaultFbo == 13);
    gl.destroy();
    assert(!gl.isValid() && !glBindVertexArray && !glAttachShader && !gl.beginFrame());
    s.missing = "glAttachShader";
    assert(!gl.create({0}));
}
'''


class AppleGLProviderTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="jce-apple-gl-")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.out = self.work / "provider"
        self.out.mkdir()

    def stage(self, source, out=None):
        script = self.work / "stage.cmake"
        script.write_text(
            f'cmake_minimum_required(VERSION 3.24)\ninclude("{MODULE.as_posix()}")\n'
            f'jce_bgfx_apple_gl("{source.as_posix()}" "{(out or self.out).as_posix()}")\n',
            encoding="utf-8")
        return subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True, timeout=30)

    def compile_profiles(self, unit, includes=(), run=False):
        msvc = shutil.which("cl") if os.name == "nt" else None
        cxx = msvc or shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("No host C++ compiler")
        for gl, es in [(31, 0), (0, 30)]:
            with self.subTest(gl=gl, es=es):
                exe = self.out / ("probe.exe" if os.name == "nt" else "probe")
                args = [cxx]
                if msvc:
                    args += ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/Zc:preprocessor", "/Zc:__cplusplus"]
                    args += ["/Fe" + str(exe)] if run else ["/c"]
                else:
                    args += ["-std=c++20"]
                    args += ["-o", str(exe)] if run else ["-c"]
                args += ["-DBX_CONFIG_DEBUG=0", f"-DBGFX_CONFIG_RENDERER_OPENGL={gl}",
                         f"-DBGFX_CONFIG_RENDERER_OPENGLES={es}", *["-I" + str(p) for p in includes], unit]
                result = subprocess.run(args, cwd=self.out, capture_output=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                if run:
                    subprocess.run([str(exe)], cwd=self.out, check=True, timeout=10)

    def test_single_context_and_recovery(self):
        shutil.copy(ADAPTER, self.out)
        shutil.copy(BRIDGE, self.out)
        (self.out / "glimports.h").write_text(IMPORTS, encoding="utf-8")
        (self.out / "probe.cpp").write_text(CONTROL, encoding="utf-8")
        self.compile_profiles("probe.cpp", run=True)

    def test_no_in_place_staging_or_unqualified_inputs(self):
        src = self.work / "src"
        src.mkdir()
        (src / "renderer_gl.h").write_bytes(b"unqualified")
        self.assertIn("separate build directory", self.stage(src, src).stderr)
        self.assertIn("Unexpected bgfx Apple GL input", self.stage(src).stderr)
        self.assertEqual(list(self.out.iterdir()), [])

    @unittest.skipUnless(PINNED, "set JCE_TEST_BGFX_SRC to the pinned bgfx/src")
    def test_pinned_renderer(self):
        src = Path(PINNED).resolve()
        original = hashlib.sha256((src / "renderer_gl.cpp").read_bytes()).digest()
        result = self.stage(src)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(hashlib.sha256((src / "renderer_gl.cpp").read_bytes()).digest(), original)
        body = (self.out / "renderer_gl.cpp").read_text(encoding="utf-8")
        self.assertEqual(body.count("if (!m_glctx.beginFrame()) return;"), 1)
        self.assertIn("if (!m_glctx.isValid()) {", body)
        self.assertIn("m_backBufferFbo = m_msaaBackBufferFbo = m_glctx.m_defaultFbo;", body)
        shutil.copy(BRIDGE, self.out)
        parts = ["glcontext_egl", "glcontext_wgl", "glcontext_html5", "renderer_gl"]
        (self.out / "provider.cpp").write_text(
            "".join(f'#include "{name}.cpp"\n' for name in parts), encoding="utf-8")
        includes = [self.out, src, src.parent / "3rdparty", src.parent / "3rdparty/khronos",
                    src.parent / "include", src.parents[1] / "bx/include", src.parents[1] / "bimg/include"]
        if os.name == "nt" and shutil.which("cl"):
            includes.append(src.parents[1] / "bx/include/compat/msvc")
        self.compile_profiles("provider.cpp", includes)


if __name__ == "__main__":
    unittest.main()
