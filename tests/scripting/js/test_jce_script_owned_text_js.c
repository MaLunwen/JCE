/* Actual complete QuickJS backend and generated bindings, real allocator
 * failures, and transparent CString ownership observation. No fake JSValue. */
#include "jce_script_js_internal.h"
#include "unity.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#if defined(_WIN32)
#include <malloc.h>
#else
#include <malloc.h>
#endif

typedef struct Recorder {
    int fail, failed_allocations, allocations, cstrings;
    int produced, released, calls, arm, null_result, bad_release;
    size_t size;
    char *owned;
} Recorder;
static Recorder rec;
static JceJsScript *vm;
static void *test_malloc(void *user, size_t size)
{
    Recorder *r = (Recorder *)user;
    void *ptr;
    if (r->fail) { ++r->failed_allocations; return NULL; }
    ptr = malloc(size);
    if (ptr) ++r->allocations;
    return ptr;
}
static void *test_calloc(void *user, size_t count, size_t size)
{
    void *ptr;
    if (size && count > SIZE_MAX / size) return NULL;
    ptr = test_malloc(user, count * size);
    if (ptr) memset(ptr, 0, count * size);
    return ptr;
}
static void test_free(void *user, void *ptr)
{
    if (ptr) { --((Recorder *)user)->allocations; free(ptr); }
}
static void *test_realloc(void *user, void *ptr, size_t size)
{
    void *next;
    Recorder *r = (Recorder *)user;
    if (!size) { test_free(user, ptr); return NULL; }
    if (r->fail) { ++r->failed_allocations; return NULL; }
    next = realloc(ptr, size);
    if (next && !ptr) ++r->allocations;
    return next;
}
static size_t test_usable_size(const void *ptr)
{
    if (!ptr) return 0u;
#if defined(_WIN32)
    return _msize((void *)ptr);
#else
    return malloc_usable_size((void *)ptr);
#endif
}
static JSRuntime *test_runtime(void)
{
    static const JSMallocFunctions functions = {
        test_calloc, test_malloc, test_free, test_realloc, test_usable_size
    };
    return JS_NewRuntime2(&functions, &rec);
}
#define JS_NewRuntime test_runtime
#include JCE_JS_OWNER
#undef JS_NewRuntime

