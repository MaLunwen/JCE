/* Complete Lua owner + real Lua/Core. The ports below only observe actual
 * resources and forward allocation/free; they never replace VM operations. */
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_json.h>
#include "jce_script_internal.h"
#include "unity.h"
#include <stdlib.h>
#include <string.h>

typedef struct Recorder {
    int produced, released, reads, bytes_freed, roots_freed, calls, bad_release;
    int arm, fail, failed_allocations, null_result;
    size_t size;
    char *owned;
    void *bytes;
    JceJson *root;
    lua_Alloc allocator;
    void *allocator_user;
} Recorder;
static Recorder rec;
static JceScript *vm;

static void *fault_alloc(void *user, void *ptr, size_t old, size_t size)
{
    Recorder *r = (Recorder *)user;
    if (r->fail && size && (!ptr || size > old)) {
        ++r->failed_allocations;
        return NULL; /* including Lua's emergency-GC retry */
    }
    return r->allocator(r->allocator_user, ptr, old, size);
}

static JceJson *observe_parse(const char *text, size_t size)
{
    JceJson *root = jce_json_parse_strict(text, size);
    rec.root = root;
    if (root && rec.arm == 3) rec.fail = 1;
    return root;
}
static void observe_json_free(JceJson *root)
{
    if (root && root == rec.root) {
        ++rec.roots_freed;
        rec.root = NULL;
        rec.fail = 0;
    }
    jce_json_free(root);
}
static void observe_free(void *ptr)
{
    if (ptr && ptr == rec.bytes) {
        ++rec.bytes_freed;
        rec.bytes = NULL;
        if (rec.arm == 2) rec.fail = 0;
    }
    jce_free(ptr);
}
#define jce_json_parse_strict observe_parse
#define jce_json_free observe_json_free
#define jce_free observe_free
#include JCE_LUA_OWNER
#undef jce_json_parse_strict
#undef jce_json_free
#undef jce_free
#include JCE_LUA_BINDINGS

