/* Actual Runtime + current Lua providers + real native HostStore/Core/Platform.
 * Stats is an explicitly configured callback backend, not a persistence mock. */
#include "unity.h"
#include <jce/application/jce_runtime.h>
#include <jce/application/jce_host_store.h>
#include <jce/middleware/scene/jce_scene.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/core/jce_thread.h>
#include <jce/os/core/jce_timer.h>
#include <jce/os/platform/jce_host_paths.h>
#include "jce_host_store_internal.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#ifndef RUNTIME_STORE_SCRIPT_FILE
#error Pass the isolated absolute Lua script path
#endif
static JceRuntime *runtime,*starting_runtime;
static JceScene *scene;
static JceHostStore *store;
static JcePlatformServices *stats_service;
static char namespace_id[33];
static char namespace_claim[1100];
static unsigned binds,unbinds,installs;
static bool bound,expect_store,vm_saw_bound,identity_at_start,destroy_saw_bound,fail_alloc,owned_namespace;
static bool claim_owned,namespace_was_absent;
static int64_t values[7];
static const char *keys[]={"starts","save_seen","write_done","read_done","destroyed","final_accepted","flushes"};
static const char source[]=
 "local M={}\n"
 "local function token(s) assert(type(s)=='string'); assert(s:find('\"status\":\"accepted\"',1,true),s); return assert(s:match('\"request\":\"([0-9a-f]+)\"')) end\n"
 "function M:on_start()\n"
 " assert(jce.stat_available()); assert(jce.stat_set('starts',1)); assert(jce.stat_flush())\n"
 " if jce.save_available() then assert(jce.stat_set('save_seen',1)); self.w=token(jce.save_write('fromlua','from-lua',false)) end\n"
 "end\n"
 "function M:on_update(dt)\n"
 " if self.w then local s=jce.save_poll(self.w); if s:find('\"status\":\"completed\"',1,true) then assert(s:find('\"result\":\"ok\"',1,true),s); assert(jce.save_release(self.w)); self.w=nil; assert(jce.stat_set('write_done',1)); self.r=token(jce.save_read('fromlua')) end\n"
 " elseif self.r then local s=jce.save_poll(self.r); if s:find('\"status\":\"completed\"',1,true) then assert(s:find('\"result\":\"ok\"',1,true),s); assert(s:find('\"text\":\"from-lua\"',1,true),s); assert(jce.save_release(self.r)); self.r=nil; assert(jce.stat_set('read_done',1)) end end\n"
 "end\n"
 "function M:on_destroy() assert(jce.stat_set('destroyed',1)); if jce.save_available() then token(jce.save_write('exit','final-lua',false)); assert(jce.stat_set('final_accepted',1)) end end\n"
 "return M\n";

/* Transparent actual dependency observers. These never supply VM/Store behavior. */
extern void rt_script_install_vm(JceRuntime *rt);
bool runtime_store_observe_bind(JceHostStore *s,JceProjectIdentityStatus status,const char *id,size_t n)
{ ++binds;bool ok=jce_host_store_bind_runtime_internal(s,status,id,n);if(ok)bound=true;return ok; }
void runtime_store_observe_unbind(JceHostStore *s)
{ ++unbinds;bound=false;jce_host_store_unbind_runtime_internal(s); }
void runtime_store_observe_install(JceRuntime *rt)
{ ++installs;starting_runtime=rt;vm_saw_bound=!expect_store||bound;rt_script_install_vm(rt); }
void *runtime_store_alloc(size_t n)
{ if(fail_alloc){fail_alloc=false;return NULL;}return jce_malloc(n); }
static void *stats_create(const char *config){(void)config;return values;}
static bool stats_set(void *self,const char *key,int64_t value)
{ (void)self;for(unsigned i=0;i<7;++i)if(!strcmp(key,keys[i])){values[i]=value;
  if(i==0){char id[33];JceProjectIdentityStatus status=jce_runtime_project_identity(starting_runtime,id,sizeof(id));
   identity_at_start=expect_store?(status==JCE_PROJECT_IDENTITY_VALID&&!strcmp(id,namespace_id)):(status==JCE_PROJECT_IDENTITY_ABSENT);}
  if(i==4)destroy_saw_bound=!expect_store||bound;
  return true;}return false; }
static int64_t stats_get(void *self,const char *key,int64_t fallback)
{(void)self;for(unsigned i=0;i<7;++i)if(!strcmp(key,keys[i]))return values[i];return fallback;}
static bool stats_flush(void *self){(void)self;++values[6];return true;}

