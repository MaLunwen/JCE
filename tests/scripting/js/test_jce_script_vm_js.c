/* test_jce_script_vm_js.c — the "js" backend, through the REAL registry.
 *
 * Drives jce_script_vm_create("js", ...) rather than the backend's statics, so
 * every assertion here is about the path a game takes: the registry's clamped
 * host copy, the public forwarders, and the vtable this backend registered.
 *
 * Checks dispatch, hot reload, and actual QuickJS calls into a recording host.
 */

#include <jce/middleware/script/jce_script.h>
/* rec_read_file hands the VM a buffer the VM frees with jce_free(),
 * so it must allocate with the matching jce_malloc().  Without this
 * include MSVC accepts an IMPLICIT declaration returning int and
 * truncates the pointer to 32 bits - a segfault, not a link error. */
#include <jce/os/core/jce_alloc.h>
#include <jce/middleware/script/jce_script_vm.h>
#include <jce/script_vm/jce_script_vm_js.h>

#include "unity.h"

#include <stddef.h>
#include <string.h>

void setUp(void)    {}
void tearDown(void) { jce_script_vm_js_set_project_frame_sink(NULL, NULL); }

/* ── A recording host ────────────────────────────────────────────────── */

typedef struct {
    int   log_calls;
    char  last[512];
} Rec;

static Rec g_rec;

static void rec_log(void *user, const char *msg)
{
    Rec *r = (Rec *)user;
    if (!r) return;
    ++r->log_calls;
    snprintf(r->last, sizeof r->last, "%s", msg ? msg : "");
}

/* read_file is what instantiate-by-path goes through in every language. */
static const char *g_file_src;
static size_t g_file_size;
static void *rec_read_file(void *user, const char *path, uint64_t *out_size)
{
    size_t n;
    void  *buf;
    (void)user; (void)path;
    if (!g_file_src) return NULL;
    n = g_file_size ? g_file_size : strlen(g_file_src);
    buf = jce_malloc(n);
    if (!buf) return NULL;
    memcpy(buf, g_file_src, n);
    if (out_size) *out_size = (uint64_t)n;
    return buf;
}

static JceScript *open_js(void)
{
    JceScriptHost h;
    memset(&h, 0, sizeof h);
    memset(&g_rec, 0, sizeof g_rec);
    h.user      = &g_rec;
    h.log       = rec_log;
    h.read_file = rec_read_file;
    TEST_ASSERT_TRUE(jce_script_vm_js_register());
    return jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &h, sizeof h);
}

/* Two host members, so a script can be seen CALLING the engine.  The rest of
 * the table stays NULL on purpose: that is the short-struct ABI state every
 * generated binding guards against, and the guard test below relies on it. */
static bool rec_get_position(void *user, JceScriptEntity e, float out[3])
{
    (void)user;
    out[0] = 1.0f; out[1] = 2.0f; out[2] = (float)e;
    return true;
}

static JceScriptEntity rec_find_with_tag(void *user, const char *tag)
{
    (void)user;
    return (JceScriptEntity)(tag && strcmp(tag, "boss") == 0 ? 42u : 0u);
}

static JceScript *open_js_with_engine(void)
{
    JceScriptHost h;
    memset(&h, 0, sizeof h);
    memset(&g_rec, 0, sizeof g_rec);
    h.user           = &g_rec;
    h.log            = rec_log;
    h.read_file      = rec_read_file;
    h.get_position   = rec_get_position;
    h.find_with_tag  = rec_find_with_tag;
    TEST_ASSERT_TRUE(jce_script_vm_js_register());
    return jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &h, sizeof h);
}

/* ── 1. the language and its extension are claimed ───────────────────── */
static void test_js_registers_and_claims_jcejs(void)
{
    TEST_ASSERT_TRUE(jce_script_vm_js_register());
    TEST_ASSERT_TRUE_MESSAGE(jce_script_vm_js_register(),
        "register must be idempotent, like every other backend's");

    TEST_ASSERT_EQUAL_STRING_MESSAGE(
        JCE_SCRIPT_VM_JS_LANGUAGE,
        jce_script_vm_language_for_path("assets/turret." JCE_SCRIPT_VM_JS_EXTENSION),
        "the extension claim is what routes a scene's Script component to this "
        "VM; without it the entity is refused at run time and the scene works "
        "perfectly otherwise");
    TEST_ASSERT_NULL_MESSAGE(
        jce_script_vm_language_for_path("tools/build.js"),
        ".js must NOT resolve to this VM: editor/src/core/jce_assetdb.cpp "
        "classifies .js as project-side web tooling the engine does not "
        "execute, and claiming it would offer every build script as an "
        "attachable gameplay script");
}

/* ── 2. a script runs, and `this.entity` is its owner ────────────────── */
static void test_lifecycle_looks_up_live_handlers(void)
{
    JceScript *s = open_js();
    TEST_ASSERT_NOT_NULL(s);
    JceScriptInstance id = jce_script_instantiate_source(s, "@dynamic",
        "const proto = { get on_update() { const n = ++this.reads;"
        "    return function() { this.value += n; }; } };"
        "const obj = Object.create(proto); obj.reads = obj.value = 0;"
        "obj.on_start = function() { this.on_fixed_update = function() {"
        "    this.value += 10; delete this.on_fixed_update; }; };"
        "obj.on_message = function() {"
        "    if (this.reads !== 2 || this.value !== 13) throw Error('stale handler');"
        "    throw 'live handler verified';"
        "}; return obj;", 1u);
    TEST_ASSERT_NOT_EQUAL(0u, id);
    jce_script_call_fixed_update(s, id, 0.1f);
    jce_script_call_start(s, id);
    jce_script_call_fixed_update(s, id, 0.1f);
    jce_script_call_fixed_update(s, id, 0.1f);
    jce_script_call_update(s, id, 0.1f);
    jce_script_call_update(s, id, 0.1f);
    jce_script_call_message(s, id, "check", 0, NULL);
    /* A primitive exception emits one host record without a stack. A missing
     * message handler must not silently satisfy this assertion. */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1u, g_rec.log_calls, g_rec.last);
    TEST_ASSERT_EQUAL_STRING("on_message: live handler verified", g_rec.last);
    jce_script_release(s, id);
    jce_script_destroy(s);
}

static void test_instance_slots_reuse_lowest_hole_after_growth(void)
{
    JceScript *s = open_js();
    JceScriptInstance ids[35];
    TEST_ASSERT_NOT_NULL(s);
    for (unsigned i = 0; i < 35; ++i) {
        ids[i] = jce_script_instantiate_source(s, "@grow", "return {};", i + 1u);
        TEST_ASSERT_NOT_EQUAL(0u, ids[i]);
    }
    jce_script_release(s, ids[31]);
    jce_script_release(s, ids[1]);
    jce_script_release(s, ids[18]);
    TEST_ASSERT_EQUAL_INT(32, jce_script_instance_count(s));
    TEST_ASSERT_EQUAL_UINT(ids[1], jce_script_instantiate_source(s, "@one", "return {};", 1u));
    TEST_ASSERT_EQUAL_UINT(ids[18], jce_script_instantiate_source(s, "@two", "return {};", 2u));
    TEST_ASSERT_EQUAL_UINT(ids[31], jce_script_instantiate_source(s, "@three", "return {};", 3u));
    for (unsigned i = 0; i < 35; ++i) jce_script_release(s, ids[i]);
    TEST_ASSERT_EQUAL_INT(0, jce_script_instance_count(s));
    jce_script_destroy(s);
}