static const char *observe_cstring(JSContext *ctx, JSValueConst value)
{
    const char *text = JS_ToCString(ctx, value);
    if (text) ++rec.cstrings;
    return text;
}
static const char *observe_cstring_len(JSContext *ctx, size_t *size, JSValueConst value)
{
    const char *text = JS_ToCStringLen(ctx, size, value);
    if (text) ++rec.cstrings;
    return text;
}
static void observe_cstring_free(JSContext *ctx, const char *text)
{
    if (text) --rec.cstrings;
    JS_FreeCString(ctx, text);
}
#define JS_ToCString observe_cstring
#define JS_ToCStringLen observe_cstring_len
#define JS_FreeCString observe_cstring_free
#include JCE_JS_BINDINGS
#undef JS_ToCString
#undef JS_ToCStringLen
#undef JS_FreeCString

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
    if (r->arm) r->fail = 1;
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
    if (!text || text != r->owned) { ++r->bad_release; return; }
    free(text); r->owned = NULL;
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
static JSValue arm_fault(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)ctx; (void)self; (void)argc; (void)argv;
    rec.fail = 1;
    return JS_UNDEFINED;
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
    h.json_free = release_text; h.comp_set_json = set_json; h.send_message = send;
    h.save_available=save_available; h.save_read=produce_save_read;
    h.save_write=produce_save_write; h.save_poll=produce_save_read;
    h.save_cancel=save_token; h.save_release=save_token; h.save_text_free=release_text;
    return h;
}
static void open_vm(const JceScriptHost *h, size_t size)
{
    JSValue global;
    vm = (JceJsScript *)js_create_sized(h, size);
    TEST_ASSERT_NOT_NULL(vm);
    global = JS_GetGlobalObject(vm->ctx);
    JS_SetPropertyStr(vm->ctx, global, "test_arm", JS_NewCFunction(vm->ctx, arm_fault, "test_arm", 0));
    JS_FreeValue(vm->ctx, global);
}
static JSValue eval(const char *source)
{
    JSValue value = JS_Eval(vm->ctx, source, strlen(source), "@owned-control", JS_EVAL_TYPE_GLOBAL);
    rec.fail = 0; /* restore even if an old owner skipped retirement */
    return value;
}
static void clear_exception(void)
{
    JSValue error = JS_GetException(vm->ctx);
    JS_FreeValue(vm->ctx, error);
}
static void close_vm(void)
{
    js_destroy((JceScript *)vm); vm = NULL;
}
void setUp(void) { memset(&rec, 0, sizeof rec); rec.size = 128u; vm = NULL; }
void tearDown(void)
{
    rec.fail = 0;
    if (rec.owned) { free(rec.owned); rec.owned = NULL; }
    if (vm) close_vm();
}
static void test_real_js_copy_oom_releases_both_owned_results_once(void)
{
    JceScriptHost h = host();
    JSValue value;
    /* Exceed QuickJS's small arena slots so the actual allocator is reached. */
    open_vm(&h, sizeof h); rec.size = 4096u; rec.arm = 1;
    value = eval("jce.comp_get(1,'Transform')");
    TEST_ASSERT_TRUE(JS_IsException(value)); clear_exception();
    TEST_ASSERT_TRUE(rec.failed_allocations > 0);
    TEST_ASSERT_EQUAL_INT(1, rec.produced); TEST_ASSERT_EQUAL_INT(1, rec.released);
    TEST_ASSERT_NULL(rec.owned); TEST_ASSERT_EQUAL_INT(0, rec.cstrings);
    value = eval("jce.render_get()");
    TEST_ASSERT_TRUE(JS_IsException(value)); clear_exception();
    TEST_ASSERT_EQUAL_INT(2, rec.produced); TEST_ASSERT_EQUAL_INT(2, rec.released);
    TEST_ASSERT_NULL(rec.owned); TEST_ASSERT_EQUAL_INT(0, rec.bad_release);
    close_vm(); TEST_ASSERT_EQUAL_INT(0, rec.allocations);
}
static void test_missing_release_short_and_absent_hosts_do_not_produce(void)
{
    JceScriptHost h = host();
    JSValue value;
    h.json_free = NULL; open_vm(&h, sizeof h);
    value = eval("jce.comp_get(1,'T')===null && jce.render_get()===null");
    TEST_ASSERT_EQUAL_INT(1, JS_ToBool(vm->ctx, value)); JS_FreeValue(vm->ctx, value);
    TEST_ASSERT_EQUAL_INT(0, rec.produced); close_vm();
    h = host(); open_vm(&h, offsetof(JceScriptHost, json_free));
    value = eval("jce.comp_get(1,'T')===null && jce.render_get()===null");
    TEST_ASSERT_EQUAL_INT(1, JS_ToBool(vm->ctx, value)); JS_FreeValue(vm->ctx, value);
    TEST_ASSERT_EQUAL_INT(0, rec.produced); close_vm();
    open_vm(NULL, 0u);
    value = eval("jce.comp_get(1,'T')===null && jce.render_get()===null");
    TEST_ASSERT_EQUAL_INT(1, JS_ToBool(vm->ctx, value)); JS_FreeValue(vm->ctx, value);
    close_vm(); TEST_ASSERT_EQUAL_INT(0, rec.allocations);
}
static void test_empty_large_utf8_and_null_result_semantics(void)
{
    JceScriptHost h = host();
    JSValue value;
    const char *text;
    size_t size;
    open_vm(&h, sizeof h); rec.size = 0u;
    value = eval("jce.comp_get(1,'T')");
    text = JS_ToCStringLen(vm->ctx, &size, value);
    TEST_ASSERT_NOT_NULL(text); TEST_ASSERT_EQUAL_UINT(0u, size);
    JS_FreeCString(vm->ctx, text); JS_FreeValue(vm->ctx, value);
    rec.size = 1024u * 1024u + 17u;
    value = eval("jce.render_get()");
    text = JS_ToCStringLen(vm->ctx, &size, value);
    TEST_ASSERT_NOT_NULL(text); TEST_ASSERT_EQUAL_UINT(rec.size, size);
    TEST_ASSERT_EQUAL_MEMORY("\xe7\xa7\x8d\"\\ok", text, 7u);
    JS_FreeCString(vm->ctx, text); JS_FreeValue(vm->ctx, value);
    rec.null_result = 1; value = eval("jce.render_get()");
    TEST_ASSERT_TRUE(JS_IsNull(value)); JS_FreeValue(vm->ctx, value);
    TEST_ASSERT_EQUAL_INT(3, rec.produced); TEST_ASSERT_EQUAL_INT(2, rec.released);
    close_vm(); TEST_ASSERT_EQUAL_INT(0, rec.allocations);
}
static void test_vm_nul_refusal_for_required_and_optional_inputs_before_host(void)
{
    JceScriptHost h = host();
    JSValue value;
    open_vm(&h, sizeof h);
    value = eval("(()=>{let n=0; for(const f of [()=>jce.comp_get(1,'T\\u0000x'),"
        "()=>jce.comp_set(1,'T','{}\\u0000x'),"
        "()=>jce.send_message(1,'\\u0100',0,'a\\u0000b')]) {try{f()}catch(e){n++}} return n===3})()");
    TEST_ASSERT_EQUAL_INT(1, JS_ToBool(vm->ctx, value)); JS_FreeValue(vm->ctx, value);
    TEST_ASSERT_EQUAL_INT(0, rec.produced); TEST_ASSERT_EQUAL_INT(0, rec.calls);
    TEST_ASSERT_EQUAL_INT(0, rec.cstrings);
}
static void test_optional_conversion_exception_and_allocator_failure_cleanup_previous_arg(void)
{
    JceScriptHost h = host();
    JSValue value;
    open_vm(&h, sizeof h);
    value = eval("jce.send_message(1,'\\u0100',0,{toString(){throw Error('optional failed')}})");
    TEST_ASSERT_TRUE(JS_IsException(value)); clear_exception();
    TEST_ASSERT_EQUAL_INT(0, rec.calls); TEST_ASSERT_EQUAL_INT(0, rec.cstrings);
    value = eval("const wide='\\u0100'.repeat(2048);"
        "jce.send_message(1,'\\u0100',0,{toString(){test_arm();return wide}})");
    TEST_ASSERT_TRUE(JS_IsException(value)); clear_exception();
    TEST_ASSERT_TRUE(rec.failed_allocations > 0);
    TEST_ASSERT_EQUAL_INT(0, rec.calls); TEST_ASSERT_EQUAL_INT(0, rec.cstrings);
    close_vm(); TEST_ASSERT_EQUAL_INT(0, rec.allocations);
}
static void test_valid_empty_defaults_numeric_and_escaped_text_inputs(void)
{
    JceScriptHost h = host();
    JSValue value;
    open_vm(&h, sizeof h);
    value = eval("jce.comp_set(1,'','{\"q\":\"\\\\u0000\"}');"
        "jce.send_message(1,7); jce.send_message(1,'m',0,null);"
        "jce.send_message(1,'m',0,23); jce.send_message(1,'\\u79cd\"\\\\',0,'');");
    TEST_ASSERT_FALSE(JS_IsException(value)); JS_FreeValue(vm->ctx, value);
    TEST_ASSERT_EQUAL_INT(5, rec.calls); TEST_ASSERT_EQUAL_INT(0, rec.cstrings);
    close_vm(); TEST_ASSERT_EQUAL_INT(0, rec.allocations);
}
static void test_save_owned_result_copy_oom_and_missing_releaser(void)
{
    JceScriptHost h=host();open_vm(&h,sizeof h);rec.size=4096u;rec.arm=1;
    const char *calls[]={"jce.save_read('session')","jce.save_write('session','{}',true)",
        "jce.save_poll('fedcba9876543210')"};
    for(unsigned i=0;i<3;++i) {
        JSValue value=eval(calls[i]);
        bool failed=JS_IsException(value);
        if (!failed) {
            fprintf(stderr,"SAVE_COPY case=%u produced=%d released=%d allocator_failures=%d\n",i,rec.produced,rec.released,rec.failed_allocations);
            JS_FreeValue(vm->ctx,value);
        }
        TEST_ASSERT_TRUE(failed);clear_exception();
        TEST_ASSERT_TRUE(rec.failed_allocations>0);
        TEST_ASSERT_EQUAL_INT((int)i+1,rec.produced);TEST_ASSERT_EQUAL_INT((int)i+1,rec.released);
        TEST_ASSERT_NULL(rec.owned);TEST_ASSERT_EQUAL_INT(0,rec.bad_release);
    }
    close_vm();TEST_ASSERT_EQUAL_INT(0,rec.allocations);
    h=host();h.save_text_free=NULL;open_vm(&h,sizeof h);
    JSValue value=eval("jce.save_read('session')===null&&jce.save_write('session','{}',false)===null&&jce.save_poll('fedcba9876543210')===null");
    TEST_ASSERT_EQUAL_INT(1,JS_ToBool(vm->ctx,value));JS_FreeValue(vm->ctx,value);
    TEST_ASSERT_EQUAL_INT(3,rec.produced);close_vm();TEST_ASSERT_EQUAL_INT(0,rec.allocations);
}
static void test_save_real_js_nul_refusal_precedes_host_delivery(void)
{
    JceScriptHost h=host();open_vm(&h,sizeof h);
    JSValue value=eval("(()=>{let n=0;for(const f of [()=>jce.save_read('s\\u0000x'),()=>jce.save_write('s','x\\u0000y',false),()=>jce.save_poll('a\\u0000b'),()=>jce.save_cancel('a\\u0000b'),()=>jce.save_release('a\\u0000b')]){try{f()}catch(e){n++}}return n===5})()");
    TEST_ASSERT_EQUAL_INT(1,JS_ToBool(vm->ctx,value));JS_FreeValue(vm->ctx,value);
    TEST_ASSERT_EQUAL_INT(0,rec.produced);TEST_ASSERT_EQUAL_INT(0,rec.calls);TEST_ASSERT_EQUAL_INT(0,rec.cstrings);
    close_vm();TEST_ASSERT_EQUAL_INT(0,rec.allocations);
}
int main(void)
{
    (void)observe_cstring; /* used by preserved pre-length-aware bindings */
    UNITY_BEGIN();
    RUN_TEST(test_save_owned_result_copy_oom_and_missing_releaser);
    RUN_TEST(test_save_real_js_nul_refusal_precedes_host_delivery);

    RUN_TEST(test_real_js_copy_oom_releases_both_owned_results_once);
    RUN_TEST(test_missing_release_short_and_absent_hosts_do_not_produce);
    RUN_TEST(test_empty_large_utf8_and_null_result_semantics);
    RUN_TEST(test_vm_nul_refusal_for_required_and_optional_inputs_before_host);
    RUN_TEST(test_optional_conversion_exception_and_allocator_failure_cleanup_previous_arg);
    RUN_TEST(test_valid_empty_defaults_numeric_and_escaped_text_inputs);
    return UNITY_END();
}