void setUp(void)
{
 runtime=starting_runtime=NULL;scene=NULL;store=NULL;stats_service=NULL;
 binds=unbinds=installs=0;bound=expect_store=vm_saw_bound=identity_at_start=destroy_saw_bound=fail_alloc=owned_namespace=false;
 claim_owned=namespace_was_absent=false;namespace_claim[0]=0;
 memset(values,0,sizeof(values));
 snprintf(namespace_id,sizeof(namespace_id),"a1b2c3d4e5f60000%016" PRIx64,jce_time_perf_counter());
 TEST_ASSERT_TRUE(jce_fs_host_write_all(RUNTIME_STORE_SCRIPT_FILE,source,sizeof(source)-1));
 scene=jce_scene_create();TEST_ASSERT_NOT_NULL(scene);
 JceEntity entity=jce_scene_create_entity(scene,"runtime-store-probe");
 JceTransform t={0};t.rotation.w=1;t.scale.x=t.scale.y=t.scale.z=1;jce_scene_set_transform(scene,entity,&t);
 JceScriptComponent component={0};snprintf(component.script_path,sizeof(component.script_path),"%s",RUNTIME_STORE_SCRIPT_FILE);
 jce_scene_set_script(scene,entity,&component);jce_scene_set_component_enabled(scene,entity,JCE_COMP_FLAG_SCRIPT,true);
 JcePlatformBackend backend={0};backend.kind=JCE_PLATFORM_BACKEND_CUSTOM;backend.name="fixture-stats";
 backend.create=stats_create;backend.stat_set=stats_set;backend.stat_get=stats_get;backend.flush=stats_flush;
 stats_service=jce_platform_init_backend(&backend,NULL);TEST_ASSERT_NOT_NULL(stats_service);
}
static bool resolve_namespace(char *target,size_t capacity)
{
 char official[1024],base[1024],joined[1100];
 if(!jce_host_get_app_data_folder("JCE","ProjectStore",official,sizeof(official))||
    !jce_path_normalize_host_absolute(base,sizeof(base),official)||
    !jce_path_join(joined,sizeof(joined),base,namespace_id)||
    !jce_path_normalize_host_absolute(target,capacity,joined))return false;
 const size_t n=strlen(base);
 /* Check the resolved absolute target is exactly our reserved fixture child. */
 return strlen(namespace_id)==32&&!strncmp(namespace_id,"a1b2c3d4e5f60000",16)&&
    !strncmp(target,base,n)&&target[n]=='/'&&!strcmp(target+n+1,namespace_id);
}
static bool claim_namespace_if_absent(void)
{
 char target[1100];if(!resolve_namespace(target,sizeof(target)))return false;
 /* Directory/error returns UNKNOWN; neither it nor PRESENT is fresh data. */
 if(jce_fs_probe_read(target)!=JCE_FS_PRESENCE_ABSENT)return false;
 if(claim_owned)return namespace_was_absent;
 int n=snprintf(namespace_claim,sizeof(namespace_claim),"%s.runtime-fixture-owner",target);
 if(n<0||(size_t)n>=sizeof(namespace_claim))return false;
 if(!jce_fs_host_write_new(namespace_claim,namespace_id,32))return false;
 claim_owned=true;namespace_was_absent=true;
 /* Recheck after our exclusive sibling claim, before Store may create a child. */
 return jce_fs_probe_read(target)==JCE_FS_PRESENCE_ABSENT;
}
static bool claim_still_matches(void)
{
 if(!claim_owned||!namespace_was_absent)return false;
 uint64_t read=0,total=0;void *bytes=jce_fs_host_read_capped(namespace_claim,32,&read,&total);
 bool same=bytes&&read==32&&total==32&&!memcmp(bytes,namespace_id,32);
 jce_fs_buffer_free(bytes);return same;
}
static void remove_owned_namespace(void)
{
 char target[1100];
 if(store||!claim_still_matches()||!resolve_namespace(target,sizeof(target)))return;
 if(!owned_namespace&&jce_fs_probe_read(target)!=JCE_FS_PRESENCE_ABSENT)return;
 if(owned_namespace&&!jce_fs_host_remove_recursive(target))return;
 /* Without successful open/control creation, the child is never removed. */
 if(jce_fs_host_remove_file(namespace_claim)){claim_owned=false;namespace_was_absent=false;}
}
void tearDown(void)
{
 if(runtime){jce_runtime_destroy(runtime);runtime=NULL;}
 if(store)TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,jce_host_store_try_close(&store,JCE_HOST_STORE_DRAIN,3000));
 if(stats_service){jce_platform_shutdown(stats_service);stats_service=NULL;}
 if(scene){jce_scene_destroy(scene);scene=NULL;}
 (void)jce_fs_host_remove_file(RUNTIME_STORE_SCRIPT_FILE);remove_owned_namespace();
}
static bool try_open_store(void)
{if(!claim_namespace_if_absent())return false;
 JceHostStoreConfig c;jce_host_store_config_init(&c);c.project_id=namespace_id;c.project_id_size=32;c.open_timeout_ms=3000;
 bool ok=jce_host_store_open_owned(&c,&store)==JCE_HOST_STORE_OK;
 if(ok)owned_namespace=true;return ok;}