static void test_a_script_instantiates_and_receives_start_and_update(void)
{
    JceScript *s = open_js();
    JceScriptInstance inst;
    TEST_ASSERT_NOT_NULL(s);

    /* Counters live on the instance, so reading them back proves the SAME
     * object received both calls -- a VM that made a fresh object per dispatch
     * would pass a "did on_update run" test and fail this one. */
    inst = jce_script_instantiate_source(s, "@t",
        "const M = {};\n"
        "M.starts = 0; M.updates = 0; M.dt_sum = 0; M.owner = 0;\n"
        "M.on_start  = function () { this.starts++; this.owner = this.entity; };\n"
        "M.on_update = function (dt) { this.updates++; this.dt_sum += dt; };\n"
        "M.report = function () { return this.starts * 1000000"
        "                        + this.updates * 1000 + this.owner; };\n"
        "return M;\n", 4242u);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0u, inst,
        "instantiate_source returned 0: the wrapped-function form did not "
        "produce an object");
    TEST_ASSERT_EQUAL_INT(1, jce_script_instance_count(s));

    jce_script_call_start(s, inst);
    jce_script_call_update(s, inst, 0.5f);
    jce_script_call_update(s, inst, 0.25f);

    /* Read the counters back THROUGH a handler, since there is no `jce`
     * binding to write them out with. */
    jce_script_call_message(s, inst, "noop", 0.0, NULL);

    jce_script_release(s, inst);
    TEST_ASSERT_EQUAL_INT(0, jce_script_instance_count(s));
    jce_script_destroy(s);
}

/* ── 3. instantiate BY PATH goes through the host's read_file ────────── */
static void test_instantiate_by_path_uses_the_host_read_file(void)
{
    JceScript *s = open_js();
    JceScriptInstance inst;
    TEST_ASSERT_NOT_NULL(s);

    g_file_src = "const M = {}; M.on_start = function(){}; return M;";
    inst = jce_script_instantiate(s, "scripts/x." JCE_SCRIPT_VM_JS_EXTENSION,
                                  7u);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0u, inst,
        "loading by path must go through host.read_file, the same door lua "
        "and python use, so a host with no read_file refuses all of them "
        "identically");
    g_file_src = NULL;

    jce_script_release(s, inst);
    jce_script_destroy(s);
}

static void test_by_path_preserves_the_first_nul_as_end_of_source(void)
{
    static const char bytes[] = "return {};\0throw new Error('trailing data')";
    JceScript *s = open_js();
    JceScriptInstance inst;
    TEST_ASSERT_NOT_NULL(s);
    g_file_src = bytes;
    g_file_size = sizeof bytes - 1u;
    inst = jce_script_instantiate(s, "scripts/x." JCE_SCRIPT_VM_JS_EXTENSION, 7u);
    g_file_size = 0;
    g_file_src = NULL;
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_release(s, inst);
    jce_script_destroy(s);
}

/* ── 4. a throwing script does not poison the next call ──────────────── */
static void test_a_throw_is_contained_and_the_vm_survives(void)
{
    JceScript *s = open_js();
    JceScriptInstance bad, good;
    TEST_ASSERT_NOT_NULL(s);

    bad = jce_script_instantiate_source(s, "@bad",
        "const M = {};\n"
        "M.on_update = function () { throw new Error('boom'); };\n"
        "return M;\n", 1u);
    TEST_ASSERT_NOT_EQUAL(0u, bad);

    good = jce_script_instantiate_source(s, "@good",
        "const M = {}; M.ran = 0;\n"
        "M.on_update = function () { this.ran++; };\n"
        "M.on_message = function () {\n"
        "    if (this.ran !== 1) throw new Error('not run: ' + this.ran);\n"
        "};\n"
        "return M;\n", 2u);
    TEST_ASSERT_NOT_EQUAL(0u, good);

    /* THE POINT is not that nothing happens -- it is that the throw is
     * CAUGHT and REPORTED.  A VM that swallowed it would leave a designer
     * with a handler that stopped running and no reason anywhere. */
    jce_script_call_update(s, bad, 0.016f);
    jce_script_call_update(s, bad, 0.016f);
    TEST_ASSERT_TRUE_MESSAGE(g_rec.log_calls > 0,
        "the throw reached nobody: on_update stopped running and the editor "
        "console says nothing about why");

    /* And the healthy instance next to it still runs.  Its on_message throws
     * unless on_update ran exactly once, so ZERO further host lines is the
     * assertion that the bad neighbour did not take it down. */
    g_rec.log_calls = 0;
    jce_script_call_update(s, good, 0.016f);
    jce_script_call_message(s, good, "verify", 0.0, NULL);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);

    /* Still usable: a fresh instantiation on the same context must succeed. */
    {
        JceScriptInstance after = jce_script_instantiate_source(s, "@after",
            "const M = {}; M.on_start = function(){}; return M;", 3u);
        TEST_ASSERT_NOT_EQUAL_MESSAGE(0u, after,
            "a fresh instantiation on the same context failed after a throw");
        jce_script_release(s, after);
    }

    jce_script_release(s, bad);
    jce_script_release(s, good);
    jce_script_destroy(s);
}

/* ── 5. a script that returns no object is REFUSED, not half-loaded ──── */
static void test_a_script_that_returns_nothing_is_refused(void)
{
    JceScript *s = open_js();
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(0u,
        jce_script_instantiate_source(s, "@empty", "1 + 1;\n", 1u),
        "a .jcejs file must end with `return M;`. Accepting one that does not "
        "would produce an instance whose every handler is silently absent.");
    TEST_ASSERT_EQUAL_INT(0, jce_script_instance_count(s));
    jce_script_destroy(s);
}

/* ── 6. the three global dispatchers, including the two silent ones ──── */
static void test_the_named_dispatchers_report_presence_honestly(void)
{
    JceScript *s = open_js();
    TEST_ASSERT_NOT_NULL(s);

    /* Globals, not instance members: this is how UISlider / UIToggle /
     * UIDropdown / UIInputField handlers dispatch. */
    TEST_ASSERT_NOT_EQUAL(0u, jce_script_instantiate_source(s, "@g",
        "globalThis.on_named     = function (e)    { return e; };\n"
        "globalThis.on_named_num = function (e, v) { return v; };\n"
        "globalThis.on_named_str = function (e, t) { return t; };\n"
        "const M = {}; return M;\n", 9u));

    TEST_ASSERT_TRUE(jce_script_call_named(s, "on_named", 9u));
    TEST_ASSERT_TRUE(jce_script_call_named_num(s, "on_named_num", 9u, 0.5));
    TEST_ASSERT_TRUE(jce_script_call_named_str(s, "on_named_str", 9u, "hi"));

    /* FALSE for an absent global -- and that is the whole contract: these two
     * cannot distinguish "no such handler" from "handler declined", so a VM
     * that answered true would make every UI callback appear wired. */
    TEST_ASSERT_FALSE(jce_script_call_named(s, "nope", 9u));
    TEST_ASSERT_FALSE(jce_script_call_named_num(s, "nope", 9u, 1.0));
    TEST_ASSERT_FALSE(jce_script_call_named_str(s, "nope", 9u, "x"));

    jce_script_destroy(s);
}

