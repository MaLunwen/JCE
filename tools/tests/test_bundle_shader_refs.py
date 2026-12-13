"""Exercise the production shader dependency selection with actual availability controls."""
import importlib.util
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[2]

class BundleShaderReferenceTests(unittest.TestCase):
    def test_apple_sdk_profile_limits(self):
        cmake = shutil.which("cmake")
        if not cmake:
            self.skipTest("CMake needed to exercise the installed SDK profile selector")
        helpers = (ROOT / "cmake/JCESDKHelpers.cmake").read_text(encoding="utf-8")
        # The complete helper activates ASM outside script mode.
        start = helpers.index("function(jce_shader_profiles OUT_VAR)")
        select = helpers[start:helpers.index("endfunction()", start) + len("endfunction()")]
        probe = """
set(APPLE TRUE)
set(JCE_SDK_TARGET_SYSTEM "${CMAKE_SYSTEM_NAME}")
jce_shader_profiles(legacy)
if(NOT legacy STREQUAL "mtl;spv")
    message(FATAL_ERROR "Legacy SDK advertised ${legacy}")
endif()
set(JCE_SDK_SHADER_PROFILES "mtl;spv;glsl;essl")
jce_shader_profiles(current)
if(NOT current STREQUAL "mtl;spv;${GL_PROFILE}")
    message(FATAL_ERROR "Unexpected target profiles ${current}")
endif()
set(JCE_SDK_SHADER_PROFILES "mtl")
jce_shader_profiles(limited)
if(NOT limited STREQUAL "mtl")
    message(FATAL_ERROR "SDK producer limits ignored: ${limited}")
endif()
"""
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "profiles.cmake"
            script.write_text("cmake_minimum_required(VERSION 3.20)\n" + select + probe,
                              encoding="utf-8")
            for system, suffix in (("Darwin", "glsl"), ("iOS", "essl")):
                with self.subTest(system=system):
                    run = subprocess.run([cmake, f"-DCMAKE_SYSTEM_NAME={system}",
                                          f"-DGL_PROFILE={suffix}", "-P", str(script)],
                                         capture_output=True, text=True, timeout=20)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_actual_variants_and_missing_required_alias(self):
        spec = importlib.util.spec_from_file_location("postfx_format_driver", ROOT / "tools/build/jce.py")
        driver = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(driver)
        source = (ROOT / "engine/src/resource/jce_bundle_deps.c").read_text(encoding="utf-8")
        start = source.index('                if (strcmp(key, "customProgramVs") == 0')
        end = source.index("\n            }\n            if (key && cJSON_IsObject", start)
        branch = source[start:end]
        resource = ROOT / "engine/src/resource"
        api = (resource / "jce_bundle_shader_refs_internal.h").read_text(encoding="utf-8")
        cooker = (resource / "jce_asset_cooker.h").read_text(encoding="utf-8")
        callback = api.index("typedef bool (*JceBundleShaderReadableFn)")
        platform = cooker.index("typedef enum JceCookPlatform")
        start = source.index("static const char *const shader_profiles[]")
        selector = source.index("bool jce_bundle_shader_profile_selected(")
        helper = "\n".join([
            api[callback:api.index(";", callback) + 1],
            cooker[platform:cooker.index("} JceCookPlatform;", platform) + len("} JceCookPlatform;")],
            source[start:source.index("static bool walk(", start)],
            source[selector:source.index("static bool parse_shader_profiles(", selector)],
        ])
        harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { const char *valuestring; } cJSON;