static void open_store(void)
{TEST_ASSERT_TRUE(try_open_store());TEST_ASSERT_NOT_NULL(store);}
static JceRuntime *create(JceProjectIdentityStatus status,const char *id,size_t n,JceHostStore *s,const JceRuntimeCreateOptions *o)
{JceRuntimeDesc d={0};d.scene=scene;d.enable_physics=false;
 return jce_runtime_create_with_store(&d,stats_service,o,o?sizeof(*o):0,status,id,n,s);}
static void await_read(const char *key,const char *expected,JcePlatformTextStatus wanted)
{JceHostStoreRequest request=0;TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,jce_host_store_read(store,key,strlen(key),&request));
 uint64_t start=jce_time_ticks_ms();for(;;){JcePlatformTextStatus status;const char *text;size_t n;
  JceHostStoreRequestOutcome outcome=jce_host_store_poll(store,request,&status,&text,&n);
  if(outcome==JCE_HOST_STORE_REQUEST_COMPLETED){TEST_ASSERT_EQUAL_INT(wanted,status);
   if(expected){TEST_ASSERT_NOT_NULL(text);TEST_ASSERT_EQUAL_UINT(strlen(expected),n);TEST_ASSERT_EQUAL_STRING(expected,text);}
   TEST_ASSERT_TRUE(jce_host_store_release(store,request));return;}
  TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_PENDING,outcome);TEST_ASSERT_TRUE(jce_time_ticks_ms()-start<5000);jce_thread_sleep_ms(1);}}
static void actual_lua_start_io_and_destroy_retire_in_order(void)
{
 open_store();expect_store=true;char id[33];memcpy(id,namespace_id,sizeof(id));
 runtime=create(JCE_PROJECT_IDENTITY_VALID,id,32,store,NULL);TEST_ASSERT_NOT_NULL(runtime);
 /* Check the transparent real bind observer before any potentially destructive
  * close assertion, so an omitted-bind mutant fails ordinarily without a UAF. */
 TEST_ASSERT_EQUAL_UINT(1,binds);TEST_ASSERT_TRUE(vm_saw_bound);TEST_ASSERT_TRUE(identity_at_start);
 TEST_ASSERT_EQUAL_INT64(1,values[0]);TEST_ASSERT_EQUAL_INT64(1,values[1]);TEST_ASSERT_TRUE(values[6]>0);
 memset(id,'f',32);char copied[33];TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_VALID,jce_runtime_project_identity(runtime,copied,sizeof(copied)));
 TEST_ASSERT_EQUAL_STRING(namespace_id,copied);
 JceHostStore *same=store;TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_BUSY,jce_host_store_try_close(&store,JCE_HOST_STORE_DRAIN,0));TEST_ASSERT_EQUAL_PTR(same,store);
 uint64_t start=jce_time_ticks_ms();while(!values[3]&&jce_time_ticks_ms()-start<5000){jce_runtime_step(runtime,1.0f/60);jce_thread_sleep_ms(1);}
 TEST_ASSERT_EQUAL_INT64(1,values[2]);TEST_ASSERT_EQUAL_INT64(1,values[3]);
 jce_runtime_destroy(runtime);runtime=NULL;
 TEST_ASSERT_EQUAL_INT64(1,values[4]);TEST_ASSERT_TRUE(destroy_saw_bound);TEST_ASSERT_EQUAL_INT64(1,values[5]);TEST_ASSERT_EQUAL_UINT(1,unbinds);TEST_ASSERT_FALSE(bound);
 await_read("exit","final-lua",JCE_PLATFORM_TEXT_OK);
 TEST_ASSERT_TRUE(jce_platform_stats_available(stats_service));
}
static void mismatch_and_invalid_identity_refuse_before_vm(void)
{open_store();expect_store=true;char different[33];memcpy(different,namespace_id,33);different[0]='b';
 runtime=create(JCE_PROJECT_IDENTITY_VALID,different,32,store,NULL);TEST_ASSERT_NULL(runtime);
 runtime=create(JCE_PROJECT_IDENTITY_INVALID,NULL,0,store,NULL);TEST_ASSERT_NULL(runtime);
 TEST_ASSERT_EQUAL_UINT(0,installs);TEST_ASSERT_EQUAL_INT64(0,values[0]);TEST_ASSERT_FALSE(bound);
 await_read("missing",NULL,JCE_PLATFORM_TEXT_NOT_FOUND);}