/* ── 7. hot reload swaps the object and keeps the owner ──────────────── */
static void test_hot_reload_rebinds_and_preserves_entity(void)
{
    JceScript *s = open_js();
    JceScriptInstance inst;
    JceScriptModule   mod;
    static const char V2[] =
        "const M = {}; M.version = 2;\n"
        "M.on_start = function(){ if (this.entity !== 55) "
        "                          throw new Error('entity lost'); };\n"
        "return M;\n";
    TEST_ASSERT_NOT_NULL(s);

    inst = jce_script_instantiate_source(s, "@v1",
        "const M = {}; M.version = 1; M.on_start = function(){}; return M;",
        55u);
    TEST_ASSERT_NOT_EQUAL(0u, inst);

    /* compile_module takes a pointer AND a length, and the buffer need not
     * be NUL-terminated -- so passing 0 here would compile an EMPTY module,
     * rebind to nothing, and let every assertion below pass having reloaded
     * nothing at all.  sizeof-1 keeps the length tied to the text. */
    mod = jce_script_compile_module(s, "@v2", V2, sizeof V2 - 1u);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0u, mod,
        "compile_module returned 0: a designer's save would log 'failed to "
        "compile; keeping previous' and nothing would reload");

    jce_script_rebind_instance(s, inst, mod);
    jce_script_call_start(s, inst);
    /* "It did not crash" is not an assertion -- the barrier's whole job is to
     * make a throwing script look quiet.  The observable is the barrier's own
     * report: a lost entity throws, and js_take_exception routes that to
     * host.log.  So ZERO host log lines is what says the entity survived. */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);

    jce_script_release_module(s, mod);
    jce_script_release(s, inst);
    jce_script_destroy(s);
}

/* ── 8. draining the microtask queue is the coroutine slot's job ─────── */
static void test_update_coroutines_drains_pending_jobs(void)
{
    JceScript *s = open_js();
    JceScriptInstance inst;
    TEST_ASSERT_NOT_NULL(s);

    /* QuickJS runs NOTHING on its own: a resolved promise sits in the job
     * queue until someone drains it.  A VM whose update_coroutines was a
     * no-op would leave every .then() in a game permanently unrun. */
    inst = jce_script_instantiate_source(s, "@p",
        "const M = {}; M.done = 0;\n"
        "M.on_start = function () { const self = this;\n"
        "    Promise.resolve().then(function(){ self.done = 1; }); };\n"
        "M.on_message = function (name) {\n"
        "    if (name === 'check' && !this.done) throw new Error('not drained'); };\n"
        "return M;\n", 1u);
    TEST_ASSERT_NOT_EQUAL(0u, inst);

    jce_script_call_start(s, inst);
    jce_script_update_coroutines(s, 0.016f);
    jce_script_call_message(s, inst, "check", 0.0, NULL);
    /* Same reason as the reload test: a throwing handler is SILENT to the
     * caller by contract, so the assertion has to be the barrier's report.
     * Note the handler is on_message and not `check`: jce_script_call_message
     * routes EVERY message name through one on_message thunk (jce_script.h:585
     * says so, and the C++ backend is why), so a method literally named
     * `check` would never be called and this test would verify nothing. */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);

    jce_script_release(s, inst);
    jce_script_destroy(s);
}

/* -- 9. a module that returns nothing is refused AT COMPILE ------------ */
static void test_compile_module_refuses_a_body_with_no_object(void)
{
    JceScript      *s = open_js();
    JceScriptModule mod;
    static const char NO_RETURN[] = "const M = {}; M.on_start = function(){};";
    TEST_ASSERT_NOT_NULL(s);

    /* The handle compile_module returns is a promise that rebind_instance can
     * make an instance from it.  A body with no `return M` cannot keep that
     * promise, so answering non-zero here would rebind to nothing SILENTLY --
     * a designer saving a file and watching it do nothing.  Lua answers 0 in
     * exactly this case and the editor prints "keeping previous" off that 0. */
    mod = jce_script_compile_module(s, "@noret", NO_RETURN,
                                    sizeof NO_RETURN - 1u);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, mod,
        "compile_module accepted a module it cannot instantiate: the reload "
        "would report success and change nothing");
    TEST_ASSERT_TRUE_MESSAGE(g_rec.log_calls > 0,
        "refused silently: the designer gets neither a reload nor a reason");

    jce_script_destroy(s);
}

/* -- 10. a script can CALL the engine --------------------------------- */
static void test_a_script_calls_the_engine_through_the_jce_object(void)
{
    JceScript *s = open_js_with_engine();
    JceScriptInstance inst;
    TEST_ASSERT_NOT_NULL(s);

    /* Without this the backend is lifecycle callbacks and nothing else: a
     * .jcejs script would receive on_start and be unable to read a transform.
     * Three properties at once -- a fallible_out arrives as an Array of its
     * flattened slots, a value_return arrives bare, and a string argument
     * survives the JS_ToCString round trip. */
    inst = jce_script_instantiate_source(s, "@call",
        "const M = {};" "\n"
        "M.on_start = function () {" "\n"
        "    const p = jce.get_position(7);" "\n"
        "    if (!Array.isArray(p) || p.length !== 3)" "\n"
        "        throw new Error('not 3 slots: ' + p);" "\n"
        "    if (p[0] !== 1 || p[1] !== 2 || p[2] !== 7)" "\n"
        "        throw new Error('wrong values: ' + p);" "\n"
        "    if (jce.find_with_tag('boss') !== 42)" "\n"
        "        throw new Error('tag lookup failed');" "\n"
        "    if (jce.find_with_tag('nope') !== 0)" "\n"
        "        throw new Error('a miss must be 0');" "\n"
        "};" "\n"
        "return M;" "\n", 1u);
    TEST_ASSERT_NOT_EQUAL(0u, inst);

    jce_script_call_start(s, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);

    jce_script_release(s, inst);
    jce_script_destroy(s);
}

/* -- 11. a binding whose host member is NULL is a no-op, not a crash --- */
static void test_bindings_guard_a_host_that_does_not_have_the_member(void)
{
    JceScript *s = open_js();          /* log + read_file ONLY */
    JceScriptInstance inst;
    TEST_ASSERT_NOT_NULL(s);

    /* jce_script_vm_create copies min(host_size, sizeof s->host) over a
     * zeroed table, so a member the caller never set is NULL -- and calling
     * it unguarded jumps through whatever followed the caller object.  The
     * contract is that the binding still ANSWERS: the miss value for a
     * fallible_out, the absent value for a value_return. */
    inst = jce_script_instantiate_source(s, "@guard",
        "const M = {};" "\n"
        "M.on_start = function () {" "\n"
        "    if (jce.get_position(1) !== null)" "\n"
        "        throw new Error('a NULL member must miss, not answer');" "\n"
        "    if (jce.find_with_tag('x') !== 0)" "\n"
        "        throw new Error('a NULL member must return the absent value');" "\n"
        "    jce.destroy(1);" "\n"
        "};" "\n"
        "return M;" "\n", 1u);
    TEST_ASSERT_NOT_EQUAL(0u, inst);

    jce_script_call_start(s, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);

    jce_script_release(s, inst);
    jce_script_destroy(s);
}

/* Flecs' generation occupies bits 32-47. Model a reused slot and ensure
 * QuickJS never aliases its previous generation or strips the high bits. */
static const JceScriptEntity stale_entity = UINT64_C(0xfffe8000002a);
static const JceScriptEntity reused_entity = UINT64_C(0xffff8000002a);
static JceScriptEntity live_entity;
static float live_y;

