"""Host-only tests for Apple surface transitions. No native window or driver."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PLATFORM = ROOT / "engine/src/os/platform"

SURFACE = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "jce_apple_gl_bridge.h"
#define SDL_WINDOW_OPENGL 1u
#define SDL_WINDOW_VULKAN 2u
#define SDL_WINDOW_METAL 4u
#define SDL_GL_CONTEXT_PROFILE_ES 5
#define SDL_GL_CONTEXT_PROFILE_CORE 6
enum {SDL_GL_CONTEXT_PROFILE_MASK,SDL_GL_CONTEXT_FLAGS,SDL_GL_CONTEXT_MAJOR_VERSION,
      SDL_GL_CONTEXT_MINOR_VERSION,SDL_GL_DOUBLEBUFFER,SDL_GL_DEPTH_SIZE,SDL_GL_STENCIL_SIZE};
#define SDL_PROP_WINDOW_UIKIT_OPENGL_FRAMEBUFFER_NUMBER "fbo"
#define JCE_MALLOC malloc
#define JCE_FREE free
typedef uint64_t SDL_WindowFlags;
typedef int SDL_PropertiesID;
typedef int64_t Sint64;
typedef struct {
 void *sdl_win,*apple_gl,*metal_view;
 SDL_WindowFlags apple_flags;
 JceAppleGlBridge apple_bridge;
 int logical_w,logical_h;
 uint32_t point_w,point_h,pixel_w,pixel_h;
} JceWindow;
static int live, context, view, flags, attr[8], fbo=7, refuse_gl, fail_layer;
static void *SDL_CreateWindow(const char *title,int w,int h,SDL_WindowFlags f)
{
 assert(!live && !strcmp(title,"Game") && w==800 && h==600);
 assert(f==9 || f==12);
 if (f==9 && refuse_gl) return NULL;
 live=1;flags=(int)f;return &live;
}
static void SDL_DestroyWindow(void *s){assert(s==&live && !context && !view);live=0;}
static const char *SDL_GetWindowTitle(void *s){assert(s==&live);return "Game";}
static void *SDL_Metal_CreateView(void *s){assert(s==&live && flags==12);view=1;return &view;}
static void *SDL_Metal_GetLayer(void *v){return fail_layer?NULL:v;}
static void SDL_Metal_DestroyView(void *v){assert(v==&view && view);view=0;}
static void window_cache_point_size(JceWindow *w){w->point_w=800;w->point_h=600;}
static bool SDL_GetWindowSizeInPixels(void *s,int *w,int *h){
 assert(s==&live);*w=1600;*h=1200;return true;
}
static bool SDL_GL_SetAttribute(int a,int v){attr[a]=v;return true;}
static void *SDL_GL_CreateContext(void *w){
 assert(w==&live && flags==9 && !context && !view);
 assert(attr[0]==(JCE_PLATFORM_IOS?5:6));
 if (!JCE_PLATFORM_IOS && attr[2]==4) {assert(attr[3]==1);return NULL;}
 assert(attr[2]==3 && attr[3]==(JCE_PLATFORM_IOS?0:2));
 context=1;return &context;
}
static bool SDL_GL_MakeCurrent(void *w,void *c){return w==&live && c==&context;}
static bool SDL_GL_SwapWindow(void *s){return s==&live && context;}
static bool SDL_GL_SetSwapInterval(int i){return i==1;}
static JceAppleGlProc SDL_GL_GetProcAddress(const char *name){(void)name;return NULL;}
static void SDL_GL_DestroyContext(void *p){assert(p==&context && context);context=0;}
#if JCE_PLATFORM_IOS
static int SDL_GetWindowProperties(void *w){assert(w==&live);return 1;}
static Sint64 SDL_GetNumberProperty(int p,const char *name,int fallback){
 assert(p==1 && !strcmp(name,"fbo") && fallback==-1);return fbo;
}
#endif
#include "jce_window_apple.inc.h"
int main(void){
 JceWindow win={0};JceAppleGlBridge *b=NULL;
 win.apple_flags=15;
 fail_layer=1;assert(!apple_open_surface(&win,"Game",800,600,false));assert(!live && !view);
 fail_layer=0;assert(apple_open_surface(&win,"Game",800,600,false));
 assert(jce_window_apple_prepare(&win,false,&b) && !b && view);
 refuse_gl=1;assert(!jce_window_apple_prepare(&win,true,&b) && !b && view);
 refuse_gl=0;
 for(int i=0;i<3;++i){
   assert(jce_window_apple_prepare(&win,true,&b) && b && context);
   assert(b->make_current(b->user) && b->swap(b->user) && b->set_interval(b->user,1));
   assert(b->get_framebuffer(b->user)==(JCE_PLATFORM_IOS?(uint32_t)fbo:0u));
   assert(win.pixel_w==1600 && win.pixel_h==1200);
   assert(jce_window_apple_prepare(&win,false,&b) && !b && view && !context);
 }
#if JCE_PLATFORM_IOS
 fbo=0;assert(!jce_window_apple_prepare(&win,true,&b) && !b && !context);
 fbo=42;assert(jce_window_apple_prepare(&win,true,&b) && b->get_framebuffer(b->user)==42);
#endif
 apple_close_surface(&win);assert(!context && !live && !view);return 0;
}
"""