static void null_store_preserves_ordinary_lua_and_stats(void)
{runtime=create(JCE_PROJECT_IDENTITY_ABSENT,NULL,0,NULL,NULL);TEST_ASSERT_NOT_NULL(runtime);
 TEST_ASSERT_TRUE(identity_at_start);TEST_ASSERT_EQUAL_INT64(1,values[0]);TEST_ASSERT_EQUAL_INT64(0,values[1]);
 jce_runtime_step(runtime,1.0f/60);jce_runtime_destroy(runtime);runtime=NULL;
 TEST_ASSERT_EQUAL_INT64(1,values[4]);TEST_ASSERT_EQUAL_INT64(0,values[5]);TEST_ASSERT_EQUAL_UINT(0,binds);}
static void viewport_and_runtime_oom_do_not_take_store_borrow(void)
{open_store();expect_store=true;JceRuntimeCreateOptions bad={640,0};
 TEST_ASSERT_NULL(create(JCE_PROJECT_IDENTITY_VALID,namespace_id,32,store,&bad));
 fail_alloc=true;TEST_ASSERT_NULL(create(JCE_PROJECT_IDENTITY_VALID,namespace_id,32,store,NULL));
 TEST_ASSERT_FALSE(fail_alloc);TEST_ASSERT_EQUAL_UINT(0,binds);TEST_ASSERT_EQUAL_UINT(0,installs);TEST_ASSERT_EQUAL_INT64(0,values[0]);
 await_read("missing",NULL,JCE_PLATFORM_TEXT_NOT_FOUND);}
static void existing_file_and_unknown_directory_are_preserved(void)
{
 char target[1100],sentinel[1200];static const char bytes[]="keep-existing-data";
 TEST_ASSERT_TRUE(claim_namespace_if_absent());TEST_ASSERT_TRUE(resolve_namespace(target,sizeof(target)));
 TEST_ASSERT_TRUE(jce_fs_host_write_new(target,bytes,sizeof(bytes)));
 TEST_ASSERT_EQUAL_INT(JCE_FS_PRESENCE_PRESENT,jce_fs_probe_read(target));
 TEST_ASSERT_FALSE(try_open_store());TEST_ASSERT_NULL(store);
 /* No acquired child ownership: cleanup must leave the existing file intact. */
 remove_owned_namespace();TEST_ASSERT_TRUE(jce_fs_host_exists_file(target));
 uint64_t size=0;void *read=jce_fs_host_read_all(target,&size);TEST_ASSERT_NOT_NULL(read);
 TEST_ASSERT_EQUAL_UINT(sizeof(bytes),size);TEST_ASSERT_EQUAL_MEMORY(bytes,read,sizeof(bytes));jce_fs_buffer_free(read);
 TEST_ASSERT_TRUE(jce_fs_host_remove_file(target));
 TEST_ASSERT_TRUE(claim_namespace_if_absent());
 TEST_ASSERT_TRUE(jce_fs_host_create_directory(target));
 TEST_ASSERT_TRUE(jce_path_join(sentinel,sizeof(sentinel),target,"preserve.txt"));
 TEST_ASSERT_TRUE(jce_fs_host_write_new(sentinel,bytes,sizeof(bytes)));
 TEST_ASSERT_EQUAL_INT(JCE_FS_PRESENCE_UNKNOWN,jce_fs_probe_read(target));
 TEST_ASSERT_FALSE(try_open_store());TEST_ASSERT_NULL(store);
 /* Retain our separate claim through the refusal, but grant no child deletion. */
 owned_namespace=false;
 remove_owned_namespace();
 TEST_ASSERT_TRUE(jce_fs_host_exists_file(sentinel));
 /* This test itself created the child after its earlier ABSENT+exclusive claim;
  * only now authorize teardown of that controlled negative-test artifact. */
 owned_namespace=true;
}
int main(void){UNITY_BEGIN();RUN_TEST(actual_lua_start_io_and_destroy_retire_in_order);
 RUN_TEST(mismatch_and_invalid_identity_refuse_before_vm);RUN_TEST(null_store_preserves_ordinary_lua_and_stats);
 RUN_TEST(viewport_and_runtime_oom_do_not_take_store_borrow);
 RUN_TEST(existing_file_and_unknown_directory_are_preserved);return UNITY_END();}