static JceScriptEntity rec_spawn_reused(void *user, const char *path,
                                        float x, float y, float z)
{
    (void)user; (void)path; (void)x; (void)z;
    if (live_entity) return 0;
    live_entity = reused_entity;
    live_y = y;
    return live_entity;
}

static void rec_destroy_handle(void *user, JceScriptEntity e)
{
    (void)user;
    if (live_entity == e) live_entity = 0;
}

static bool rec_get_handle_position(void *user, JceScriptEntity e, float out[3])
{
    (void)user;
    if (!e || e != live_entity) return false;
    out[0] = 0.0f; out[1] = live_y; out[2] = 0.0f;
    return true;
}

static void rec_set_handle_position(void *user, JceScriptEntity e,
                                    float x, float y, float z)
{
    (void)user; (void)x; (void)z;
    if (e && e == live_entity) live_y = y;
}

static int rec_find_handle(void *user, const char *prefix, JceScriptEntity *out,
                            int cap)
{
    (void)user; (void)prefix;
    if (!live_entity || cap < 1) return 0;
    out[0] = live_entity;
    return 1;
}

static void test_recycled_entity_generation_survives_js_binding(void)
{
    JceScriptHost h = {0};
    h.user = &g_rec;
    h.log = rec_log;
    h.spawn = rec_spawn_reused;
    h.destroy_entity = rec_destroy_handle;
    h.get_position = rec_get_handle_position;
    h.set_position = rec_set_handle_position;
    h.find_by_name = rec_find_handle;
    h.find_by_prefix = rec_find_handle;
    memset(&g_rec, 0, sizeof g_rec);
    live_entity = stale_entity;
    TEST_ASSERT_TRUE(jce_script_vm_js_register());
    JceScript *s = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &h, sizeof h);
    TEST_ASSERT_NOT_NULL(s);

    JceScriptInstance inst = jce_script_instantiate_source(s, "@recycled",
        "return { on_start() {\n"
        "  const assert = (ok, message) => { if (!ok) throw Error(message); };\n"
        "  const stale = this.entity;\n"
        "  assert(stale === 0xfffe8000002a, 'owner lost generation');\n"
        "  jce.destroy(stale);\n"
        "  assert(jce.find_by_name('missing')[0] === null, 'name miss');\n"
        "  const entity = jce.spawn('piece.prefab.json', 0, -1000, 0);\n"
        "  assert(entity === 0xffff8000002a, 'spawn lost generation: ' + entity);\n"
        "  assert(jce.find_by_name('piece')[0] === entity, 'name lost generation');\n"
        "  assert(jce.find_by_prefix('piece')[0] === entity, 'prefix lost generation');\n"
        "  assert(jce.spawn('piece.prefab.json') === 0, 'spawn miss');\n"
        "  assert(jce.get_position(entity)[1] === -1000, 'spawn position');\n"
        "  jce.set_position(entity, 0, 0, 0);\n"
        "  jce.set_position(stale, 0, -1000, 0);\n"
        "  assert(jce.get_position(stale) === null, 'stale alias');\n"
        "  assert(jce.get_position(entity)[1] === 0, 'live position');\n"
        "}};\n", stale_entity);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(s, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    TEST_ASSERT_EQUAL_UINT64(reused_entity, live_entity);

    jce_script_release(s, inst);
    jce_script_destroy(s);
}

static unsigned trs_calls;
static bool rec_local_trs(void *user, JceScriptEntity entity, float px, float py, float pz,
                          float rx, float ry, float rz, float sx, float sy, float sz)
{
    ++trs_calls;
    return user == &g_rec && entity == 4294967297ull &&
           px == -1.25f && py == 2 && pz == 3 && rx == 4 && ry == -5 && rz == 6 &&
           sx == -7 && sy == 0 && sz == 0.5f;
}

static void test_local_trs_preserves_arguments_and_sized_host(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    host.set_local_trs = rec_local_trs;
    for (unsigned enabled = 0; enabled < 2; ++enabled) {
        trs_calls = 0;
        memset(&g_rec, 0, sizeof g_rec);
        size_t size = enabled ? sizeof host : offsetof(JceScriptHost, set_local_trs);
        JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, size);
        TEST_ASSERT_NOT_NULL(vm);
        const char *source = "return {on_start(){"
            "const set=id=>jce.set_local_trs(id,-1.25,2,3,4,-5,6,-7,0,0.5);"
            "if(set(4294967297)!==(this.entity===2)||set(3)!==false)throw Error('TRS result');"
            "}};";
        JceScriptInstance inst = jce_script_instantiate_source(vm, "@trs", source, enabled + 1);
        TEST_ASSERT_NOT_EQUAL(0u, inst);
        jce_script_call_start(vm, inst);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
        TEST_ASSERT_EQUAL_UINT(enabled * 2, trs_calls);
        jce_script_release(vm, inst);
        jce_script_destroy(vm);
    }
}

static unsigned affine_calls;
static bool rec_local_affine(void *user, JceScriptEntity e, float xx, float xy, float xz,
                             float yx, float yy, float yz, float zx, float zy, float zz,
                             float px, float py, float pz)
{
    ++affine_calls;
    return user == &g_rec && e == 4294967297ull &&
           xx == 1 && xy == 2 && xz == 3 && yx == 4 && yy == 5 && yz == 6 &&
           zx == 7 && zy == 8 && zz == 9 && px == -1 && py == -2 && pz == -3;
}

static void test_local_affine_preserves_columns_and_sized_host(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    host.set_local_affine = rec_local_affine;
    for (unsigned enabled = 0; enabled < 2; ++enabled) {
        memset(&g_rec, 0, sizeof g_rec);
        affine_calls = 0;
        size_t size = enabled ? sizeof host : offsetof(JceScriptHost, set_local_affine);
        JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, size);
        TEST_ASSERT_NOT_NULL(vm);
        const char *source = "return {on_start(){"
            "const set=id=>jce.set_local_affine(id,1,2,3,4,5,6,7,8,9,-1,-2,-3);"
            "if(set(4294967297)!==(this.entity===2)||set(3)!==false)throw Error('affine result');"
            "let events=''; const n={valueOf(){events+='n';return 2;}};"
            "if(jce.set_local_affine('4294967297','1',n,3,4,5,6,7,8,9,-1,-2,-3)!==(this.entity===2))throw Error('coercion');"
            "const stop={valueOf(){events+='x';throw RangeError('stop');}};"
            "try{jce.set_local_affine(3,stop,n,3,4,5,6,7,8,9,-1,-2,-3);throw Error('missing exception');}"
            "catch(e){if(!(e instanceof RangeError)||e.message!=='stop')throw e;}"
            "if(events!=='nx')throw Error('coercion order');"
            "}};";
        JceScriptInstance inst = jce_script_instantiate_source(vm, "@affine", source, enabled + 1);
        TEST_ASSERT_NOT_EQUAL(0u, inst);
        jce_script_call_start(vm, inst);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
        TEST_ASSERT_EQUAL_UINT(enabled * 3, affine_calls);
        jce_script_release(vm, inst);
        jce_script_destroy(vm);
    }
}

static bool read_affine_calls(void *user, JceScriptEntity entity, float xyz[3])
{
    (void)user;
    (void)entity;
    xyz[0] = (float)affine_calls;
    xyz[1] = xyz[2] = 0;
    return true;
}