class AppleSurfaceTests(unittest.TestCase):
    def test_single_window_switch(self):
        cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang") or shutil.which("cl")
        if not cc:
            self.skipTest("No C compiler")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / "surface.c").write_text(SURFACE, encoding="utf-8")
            exe = folder / ("probe.exe" if os.name == "nt" else "probe")
            for mobile in (0, 1):
                with self.subTest(mobile=mobile):
                    define = f"JCE_PLATFORM_IOS={mobile}"
                    if Path(cc).stem.lower() == "cl":
                        args = [cc, "/std:c11", "/I"+str(PLATFORM), "/D"+define, "surface.c", "/Fe"+str(exe)]
                    else:
                        args = [cc, "-std=c99", "-I"+str(PLATFORM), "-D"+define, "surface.c", "-o", str(exe)]
                    subprocess.run(args, cwd=folder, timeout=30, check=True)
                    subprocess.run([str(exe)], cwd=folder, timeout=10, check=True)

    @unittest.skipUnless(os.getenv("JCE_TEST_BGFX_SRC"), "requires pinned bgfx source")
    def test_staged_target(self):
        src = Path(os.environ["JCE_TEST_BGFX_SRC"]).resolve().as_posix()
        include = (ROOT / "cmake/JCEBgfxApple.cmake").as_posix()
        for target, amalgamated in (("Darwin", "ON"), ("iOS", "OFF"), ("tvOS", "ON")):
            with self.subTest(target=target), tempfile.TemporaryDirectory() as tmp:
                folder = Path(tmp)
                cmake = f"""
cmake_minimum_required(VERSION 3.24)
project(bgfx CXX)
set(APPLE TRUE)
set(CMAKE_SYSTEM_NAME {target})
set(BGFX_AMALGAMATED {amalgamated})
include("{include}")
file(GLOB inputs "{src}/*.cpp")
add_library(bgfx STATIC ${{inputs}})
set_target_properties(bgfx PROPERTIES LINKER_LANGUAGE CXX)
function(check)
 get_target_property(defs bgfx COMPILE_DEFINITIONS)
 get_target_property(files bgfx SOURCES)
 file(WRITE "${{CMAKE_BINARY_DIR}}/observed" "${{defs}}|\n${{files}}")
endfunction()
cmake_language(DEFER CALL check)
"""
                (folder / "CMakeLists.txt").write_text(cmake, encoding="utf-8")
                out = folder / "out"
                cmd = ["cmake", "-S", str(folder), "-B", str(out), "-G", "Ninja"]
                p = subprocess.run(cmd, timeout=35, capture_output=True)
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                defs, files = (out / "observed").read_text().split("|")
                for api, version in {"METAL": 1, "VULKAN": 1, "OPENGL": 31 if target=="Darwin" else 0,
                                     "OPENGLES": 0 if target=="Darwin" else 30}.items():
                    self.assertIn(f"BGFX_CONFIG_RENDERER_{api}={version}", defs.split(";"))
                for name in (["amalgamated"] if amalgamated=="ON" else ["renderer_gl","renderer_vk","video_vk"]):
                    self.assertNotIn(f"{src}/{name}.cpp", files)
                    self.assertIn(f"jce-bgfx-apple/{name}.cpp", files)
                for header in ("jce_apple_gl_bridge.h","jce_apple_vulkan_libraries.h"):
                    self.assertEqual((out/"jce-bgfx-apple"/header).read_bytes(), (PLATFORM/header).read_bytes())


if __name__ == "__main__":
    unittest.main()