static char *produce(void *user)
{
    Recorder *r = (Recorder *)user;
    ++r->produced;
    if (r->null_result) return NULL;
    r->owned = (char *)malloc(r->size + 1u);
    if (!r->owned) return NULL;
    memset(r->owned, 'x', r->size);
    if (r->size >= 7u) memcpy(r->owned, "\xe7\xa7\x8d\"\\ok", 7u);
    r->owned[r->size] = '\0';
    if (r->arm == 1) r->fail = 1;
    return r->owned;
}
static char *produce_component(void *user, JceScriptEntity e, const char *type)
{
    (void)e; (void)type;
    return produce(user);
}
static void release_text(void *user, char *text)
{
    Recorder *r = (Recorder *)user;
    r->fail = 0;
    ++r->released;
    if (text != r->owned || !text) { ++r->bad_release; return; }
    free(text);
    r->owned = NULL;
}
static void *read_asset(void *user, const char *path, uint64_t *size)
{
    static const char json[] = "{\"values\":[null,false,\"\xe7\xa7\x8d\\\"\\\\\"],\"object\":{}}";
    static const char text[] = {'a', '\0', 'b', '\\', '"'};
    Recorder *r = (Recorder *)user;
    const char *data = strstr(path, ".json") ? json : text;
    size_t length = strstr(path, ".json") ? sizeof json - 1u : sizeof text;
    ++r->reads;
    r->bytes = jce_malloc(length);
    if (!r->bytes) { *size = 0u; return NULL; }
    memcpy(r->bytes, data, length);
    *size = (uint64_t)length;
    if (r->arm == 2) r->fail = 1;
    return r->bytes;
}
static bool set_json(void *user, JceScriptEntity e, const char *type, const char *json)
{
    (void)e; (void)type; (void)json;
    ++((Recorder *)user)->calls;
    return true;
}
static void send(void *user, JceScriptEntity e, const char *msg, double n, const char *str)
{
    (void)e; (void)msg; (void)n; (void)str;
    ++((Recorder *)user)->calls;
}
static void log_text(void *user, const char *text)
{
    (void)text;
    ++((Recorder *)user)->calls;
}
static bool save_available(void *user) { (void)user; return true; }
static char *produce_save_read(void *user, const char *key)
{ (void)key; return produce(user); }
static char *produce_save_write(void *user, const char *key, const char *text, bool create_new)
{ (void)key; (void)text; (void)create_new; return produce(user); }
static bool save_token(void *user, const char *token)
{ (void)token; ++((Recorder *)user)->calls; return true; }
static JceScriptHost host(void)
{
    JceScriptHost h = {0};
    h.user = &rec; h.comp_get_json = produce_component; h.render_get_json = produce;
    h.json_free = release_text; h.read_file = read_asset;
    h.comp_set_json = set_json; h.send_message = send; h.log = log_text;
    h.save_available=save_available; h.save_read=produce_save_read;
    h.save_write=produce_save_write; h.save_poll=produce_save_read;
    h.save_cancel=save_token; h.save_release=save_token; h.save_text_free=release_text;
    return h;
}
static void open_vm(const JceScriptHost *h, size_t size)
{
    vm = script_lua_create_sized(h, size);
    TEST_ASSERT_NOT_NULL(vm);
    rec.allocator = lua_getallocf(vm->L, &rec.allocator_user);
    lua_setallocf(vm->L, fault_alloc, &rec);
}
static int eval(const char *source)
{
    int status = luaL_loadstring(vm->L, source);
    if (status == LUA_OK) status = lua_pcall(vm->L, 0, LUA_MULTRET, 0);
    rec.fail = 0; /* old owners may not reach release; keep teardown ordinary */
    return status;
}
void setUp(void) { memset(&rec, 0, sizeof rec); rec.size = 128u; vm = NULL; }
void tearDown(void)
{
    rec.fail = 0;
    if (rec.owned) { free(rec.owned); rec.owned = NULL; }
    if (rec.bytes) { jce_free(rec.bytes); rec.bytes = NULL; }
    if (rec.root) { jce_json_free(rec.root); rec.root = NULL; }
    if (vm) { script_lua_destroy(vm); vm = NULL; }
}
static void test_owned_copy_oom_releases_component_and_render_once(void)
{
    JceScriptHost h = host();
    open_vm(&h, sizeof h);
    rec.arm = 1;
    TEST_ASSERT_NOT_EQUAL(LUA_OK, eval("return jce.comp_get(1, 'Transform')"));
    TEST_ASSERT_EQUAL_STRING("not enough memory", lua_tostring(vm->L, -1));
    TEST_ASSERT_TRUE(rec.failed_allocations > 0);
    TEST_ASSERT_EQUAL_INT(1, rec.produced);
    TEST_ASSERT_EQUAL_INT(1, rec.released);
    TEST_ASSERT_NULL(rec.owned);
    TEST_ASSERT_EQUAL_INT(0, rec.bad_release);
    lua_settop(vm->L, 0);
    TEST_ASSERT_NOT_EQUAL(LUA_OK, eval("return jce.render_get()"));
    TEST_ASSERT_EQUAL_INT(2, rec.produced);
    TEST_ASSERT_EQUAL_INT(2, rec.released);
    TEST_ASSERT_NULL(rec.owned);
}
static void test_asset_text_oom_retires_actual_file_bytes(void)
{
    JceScriptHost h = host();
    open_vm(&h, sizeof h); rec.arm = 2;
    TEST_ASSERT_NOT_EQUAL(LUA_OK, eval("return jce.asset_read_text('data/owned.txt')"));
    TEST_ASSERT_TRUE(rec.failed_allocations > 0);
    TEST_ASSERT_EQUAL_INT(1, rec.reads);
    TEST_ASSERT_EQUAL_INT(1, rec.bytes_freed);
    TEST_ASSERT_NULL(rec.bytes);
}
static void test_json_conversion_oom_retires_actual_core_tree(void)
{
    JceScriptHost h = host();
    open_vm(&h, sizeof h); rec.arm = 3;
    TEST_ASSERT_NOT_EQUAL(LUA_OK, eval("return jce.asset_read_json('data/owned.json')"));
    TEST_ASSERT_TRUE(rec.failed_allocations > 0);
    TEST_ASSERT_EQUAL_INT(1, rec.bytes_freed);
    TEST_ASSERT_EQUAL_INT(1, rec.roots_freed);
    TEST_ASSERT_NULL(rec.root);
}
static void test_missing_releaser_and_clean_short_host_never_produce(void)
{
    JceScriptHost h = host();
    h.json_free = NULL;
    open_vm(&h, sizeof h);
    TEST_ASSERT_EQUAL_INT(LUA_OK, eval("assert(jce.comp_get(1,'T')==nil); assert(jce.render_get()==nil)"));
    TEST_ASSERT_EQUAL_INT(0, rec.produced);
    script_lua_destroy(vm); vm = NULL;
    h = host();
    open_vm(&h, offsetof(JceScriptHost, json_free));
    TEST_ASSERT_EQUAL_INT(LUA_OK, eval("assert(jce.comp_get(1,'T')==nil); assert(jce.render_get()==nil)"));
    TEST_ASSERT_EQUAL_INT(0, rec.produced);
}
static void test_no_host_and_null_producer_keep_nil(void)
{
    JceScriptHost h = host();
    open_vm(NULL, 0u);
    TEST_ASSERT_EQUAL_INT(LUA_OK, eval("assert(jce.comp_get(1,'T')==nil); assert(jce.render_get()==nil)"));
    script_lua_destroy(vm); vm = NULL;
    open_vm(&h, sizeof h); rec.null_result = 1;
    TEST_ASSERT_EQUAL_INT(LUA_OK, eval("assert(jce.comp_get(1,'T')==nil); assert(jce.render_get()==nil)"));
    TEST_ASSERT_EQUAL_INT(2, rec.produced);
    TEST_ASSERT_EQUAL_INT(0, rec.released);
}
static void test_empty_large_and_utf8_owned_results_keep_exact_lengths(void)
{
    JceScriptHost h = host();
    size_t size;
    const char *text;
    open_vm(&h, sizeof h); rec.size = 0u;
    TEST_ASSERT_EQUAL_INT(LUA_OK, eval("return jce.comp_get(1,'T')"));
    text = lua_tolstring(vm->L, -1, &size);
    TEST_ASSERT_NOT_NULL(text); TEST_ASSERT_EQUAL_UINT(0u, size);
    lua_settop(vm->L, 0); rec.size = 1024u * 1024u + 17u;
    TEST_ASSERT_EQUAL_INT(LUA_OK, eval("return jce.render_get()"));
    text = lua_tolstring(vm->L, -1, &size);
    TEST_ASSERT_EQUAL_UINT(rec.size, size);
    TEST_ASSERT_EQUAL_MEMORY("\xe7\xa7\x8d\"\\ok", text, 7u);
    TEST_ASSERT_EQUAL_INT(2, rec.released);
}
static void test_vm_nul_refusal_precedes_host_for_required_optional_and_assets(void)
{
    JceScriptHost h = host();
    open_vm(&h, sizeof h);
    TEST_ASSERT_EQUAL_INT(LUA_OK, eval(
        "local z=string.char(0); local function bad(f) assert(not pcall(f)) end; "
        "bad(function() jce.comp_get(1,'T'..z..'x') end); "
        "bad(function() jce.comp_set(1,'T','{}'..z..'x') end); "
        "bad(function() jce.send_message(1,'m',0,'a'..z..'b') end); "
        "bad(function() jce.log('a'..z..'b') end); "
        "assert(jce.asset_read_text('data/a.txt'..z..'x')==nil); "
        "local v,e=jce.asset_read_json('data/a.json'..z..'x'); assert(v==nil and e=='invalid_path')"));
    TEST_ASSERT_EQUAL_INT(0, rec.produced);
    TEST_ASSERT_EQUAL_INT(0, rec.calls);
    TEST_ASSERT_EQUAL_INT(0, rec.reads);
}
static void test_valid_cstring_coercions_and_asset_bytes_are_preserved(void)
{
    JceScriptHost h = host();
    open_vm(&h, sizeof h);
    TEST_ASSERT_EQUAL_INT(LUA_OK, eval(
        "assert(jce.comp_set(1,'','{\"q\":\"\\\\u0000\"}')); "
        "jce.send_message(1,7); jce.send_message(1,'m',0,{}); "
        "jce.send_message(1,'m',0,23); jce.log(); "
        "local t=jce.asset_read_text('data/a.txt'); assert(#t==5 and t:byte(2)==0); "
        "local j,e=jce.asset_read_json('data/a.json'); "
        "assert(e==nil and j.values[1]==jce.json_null and j.values[2]==false and type(j.object)=='table')"));
    TEST_ASSERT_EQUAL_INT(5, rec.calls);
    TEST_ASSERT_EQUAL_INT(2, rec.bytes_freed);
    TEST_ASSERT_EQUAL_INT(1, rec.roots_freed);
}
static void test_save_owned_results_release_on_real_lua_copy_oom(void)
{
    JceScriptHost h=host();open_vm(&h,sizeof h);rec.arm=1;
    const char *calls[]={"return jce.save_read('session')",
        "return jce.save_write('session','{}',true)","return jce.save_poll('fedcba9876543210')"};
    for(unsigned i=0;i<3;++i) {
        lua_settop(vm->L,0);TEST_ASSERT_NOT_EQUAL(LUA_OK,eval(calls[i]));
        TEST_ASSERT_EQUAL_INT((int)i+1,rec.produced);TEST_ASSERT_EQUAL_INT((int)i+1,rec.released);
        TEST_ASSERT_NULL(rec.owned);TEST_ASSERT_EQUAL_INT(0,rec.bad_release);
    }
    TEST_ASSERT_TRUE(rec.failed_allocations>0);
}
static void test_save_missing_releaser_and_short_host_never_produce(void)
{
    JceScriptHost h=host();h.save_text_free=NULL;open_vm(&h,sizeof h);
    const char *check="assert(jce.save_read('session')==nil);assert(jce.save_write('session','{}',false)==nil);assert(jce.save_poll('fedcba9876543210')==nil)";
    TEST_ASSERT_EQUAL_INT(LUA_OK,eval(check));TEST_ASSERT_EQUAL_INT(0,rec.produced);
    script_lua_destroy(vm);vm=NULL;h=host();open_vm(&h,offsetof(JceScriptHost,save_text_free));
    TEST_ASSERT_EQUAL_INT(LUA_OK,eval(check));TEST_ASSERT_EQUAL_INT(0,rec.produced);
}
static void test_save_inputs_refuse_real_vm_nul_and_require_explicit_write_mode(void)
{
    JceScriptHost h=host();open_vm(&h,sizeof h);
    TEST_ASSERT_EQUAL_INT(LUA_OK,eval(
        "local z=string.char(0);local function bad(f) assert(not pcall(f)) end;"
        "bad(function() jce.save_read('s'..z..'x') end);"
        "bad(function() jce.save_write('s','x'..z..'y',false) end);"
        "bad(function() jce.save_poll('fedcba98'..z..'76543210') end);"
        "bad(function() jce.save_cancel('a'..z..'b') end);"
        "bad(function() jce.save_release('a'..z..'b') end);"
        "bad(function() jce.save_write('s','{}') end);"
        "bad(function() jce.save_write('s','{}',1) end)"));
    TEST_ASSERT_EQUAL_INT(0,rec.produced);TEST_ASSERT_EQUAL_INT(0,rec.calls);
    TEST_ASSERT_EQUAL_INT(LUA_OK,eval("assert(jce.save_available());assert(jce.save_cancel('fedcba9876543210'));assert(jce.save_release('fedcba9876543210'));return jce.save_write('session','{\"q\":\"\\\\u0000\"}',false)"));
    TEST_ASSERT_EQUAL_INT(1,rec.produced);TEST_ASSERT_EQUAL_INT(1,rec.released);TEST_ASSERT_EQUAL_INT(2,rec.calls);
}
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_save_owned_results_release_on_real_lua_copy_oom);
    RUN_TEST(test_save_missing_releaser_and_short_host_never_produce);
    RUN_TEST(test_save_inputs_refuse_real_vm_nul_and_require_explicit_write_mode);

    RUN_TEST(test_owned_copy_oom_releases_component_and_render_once);
    RUN_TEST(test_asset_text_oom_retires_actual_file_bytes);
    RUN_TEST(test_json_conversion_oom_retires_actual_core_tree);
    RUN_TEST(test_missing_releaser_and_clean_short_host_never_produce);
    RUN_TEST(test_no_host_and_null_producer_keep_nil);
    RUN_TEST(test_empty_large_and_utf8_owned_results_keep_exact_lengths);
    RUN_TEST(test_vm_nul_refusal_precedes_host_for_required_optional_and_assets);
    RUN_TEST(test_valid_cstring_coercions_and_asset_bytes_are_preserved);
    return UNITY_END();
}