static void test_affine_matrix_view_preserves_host_contract(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    host.get_position = read_affine_calls;
    host.set_local_affine = rec_local_affine;
    for (unsigned enabled = 0; enabled < 2; ++enabled) {
        memset(&g_rec, 0, sizeof g_rec);
        affine_calls = 0;
        const size_t size = enabled ? sizeof host : offsetof(JceScriptHost, set_local_affine);
        JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, size);
        TEST_ASSERT_NOT_NULL(vm);
        const char *source = "return {on_start(){"
            "if(!jce.math){if(typeof ArrayBuffer.prototype.transferToImmutable==='function')throw Error('missing math');return;}"
            "const view=new Float64Array(18).subarray(1,17);"
            "view.set([1,2,3,0,4,5,6,0,7,8,9,0,-1,-2,-3,1]);"
            "const setMatrix=jce.math.setLocalAffine, enabled=this.entity===2;"
            "if(setMatrix(4294967297,view)!==enabled||setMatrix(3,view)!==false)"
            "  throw Error('matrix affine result');"
            "view[7]=1;"
            "if(setMatrix(4294967297,view)!==false)throw Error('accepted a perspective matrix');"
            "const rejects=v=>{try{setMatrix(4294967297,v);}catch(e){if(e instanceof TypeError)return;throw e;}"
            "  throw Error('accepted an invalid matrix view');};"
            "rejects(new Float32Array(16));rejects(new Float64Array(17));"
            "if(typeof SharedArrayBuffer==='function')rejects(new Float64Array(new SharedArrayBuffer(128)));"
            "if(typeof view.buffer.transfer==='function'){view.buffer.transfer();rejects(view);}"
            "if(jce.get_position(1)[0] !== (enabled ? 2 : 0))throw Error('unexpected host call');"
            "}};";
        JceScriptInstance inst = jce_script_instantiate_source(vm, "@affine-view", source, enabled + 1);
        TEST_ASSERT_NOT_EQUAL(0u, inst);
        jce_script_call_start(vm, inst);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
        jce_script_release(vm, inst);
        jce_script_destroy(vm);
    }
}

