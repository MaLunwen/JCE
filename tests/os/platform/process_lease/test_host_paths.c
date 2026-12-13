/* Actual complete host-path owner with explicit SDL boundary ports. */
#include "unity.h"
#include <jce/os/platform/jce_host_paths.h>
#include <jce/os/core/jce_path.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_stdinc.h>
#include <windows.h>
#include <stdlib.h>
#include <string.h>
static unsigned calls,frees,live;
static const char *pref,*xdg,*home;
static char *port_pref(const char *org,const char *app)
{ (void)org;(void)app;++calls;if(!pref)return NULL;size_t n=strlen(pref)+1;
  char *p=(char*)malloc(n);if(p){memcpy(p,pref,n);++live;}return p; }
static void port_free(void *p){if(p){++frees;--live;free(p);}}
static const char *port_env(const char *name){return strcmp(name,"HOME")==0?home:xdg;}
#define SDL_GetPrefPath port_pref
#define SDL_free port_free
#define SDL_getenv port_env
#if defined(JCE_TEST_PREF_UNIX)
#define __unix__ 1
#endif
#ifndef JCE_TEST_HOST_PATH_OWNER
#define JCE_TEST_HOST_PATH_OWNER "os/platform/jce_host_paths.c"
#endif
#include JCE_TEST_HOST_PATH_OWNER
void setUp(void){calls=frees=live=0;pref="C:/Users/example/JCE/ProjectStore/";xdg="/tmp/data";home="/tmp/home";}
void tearDown(void){TEST_ASSERT_EQUAL_UINT(0,live);}
static void complete_path_is_normalized_and_freed(void){char out[128];
 TEST_ASSERT_TRUE(jce_host_get_app_data_folder("JCE","ProjectStore",out,sizeof(out)));
 TEST_ASSERT_EQUAL_STRING("C:/Users/example/JCE/ProjectStore",out);TEST_ASSERT_EQUAL_UINT(1,calls);TEST_ASSERT_EQUAL_UINT(1,frees);}
static void short_and_invalid_return_fail_without_leak(void){char out[12]="poison";
 TEST_ASSERT_FALSE(jce_host_get_app_data_folder("JCE","ProjectStore",out,sizeof(out)));TEST_ASSERT_EQUAL_STRING("",out);
 TEST_ASSERT_EQUAL_UINT(1,frees);pref="relative/data";char large[128]="poison";
 TEST_ASSERT_FALSE(jce_host_get_app_data_folder("JCE","ProjectStore",large,sizeof(large)));TEST_ASSERT_EQUAL_STRING("",large);
 TEST_ASSERT_EQUAL_UINT(2,frees);pref=NULL;
 TEST_ASSERT_FALSE(jce_host_get_app_data_folder("JCE","ProjectStore",large,sizeof(large)));TEST_ASSERT_EQUAL_UINT(2,frees);}
static void component_refusal_precedes_sdl(void){const char *bad[]={NULL,"","..","a/b","a\\b","a:b"," a","a ","a.b","\xc3\xa9"};
 for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i){char out[64]="poison";
 TEST_ASSERT_FALSE(jce_host_get_app_data_folder(bad[i],"App",out,sizeof(out)));TEST_ASSERT_EQUAL_STRING("",out);
 TEST_ASSERT_FALSE(jce_host_get_app_data_folder("Org",bad[i],out,sizeof(out)));}
 TEST_ASSERT_EQUAL_UINT(0,calls);}
static void empty_and_relative_environment_refused_before_sdl(void){
#if defined(JCE_TEST_PREF_UNIX)
 const char *bad[]={"","relative","./local","C:/not-posix"};
 for(unsigned i=0;i<4;++i){char out[64];xdg=bad[i];
 TEST_ASSERT_FALSE(jce_host_get_app_data_folder("JCE","ProjectStore",out,sizeof(out)));}
 xdg=NULL;home="";char out[128];TEST_ASSERT_FALSE(jce_host_get_app_data_folder("JCE","ProjectStore",out,sizeof(out)));
 home="relative";TEST_ASSERT_FALSE(jce_host_get_app_data_folder("JCE","ProjectStore",out,sizeof(out)));
 TEST_ASSERT_EQUAL_UINT(0,calls);home="/tmp/home";
 TEST_ASSERT_TRUE(jce_host_get_app_data_folder("JCE","ProjectStore",out,sizeof(out)));
 TEST_ASSERT_EQUAL_UINT(1,calls);
#endif
}
int main(void){UNITY_BEGIN();RUN_TEST(complete_path_is_normalized_and_freed);
 RUN_TEST(short_and_invalid_return_fail_without_leak);RUN_TEST(component_refusal_precedes_sdl);
#if defined(JCE_TEST_PREF_UNIX)
 RUN_TEST(empty_and_relative_environment_refused_before_sdl);
#endif
 return UNITY_END();}