typedef struct { unsigned count; char paths[16][1024]; } JceBundleDepList;
static int target = -1;
static const char *available;
static bool fail_push;
static JceBundleDepList scanned;
static const char *sibling_bundle_tag(const cJSON *node) {(void)node;return "force-shared";}
static int list_push(JceBundleDepList *out,const char *path,const char *tag)
{ if(fail_push)return 0; assert(!strcmp(tag,"force-shared"));assert(out->count<16);snprintf(out->paths[out->count++],1024,"%s",path); return 1; }
''' + helper + r'''
static bool readable(const char *path, const char *profile, void *user)
{
 assert(user == &target);
 if (profile) {
  char suffix[32];
  assert(known_shader_profile(profile));
  snprintf(suffix,sizeof(suffix),"_%s.bin",profile);
  assert(strlen(path) > strlen(suffix));
  assert(strcmp(path+strlen(path)-strlen(suffix),suffix)==0);
 } else {
  assert(!strncmp(path,"shaders/",8));
 }
 if (target >= 0) return profile && jce_bundle_shader_profile_selected(profile,target);
 return available && strcmp(path,available)==0;
}
static bool scan(const char *key,const char *path)
{
 memset(&scanned,0,sizeof(scanned));JceBundleDepList *out=&scanned;
 cJSON child_data={path};const cJSON *child=&child_data;const cJSON *node=&child_data;
 JceBundleShaderReadableFn shader_readable=readable;void *shader_user=&target;
''' + branch + r'''
 return true;
}
static void expect_target(int selected, const char *first, const char *second, const char *third)
{
 target=selected;
 assert(scan("customProgramFs","shaders/fs_stock.bin"));
 const char *required[]={first,second,third};
 assert(scanned.count==(third ? 3u : 2u));
 for (size_t i=0;i<scanned.count;++i) {
  char path[128];
  snprintf(path,sizeof(path),"shaders/fs_stock_%s.bin",required[i]);
  size_t matches=0;
  for (size_t j=0;j<scanned.count;++j) matches+=strcmp(path,scanned.paths[j])==0;
  assert(matches==1);
 }
 target=-1;
}
int main(void)
{
 expect_target(JCE_COOK_PLATFORM_WINDOWS,"dx11","spv","glsl");
 expect_target(JCE_COOK_PLATFORM_LINUX,"spv","glsl",NULL);
 expect_target(JCE_COOK_PLATFORM_MACOS,"mtl","spv","glsl");
 expect_target(JCE_COOK_PLATFORM_IOS,"mtl","spv","essl");
 expect_target(JCE_COOK_PLATFORM_ANDROID,"essl","spv",NULL);
 expect_target(JCE_COOK_PLATFORM_WEB,"essl","wgsl",NULL);
 available="shaders/fs_stock_dx11.bin";
 assert(scan("customProgramFs","shaders/fs_stock.bin"));
 JceBundleDepList result=scanned;
 assert(result.count==1 && !strcmp(result.paths[0],available));
 available="shaders/fs_stock_wgsl.bin";
 assert(scan("customProgramFs","shaders/fs_stock.bin"));
 result=scanned;
 assert(result.count==1 && !strcmp(result.paths[0],available));
 available=NULL;assert(scan("customProgramFs","shaders/fs_unknown.bin"));result=scanned;
 assert(result.count==1 && !strcmp(result.paths[0],"shaders/fs_unknown.bin"));
 available="shaders/user.bin";assert(scan("customProgramVs",available));result=scanned;
 assert(result.count==1 && !strcmp(result.paths[0],available));
 available="shaders/user_dx11.bin";assert(scan("customProgramVs",available));result=scanned;
 assert(result.count==1 && !strcmp(result.paths[0],available));
 available=NULL;assert(scan("albedoTex","textures/missing.png"));result=scanned;
 assert(result.count==1 && !strcmp(result.paths[0],"textures/missing.png"));
 fail_push=true;assert(!scan("customProgramFs","shaders/required.bin"));
 assert(!scan("albedoTex","textures/required.png"));
 puts("Bundle shader refs PASS");return 0;
}
'''
        base = ROOT / "build/tests/bundle-shader-tests"
        base.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=base) as temporary:
            directory = Path(temporary)
            file = directory / "probe.c"
            file.write_text(harness, encoding="utf-8")
            if driver.HOST == "windows":
                command = ["cl", "/nologo", "/TC", "/std:c11", "/W3", str(file), "/Fe:probe.exe", "/Fo:probe.obj"]
                env = driver.msvc_env(driver.resolve_target(None))
                executable = directory / "probe.exe"
            else:
                compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
                if not compiler:
                    self.skipTest("no C compiler available for the production selector probe")
                executable = directory / "probe"
                command = [compiler, "-std=c99", str(file), "-o", str(executable)]
                env = None
            result = subprocess.run(command, cwd=directory, env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(executable)], cwd=directory, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("Bundle shader refs PASS", result.stdout)

if __name__ == "__main__":
    unittest.main()