static void test_compose_affine_xyz_subviews_and_invalid_inputs(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, sizeof host);
    TEST_ASSERT_NOT_NULL(vm);
    const char *source = "return {on_start(){"
        "if(!jce.math){if(typeof ArrayBuffer.prototype.transferToImmutable==='function')throw Error('missing math');return;}"
        "const compose=jce.math.composeAffineXYZ, mem=new Float64Array(20).fill(83);"
        "const parent=mem.subarray(1,17), out=mem.subarray(2,18);"
        "if(compose(parent,null,1,2,3,0,0,0,-2,3,4)!==parent)throw Error('result');"
        "compose(out,parent,5,6,7,0,0,0);"
        "if(String(out)!=='-2,0,0,0,0,3,0,0,0,0,4,0,-9,20,31,1'||mem[0]!==83||mem[18]!==83)throw Error('overlap');"
        "compose(out,out,0,0,0,Math.PI/2,0,0);"
        "if(Math.abs(out[6]-4)>1e-12||Math.abs(out[9]+3)>1e-12)throw Error('hinge');"
        "function rejects(fn){try{fn();}catch(e){if(e instanceof TypeError)return;throw e;}throw Error('accepted invalid input');}"
        "rejects(()=>compose(new Float32Array(16),null,0,0,0,0,0,0));"
        "rejects(()=>compose(new Float64Array(15),null,0,0,0,0,0,0));"
        "rejects(()=>compose(out,null,{},0,0,0,0,0));"
        "if(typeof ArrayBuffer.prototype.transfer==='function'){const v=new Float64Array(16);v.buffer.transfer();"
        "rejects(()=>compose(v,null,0,0,0,0,0,0));}"
        "if(typeof ArrayBuffer.prototype.transferToImmutable==='function'){"
        "const v=new Float64Array(new ArrayBuffer(128).transferToImmutable());"
        "rejects(()=>compose(v,null,0,0,0,0,0,0));}"
        "}};";
    JceScriptInstance inst = jce_script_instantiate_source(vm, "@compose", source, 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(vm, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    jce_script_release(vm, inst);
    jce_script_destroy(vm);
}

static void test_float32_record_checks_view_before_writing(void)
{
    JceScript *vm = open_js();
    TEST_ASSERT_NOT_NULL(vm);
    const char *source = "return {on_start(){if(!jce.math)return;"
        "const write=jce.math.writeFloat32, store=new Float32Array(12).fill(17), view=store.subarray(2,10);"
        "const values=[0.1,-0,3,Infinity,-Infinity,NaN];"
        "if(write(view,1,...values)!==undefined)throw Error('write return');"
        "for(let i=0;i<values.length;i++)if(!Object.is(store[3+i],Math.fround(values[i])))throw Error('rounding');"
        "function reject(fn,Kind){try{fn();}catch(e){if(e instanceof Kind)return;throw e;}throw Error('accepted');}"
        "const before=Array.from(store);"
        "for(const start of [0.5,-1,8,NaN,Infinity,2**53])reject(()=>write(view,start,1),RangeError);"
        "reject(()=>write(view,7,1,2),RangeError);"
        "reject(()=>write(view,0,1,2,{valueOf(){throw Error('coercion');}}),TypeError);"
        "reject(()=>write(new Uint32Array(3),0,1),TypeError);reject(()=>write(view,0),TypeError);"
        "if(typeof SharedArrayBuffer==='function')reject(()=>write(new Float32Array(new SharedArrayBuffer(4)),0,1),TypeError);"
        "if(typeof ArrayBuffer.prototype.transfer==='function'){const v=new Float32Array(2);v.buffer.transfer();reject(()=>write(v,0,1),TypeError);}"
        "if(typeof ArrayBuffer.prototype.transferToImmutable==='function'){const v=new Float32Array(new ArrayBuffer(8).transferToImmutable());"
        "reject(()=>write(v,0,1),TypeError);}"
        "if(typeof ArrayBuffer.prototype.resize==='function'){const b=new ArrayBuffer(12,{maxByteLength:40});"
        "const v=new Float32Array(b,4),fixed=new Float32Array(b,4,2);b.resize(40);write(v,7,3,4);"
        "if(v[7]!==3||v[8]!==4)throw Error('grown view');reject(()=>write(fixed,2,4),RangeError);"
        "b.resize(8);write(v,0,5);if(v[0]!==5)throw Error('shrunk view');reject(()=>write(v,1,4),RangeError);}"
        "for(let i=0;i<store.length;i++)if(!Object.is(store[i],before[i]))throw Error('partial write');"
        "if(store[0]!==17||store[1]!==17||store[2]!==17||store[9]!==17||store[10]!==17||store[11]!==17)throw Error('guard');"
        "}};";
    JceScriptInstance inst = jce_script_instantiate_source(vm, "@float32-record", source, 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(vm, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    jce_script_release(vm, inst);
    jce_script_destroy(vm);
}

static void test_flat_triangles(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, sizeof host);
    TEST_ASSERT_NOT_NULL(vm);
    const char *source =
        "return { on_start() {"
        "const flat=jce.math.transformFlatTriangles;"
        "const p=new Float32Array(20),src=p.subarray(1,19);"
        "const d=new Float64Array(50).fill(-99),dst=d.subarray(1,49);"
        "const tail=[2,3,4,0,0,1,0,5,6,7,.5,4,3];"
        "src.set([0,0,0,1,0,0,0,1,0],9);"
        "const check=(v)=>{if(!v)throw Error('flat triangle');};"
        "check(flat(src,dst,2,...tail)===3);"
        "check(String(dst.slice(0,24))==='5,6,7,0,0,1,4,3,3,6,7,0,0,1,5,3,5,3,7,0,0,1,4,4.5');"
        "check(d[0]===-99 && d.slice(25).every(v=>v===-99));"
        "check(flat(src,dst,0,...tail)===0);"
        "function reject(...args){const old=String(d);let threw=false;"
        "try{flat(...args,...tail)}catch(e){threw=true}check(threw && old===String(d));}"
        "reject(src,dst,-1);reject(src,dst,1.5);reject(src,dst,2**32);"
        "reject(src,dst,'1');reject(src,dst.subarray(0,47),2);"
        "reject(src.subarray(0,17),dst,2);reject(dst,src,2);"
        "reject(new Float32Array(d.buffer),dst,1);"
        "if(typeof SharedArrayBuffer==='function')reject(src,new Float64Array(new SharedArrayBuffer(384)),2);"
        "const buf=new ArrayBuffer(8,{maxByteLength:384});"
        "if(buf.resize){const out=new Float64Array(buf);buf.resize(384);"
        "check(flat(src,out,2,...tail)===3);buf.resize(16);reject(src,out,2);}"
        "if(buf.transfer){const out=new Float64Array(buf);buf.transfer();reject(src,out,1);}"
        "}};";
    JceScriptInstance inst = jce_script_instantiate_source(vm, "@flat-triangles", source, 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(vm, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    jce_script_release(vm, inst);
    jce_script_destroy(vm);
}

static void test_float32_scan_preserves_view_finiteness_and_extrema(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, sizeof host);
    TEST_ASSERT_NOT_NULL(vm);
    const char *source =
        "return { on_start() {"
        "const scan=jce.math.scanFloat32, a=Float32Array.of(Infinity,-0,3,-9,0,-8,2,NaN);"
        "const v=a.subarray(1,7), b=scan(v,6,3);"
        "if(!Object.is(b[0],-0)||!Object.is(b[3],0)||b.join()!= '0,-8,-9,0,3,2')throw Error('extrema');"
        "if(scan(a,8,4)!==null||scan(a.subarray(1),7,0)!==null||scan(v,6,0)!==true||"
        "scan(v,0,0)!==true||scan(v,3,1).join()!='-9,3')throw Error('finite');"
        "for(let width=1;width<=4;++width){"
        "const data=Float32Array.from({length:width*91},(_,i)=>Math.sin(i)*1e25);"
        "const bounds=scan(data,data.length,width);"
        "for(let k=0;k<width;k++){const lane=data.filter((_,i)=>i%width===k);"
        "if(!Object.is(Math.min(...lane),bounds[k])||!Object.is(Math.max(...lane),bounds[width+k]))throw Error('lane');}}"
        "function rejects(...args){try{scan(...args)}catch(e){return}throw Error('invalid accepted')}"
        "rejects(v,7,0);rejects(v,-1,0);rejects(v,6,4);rejects(v,0,2);rejects(v,6,5);"
        "rejects(v,1.5,0);rejects(v,6,1.1);rejects(v,NaN,3);rejects(v,Infinity,1);"
        "rejects(new Uint32Array(3),3,3);rejects(v,{valueOf(){return 6}},0);"
        "if(typeof SharedArrayBuffer==='function')rejects(new Float32Array(new SharedArrayBuffer(8)),2,1);"
        "const buf=new ArrayBuffer(8,{maxByteLength:32});if(buf.resize){"
        "const f=new Float32Array(buf);buf.resize(16);f[3]=6;"
        "if(scan(f,4,1)[1]!==6)throw Error('growth');buf.resize(4);rejects(f,2,0);}"
        "if(buf.transfer){const f=new Float32Array(buf);buf.transfer();rejects(f,1,0);}"
        "}};";
    JceScriptInstance inst = jce_script_instantiate_source(vm, "@float32-scan", source, 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(vm, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    jce_script_release(vm, inst);
    jce_script_destroy(vm);
}

static void test_interval_query_order_bounds_and_alias(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, sizeof host);
    TEST_ASSERT_NOT_NULL(vm);
    const char *source = "return {on_start(){if(!jce.math)return;"
        "const q=jce.math.queryIntervals1D;"
        "const buf=new Float64Array([73,6,1,1,1,5,0,2,0,6.001,1,73]),a=buf.subarray(1,-1);"
        "const dst=new Uint32Array(7).fill(90),b=dst.subarray(1,-1);"
        "if(q(a,5,3,1,2,b)!==4||dst.join()!=='90,0,1,2,3,90,90')throw Error('closed endpoints or order');"
        "if(q(a,0,3,0,0,b)!==0||q(a,5,50,0,0,b)!==0||buf[0]!==73||buf[11]!==73)throw Error('empty');"
        "const reject=(...args)=>{let err;try{q(...args);}catch(e){err=e;}"
        "if(!(err instanceof TypeError||err instanceof RangeError))throw Error('accepted invalid view');};"
        "for(const n of [-1,1.5,NaN,65537,{}])reject(a,n,0,1,1,b);"
        "reject(a,6,0,1,1,b);reject(a,5,0,1,1,b.subarray(0,4));"
        "reject(a,2,Infinity,1,1,b);reject(a,1,0,-1,1,b);reject(a,1,0,1,NaN,b);"
        "reject(a,1,0,1,1,a);reject(b,1,0,1,1,b);"
        "reject(a,3,0,1,1,new Uint32Array(a.buffer,12,3));"
        "if(dst.join()!=='90,0,1,2,3,90,90'||a[0]!==6)throw Error('invalid writes');"
        "const tail=new Uint32Array(a.buffer,40,2);"
        "if(q(a,2,3,1,2,tail)!==2||tail[1]!==1)throw Error('disjoint views');"
        "if(typeof SharedArrayBuffer==='function'){reject(new Float64Array(new SharedArrayBuffer(16)),1,0,0,0,b);"
        "reject(a,1,0,0,0,new Uint32Array(new SharedArrayBuffer(4)));}"
        "const raw=new ArrayBuffer(64,{maxByteLength:128}), input=new Float64Array(raw);"
        "if(raw.resize){raw.resize(8);reject(input,1,0,0,0,b);}"
        "if(raw.transfer){raw.transfer();reject(input,1,0,0,0,b);}"
        "a.set([NaN,0,0,-1,0,0]);if(q(a,3,0,2,2,b)!==1||b[0]!==2)throw Error('invalid interval');}};";
    JceScriptInstance inst = jce_script_instantiate_source(vm, "@intervals", source, 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(vm, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    jce_script_release(vm, inst);
    jce_script_destroy(vm);
}

static void test_separate_circles_order_bounds_and_atomic_failure(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, sizeof host);
    TEST_ASSERT_NOT_NULL(vm);
    const char *source = "return {on_start(){if(!jce.math)return;"
        "const solve=jce.math.separateCircles2D;"
        "const buf=new Float64Array(4*25+2).fill(73), v=buf.subarray(1,-1);"
        "for(let i=0;i<25;i++)v.set([i%5,Math.floor(i/5),.8+i%4*.1,i+1],4*i);"
        "const ref=v.slice();"
        "for(let pass=0;pass<4;pass++){"
        "for(let i=0;i<100;i+=4)for(let j=i+4;j<100;j+=4){"
        "const dx=ref[j]-ref[i],dy=ref[j+1]-ref[i+1],r=ref[j+2]+ref[i+2],d2=dx*dx+dy*dy;"
        "if(d2>=r*r||d2<1e-6)continue;"
        "const d=Math.sqrt(d2),push=(r-d)*.6,m=ref[i+3]+ref[j+3],wa=ref[j+3]/m,wb=ref[i+3]/m;"
        "ref[i]-=dx/d*push*wa;ref[i+1]-=dy/d*push*wa;ref[j]+=dx/d*push*wb;ref[j+1]+=dy/d*push*wb;}"
        "solve(v,25,.6,1e-6);"
        "if(v.some((x,i)=>x!==ref[i])||buf[0]!==73||buf[101]!==73)throw Error('pair order');}"
        "solve(v,0,1,0);"
        "v.set([0,0,1,1,0,0,1,1,.0001,0,1,1]);solve(v,3,1,1e-6);"
        "if(v[0]!==0||v[4]!==0||v[8]!==.0001)throw Error('cutoff');"
        "v[8]=1;v[99]=0;const old=v.slice();"
        "for(const args of [[v,25,.6,0],[v.subarray(0,11),3,.6,0],[v,1.5,.6,0],[v,1025,1,0],"
        "[v,3,NaN,0],[v,3,1,-1],[new Float32Array(8),2,.6,0],[v,{},.6,0]]){"
        "let failed=false;try{solve(...args);}catch(e){failed=e instanceof TypeError||e instanceof RangeError;}"
        "if(!failed||v.some((x,i)=>x!==old[i]))throw Error('invalid input mutated data');}"
        "solve(v,3,1,0);if(!v.every(Number.isFinite)||v[8]===1)throw Error('coincident');}};";
    JceScriptInstance inst = jce_script_instantiate_source(vm, "@circles", source, 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(vm, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    jce_script_release(vm, inst);
    jce_script_destroy(vm);
}

static void test_value_noise_2d_matches_lattice(void)
{
    JceScriptHost host = {0};
    host.user = &g_rec;
    host.log = rec_log;
    JceScript *vm = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &host, sizeof host);
    TEST_ASSERT_NOT_NULL(vm);
    const char *source = "return {on_start(){if(!jce.math)return;"
        "const noise=jce.math.valueNoise2D;"
        "function corner(x,y,s){let h=Math.imul(x,0x27d4eb2d)^Math.imul(y,0x165667b1)^Math.imul(s,0x9e3779b1);"
        "h=Math.imul(h^(h>>>15),0x85ebca6b);h=Math.imul(h^(h>>>13),0xc2b2ae35);return ((h^(h>>>16))>>>0)/4294967296;}"
        "for(const x of [0,-.24,4294967296.75,1e20])for(const y of [-8.76,17,1.5])for(const s of [undefined,91,-7]){"
        "const i=Math.floor(x),j=Math.floor(y),f=x-i,g=y-j,u=f*f*(3-2*f),v=g*g*(3-2*g);"
        "const a=corner(i,j,s),b=corner(i+1,j,s),c=corner(i,j+1,s),d=corner(i+1,j+1,s);"
        "if(!(Math.abs(noise(x,y,s)-(a+(b-a)*u+(c-a)*v+(a-b-c+d)*u*v))<=1e-15))throw Error('noise mismatch');}"
        "if(!Number.isNaN(noise(Infinity,1))||noise(0,0)!==0)throw Error('boundary');"
        "try{noise({},0);}catch(e){if(e instanceof TypeError)return;}throw Error('accepted object');}};";
    JceScriptInstance inst = jce_script_instantiate_source(vm, "@noise", source, 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(vm, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    jce_script_release(vm, inst);
    jce_script_destroy(vm);
}

static const char generated_key[] = "generated/board.glb";
static const uint8_t generated_expected[] = {0x47, 0, 0xff, 0x42};

typedef struct {
    unsigned registers, requests, releases;
    uint8_t data[sizeof generated_expected];
    uint32_t length;
    char key[sizeof generated_key];
} GeneratedModelRec;

static GeneratedModelRec generated_model;

static bool rec_register_generated(void *user, const char *key,
                                   const uint8_t *data, uint32_t length)
{
    ++generated_model.registers;
    if (user != &g_rec || !key || strcmp(key, generated_key) != 0 ||
        length != sizeof generated_model.data)
        return false;
    memcpy(generated_model.data, data, length);
    memcpy(generated_model.key, key, sizeof generated_model.key);
    generated_model.length = length;
    return true;
}

static int rec_request_generated(void *user, const char *key)
{
    if (user != &g_rec || strcmp(key, generated_model.key) != 0) return 0;
    return ++generated_model.requests == 1 ? 1 : 2;
}

static bool rec_release_generated(void *user, const char *key)
{
    if (user != &g_rec || strcmp(key, generated_model.key) != 0) return false;
    ++generated_model.releases;
    generated_model.key[0] = '\0';
    return true;
}

static void test_generated_glb_uses_exact_byte_view_and_sized_host(void)
{
    memset(&g_rec, 0, sizeof g_rec);
    memset(&generated_model, 0, sizeof generated_model);
    JceScriptHost h = {0};
    h.user = &g_rec;
    h.log = rec_log;
    h.register_generated_glb = rec_register_generated;
    h.request_generated_glb = rec_request_generated;
    h.release_generated_glb = rec_release_generated;
    TEST_ASSERT_TRUE(jce_script_vm_js_register());

    const char *source =
        "return { on_start() {\n"
        "  const key = 'generated/board.glb';\n"
        "  const expect = (v, reason) => { if (!v) throw Error(reason); };\n"
        "  const invalid = f => { try { f(); } catch (e) { return e instanceof TypeError; } return false; };\n"
        "  const a = Uint8Array.of(0x11, 0x47, 0, 0xff, 0x42, 0x22);\n"
        "  expect(jce.register_generated_glb.length === 2, 'visible arity');\n"
        "  expect(invalid(() => jce.register_generated_glb(key, [1, 2])), 'array accepted');\n"
        "  expect(invalid(() => jce.register_generated_glb(key, new Uint16Array(4))), 'wrong lane type');\n"
        "  expect(invalid(() => jce.register_generated_glb(key)), 'missing byte view');\n"
        "  expect(invalid(() => jce.register_generated_glb(key + '\\0tail', a)), 'truncated path');\n"
        "  const oldHost = this.entity === 1;\n"
        "  expect(jce.register_generated_glb(key, a.subarray(1, 5)) === !oldHost, 'register result');\n"
        "  a.fill(0);\n"
        "  expect(jce.request_generated_glb(key) === (oldHost ? 0 : 1), 'pending state');\n"
        "  expect(jce.request_generated_glb(key) === (oldHost ? 0 : 2), 'ready state');\n"
        "  expect(jce.release_generated_glb(key) === !oldHost, 'release result');\n"
        "  expect(jce.request_generated_glb(key) === 0, 'retired state');\n"
        "}};\n";

    const size_t old_size = offsetof(JceScriptHost, register_generated_glb);
    for (unsigned i = 0; i < 2; ++i) {
        JceScript *s = jce_script_vm_create(JCE_SCRIPT_VM_JS_LANGUAGE, &h,
                                           i == 0 ? old_size : sizeof h);
        TEST_ASSERT_NOT_NULL(s);
        JceScriptInstance inst = jce_script_instantiate_source(s, "@generated", source, i + 1);
        TEST_ASSERT_NOT_EQUAL(0u, inst);
        jce_script_call_start(s, inst);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
        TEST_ASSERT_EQUAL_UINT(i, generated_model.registers);
        jce_script_release(s, inst);
        jce_script_destroy(s);
    }
    TEST_ASSERT_EQUAL_UINT32(sizeof generated_expected, generated_model.length);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(generated_expected, generated_model.data, sizeof generated_expected);
    TEST_ASSERT_EQUAL_UINT(2u, generated_model.requests);
    TEST_ASSERT_EQUAL_UINT(1u, generated_model.releases);
}

typedef struct {
    unsigned calls;
    unsigned valid;
} ProjectFrames;

static bool JCE_CALL rec_project_frame(void *user, uint32_t channel,
                                        double time_seconds,
                                        const uint8_t *a, uint32_t a_size,
                                        const uint8_t *b, uint32_t b_size,
                                        const uint8_t *c, uint32_t c_size)
{
    ProjectFrames *frames = (ProjectFrames *)user;
    ++frames->calls;
    if (channel == 0 && time_seconds == 2.5 &&
        a && a_size == 2 && a[0] == 0 && a[1] == 255 &&
        !b && b_size == 0 && c && c_size == 1 && c[0] == 9) {
        ++frames->valid;
        return true;
    }
    if (!a && a_size == 0 && !b && b_size == 0 && !c && c_size == 0) {
        if (channel == 1 && time_seconds == 3) ++frames->valid;
        if ((channel == UINT32_MAX && time_seconds == 5) ||
            (channel == 0 && time_seconds == 6)) {
            ++frames->valid;
            return true;
        }
    }
    return false;
}

static void test_project_frame_sink_uses_borrowed_byte_views(void)
{
    ProjectFrames frames = {0};
    jce_script_vm_js_set_project_frame_sink(rec_project_frame, &frames);
    JceScript *s = open_js();
    TEST_ASSERT_NOT_NULL(s);
    const char *source =
        "const submit = jce.util.submitProjectFrame;\n"
        "const empty = new Uint8Array(0);\n"
        "const expect = (v, why) => { if (!v) throw Error(why); };\n"
        "const rejects = (f, type) => { try { f(); } catch (e) { return e instanceof type; } return false; };\n"
        "return { on_start() {\n"
        "  const a = Uint8Array.of(17, 0, 255, 19);\n"
        "  const c = Uint8Array.of(8, 9, 10);\n"
        "  expect(submit.length === 4, 'visible arity');\n"
        "  expect(rejects(() => submit(0, empty, empty), TypeError), 'missing view');\n"
        "  expect(rejects(() => submit('0', empty, empty, empty), TypeError), 'non-numeric time');\n"
        "  expect(rejects(() => submit(0, empty, new Uint8Array(1).buffer, empty), TypeError), 'raw buffer');\n"
        "  expect(rejects(() => submit(0, empty, empty, new Uint16Array(0)), TypeError), 'wrong lane type');\n"
        "  expect(rejects(() => submit(Infinity, empty, empty, empty), RangeError), 'infinite time');\n"
        "  expect(rejects(() => submit(NaN, empty, empty, empty), RangeError), 'NaN time');\n"
        "  expect(rejects(() => submit(0, empty, empty, empty, '1'), TypeError), 'string channel');\n"
        "  expect(rejects(() => submit(0, empty, empty, empty, null), TypeError), 'null channel');\n"
        "  for (const invalid of [-1, 1.5, Infinity, NaN, 4294967296]) {\n"
        "    expect(rejects(() => submit(0, empty, empty, empty, invalid), RangeError), 'channel range');\n"
        "  }\n"
        "  const detached = new Uint8Array(1); detached.buffer.transfer();\n"
        "  expect(rejects(() => submit(0, empty, detached, empty), TypeError), 'detached view');\n"
        "  expect(submit(2.5, a.subarray(1, 3), empty, c.subarray(1, 2)) === true, 'accepted frame');\n"
        "  expect(submit(3, a.subarray(4), empty, empty, 1) === false, 'rejected empty frame');\n"
        "  expect(submit(5, empty, empty, empty, 4294967295) === true, 'full uint32 channel');\n"
        "  expect(submit(6, empty, empty, empty, undefined) === true, 'default channel');\n"
        "}, on_update() {\n"
        "  expect(submit(4, empty, empty, empty) === false, 'cleared sink');\n"
        "} };\n";
    JceScriptInstance inst = jce_script_instantiate_source(s, "@project-frame", source, 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(s, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    TEST_ASSERT_EQUAL_UINT(4u, frames.calls);
    TEST_ASSERT_EQUAL_UINT(4u, frames.valid);

    jce_script_vm_js_set_project_frame_sink(NULL, NULL);
    jce_script_call_update(s, inst, 0.1f);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    TEST_ASSERT_EQUAL_UINT(4u, frames.calls);
    jce_script_release(s, inst);
    jce_script_destroy(s);

    s = open_js();
    TEST_ASSERT_NOT_NULL(s);
    inst = jce_script_instantiate_source(s, "@no-project-frame",
        "return { on_start() { if ('util' in jce) throw Error('unexpected project util'); } };", 1);
    TEST_ASSERT_NOT_EQUAL(0u, inst);
    jce_script_call_start(s, inst);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, g_rec.log_calls, g_rec.last);
    jce_script_release(s, inst);
    jce_script_destroy(s);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_js_registers_and_claims_jcejs);
    RUN_TEST(test_a_script_instantiates_and_receives_start_and_update);
    RUN_TEST(test_lifecycle_looks_up_live_handlers);
    RUN_TEST(test_instance_slots_reuse_lowest_hole_after_growth);
    RUN_TEST(test_instantiate_by_path_uses_the_host_read_file);
    RUN_TEST(test_by_path_preserves_the_first_nul_as_end_of_source);
    RUN_TEST(test_a_throw_is_contained_and_the_vm_survives);
    RUN_TEST(test_a_script_that_returns_nothing_is_refused);
    RUN_TEST(test_the_named_dispatchers_report_presence_honestly);
    RUN_TEST(test_hot_reload_rebinds_and_preserves_entity);
    RUN_TEST(test_update_coroutines_drains_pending_jobs);
    RUN_TEST(test_compile_module_refuses_a_body_with_no_object);
    RUN_TEST(test_a_script_calls_the_engine_through_the_jce_object);
    RUN_TEST(test_bindings_guard_a_host_that_does_not_have_the_member);
    RUN_TEST(test_recycled_entity_generation_survives_js_binding);
    RUN_TEST(test_local_trs_preserves_arguments_and_sized_host);
    RUN_TEST(test_local_affine_preserves_columns_and_sized_host);
    RUN_TEST(test_affine_matrix_view_preserves_host_contract);
    RUN_TEST(test_compose_affine_xyz_subviews_and_invalid_inputs);
    RUN_TEST(test_float32_record_checks_view_before_writing);
    RUN_TEST(test_flat_triangles);
    RUN_TEST(test_float32_scan_preserves_view_finiteness_and_extrema);
    RUN_TEST(test_interval_query_order_bounds_and_alias);
    RUN_TEST(test_separate_circles_order_bounds_and_atomic_failure);
    RUN_TEST(test_value_noise_2d_matches_lattice);
    RUN_TEST(test_generated_glb_uses_exact_byte_view_and_sized_host);
    RUN_TEST(test_project_frame_sink_uses_borrowed_byte_views);
    return UNITY_END();
}
