/* Actual Editor Stop/retirement functions, with typed ownership boundaries. */
#include "unity.h"
#include <jce/application/jce_host_store.h>
#include <jce/application/jce_runtime_stats_host.h>
#include <jce/application/jce_runtime_host_policy.inc.h>
#include <jce/renderer/jce_scene_renderer.h>
#include <jce/middleware/audio/jce_audio.h>
#include "jce_editor_play_transaction.h"
#include <cstring>

struct JceRuntime { unsigned marker; };
struct JceHostStore { unsigned marker; };
struct JceAudio { unsigned marker; };
enum JcePlayState { JCE_PLAY_STOPPED, JCE_PLAY_PLAYING, JCE_PLAY_PAUSED };
struct EditorHistorySnapshot { unsigned marker = 0; };
struct JceEditorCpuScope {
    explicit JceEditorCpuScope(const char *) { }
    void result(int) { }
};
using JceEditorOperationScope = JceEditorCpuScope;
enum { JCE_TRACE_TASK_FAILED = 1 };
static struct { JcePlayState play_state; } s;
static struct {
    JceRuntimeStatsHost runtime_stats;
    JceHostStore *store;
    bool store_ready, stop_pending, stop_detached, stop_advancing, constructing, stop_requested;
    bool store_status_reported;
    JceHostStoreStatus store_status;
    unsigned presentation, module;
    JceRuntimeHostPolicy policy;
    struct { bool pending; } viewport;
    float render_dt;
} s_play_host;
static JceRuntime runtime;
static JceHostStore store;
static JceAudio audio;
static JceAudio *s_play_audio;
static EditorHistorySnapshot s_play_snapshot;
static bool s_play_snapshot_valid, s_play_resync_clock;
static unsigned s_active_contacts;
static struct {
    JceHostStoreStatus close_status;
    bool restore_ok, nested;
    unsigned order, streamer_order, runtime_order, close_order, restore_order;
    unsigned runtime_destroys, stream_ends, closes, restores, warnings, toasts, stopped_logs;
    unsigned final_writes, last_timeout;
} probe;

void jce_state_stop(void);
bool jce_editor_play_prepare_exit(uint32_t timeout_ms);
bool jce_editor_play_advance_stop(uint32_t timeout_ms);
static void no_args(void) { }
static void module_end(unsigned &) { }
static void policy_end(JceRuntimeHostPolicy *) { }
static void presentation_restore(unsigned &) { }
static void light_count(int) { }
static void anim_event(JceSceneRenderer *, JceSceneRendererAnimEventFn fn, void *user)
{ TEST_ASSERT_NULL(fn); TEST_ASSERT_NULL(user); }
static void anim_state(JceSceneRenderer *, JceSceneRendererAnimStateFn fn, void *user)
{ TEST_ASSERT_NULL(fn); TEST_ASSERT_NULL(user); }
static void ground(JceSceneRenderer *, JceSceneRendererGroundQueryFn fn, void *user)
{ TEST_ASSERT_NULL(fn); TEST_ASSERT_NULL(user); }
static JceSceneRenderer *renderer(void) { return nullptr; }
static void play_runtime(JceRuntime *value) { TEST_ASSERT_NULL(value); }
static void anim_active(JceSceneRenderer *, bool active) { TEST_ASSERT_FALSE(active); }
static void play_streaming_end(void)
{
    ++probe.stream_ends; probe.streamer_order = ++probe.order;
    TEST_ASSERT_EQUAL_PTR(&runtime, s_play_host.runtime_stats.runtime);
    TEST_ASSERT_EQUAL_PTR(&store, s_play_host.store); ++probe.final_writes;
}
static void runtime_destroy(JceRuntime *value)
{
    TEST_ASSERT_EQUAL_PTR(&runtime, value); ++probe.runtime_destroys;
    probe.runtime_order = ++probe.order;
    TEST_ASSERT_EQUAL_PTR(&store, s_play_host.store); ++probe.final_writes;
    if (probe.nested) {
        jce_state_stop(); TEST_ASSERT_FALSE(jce_editor_play_prepare_exit(0));
        TEST_ASSERT_FALSE(jce_editor_play_advance_stop(0));
    }
}
static bool stats_close(JceRuntimeStatsHost *owner)
{ TEST_ASSERT_NULL(owner->runtime); owner->stats = nullptr; return true; }
static void audio_destroy(JceAudio *value) { TEST_ASSERT_EQUAL_PTR(&audio, value); }
static JceHostStoreStatus store_close(JceHostStore **owner, JceHostStoreCloseMode mode, uint32_t timeout)
{
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_DRAIN, mode);
    TEST_ASSERT_NULL(s_play_host.runtime_stats.runtime);
    if (!*owner) return JCE_HOST_STORE_OK;
    TEST_ASSERT_EQUAL_PTR(&store, *owner); ++probe.closes;
    probe.close_order = ++probe.order; probe.last_timeout = timeout;
    if (probe.close_status == JCE_HOST_STORE_OK) *owner = nullptr;
    return probe.close_status;
}
static bool history_restore_snapshot(const EditorHistorySnapshot &, const char *)
{
    ++probe.restores; probe.restore_order = ++probe.order;
    TEST_ASSERT_NULL(s_play_host.store);
    return probe.restore_ok;
}
static const char *i18n_or(const char *, const char *fallback) { return fallback; }
static void toast(const char *, ...) { ++probe.toasts; }
#define jce_editor_game_view_release_play_input no_args
#define jce_editor_play_prepare_frame_input no_args
#define jce_editor_play_module_end module_end
#define jce_runtime_host_policy_end policy_end
#define jce_scene_renderer_set_anim_event_fn anim_event
#define jce_scene_renderer_set_anim_state_fn anim_state
#define jce_scene_renderer_set_ground_query_fn ground
#define jce_editor_get_scene_renderer renderer
#define jce_editor_game_render_set_play_runtime play_runtime
#define jce_editor_game_render_end_play_camera no_args
#define jce_editor_play_presentation_restore presentation_restore
#define jce_lighting_set_pixel_light_count light_count
#define jce_runtime_destroy runtime_destroy
#define jce_runtime_stats_host_close stats_close
#define jce_audio_destroy audio_destroy
#define jce_host_store_try_close store_close
#define jce_editor_scene_reset_anim_timer no_args
#define jce_scene_renderer_set_anim_sm_active anim_active
#define jce_editor_scene_render_streaming_rebuild no_args
#define jce_editor_i18n_or i18n_or
#define jce_toast_error toast
#define jce_toast_warn toast
#undef LOG_WARN
#undef LOG_ERROR
#undef LOG_INFO
#define LOG_WARN(...) (++probe.warnings)
#define LOG_ERROR(...) (++probe.warnings)
#define LOG_INFO(...) (++probe.stopped_logs)
#include JCE_EDITOR_STOP_OWNER

extern "C" void setUp(void)
{
    std::memset(&s_play_host, 0, sizeof s_play_host);
    std::memset(&probe, 0, sizeof probe);
    s.play_state = JCE_PLAY_PLAYING;
    s_play_host.runtime_stats.runtime = &runtime; s_play_host.store = &store;
    s_play_host.store_ready = true; s_play_audio = &audio;
    s_play_snapshot_valid = true; s_play_snapshot.marker = 7;
    probe.restore_ok = true; probe.close_status = JCE_HOST_STORE_OK;
}
extern "C" void tearDown(void) { }
static void test_stop_final_submissions_precede_drain_and_snapshot_restore(void)
{
    jce_state_stop();
    TEST_ASSERT_EQUAL_UINT(2, probe.final_writes);
    TEST_ASSERT_TRUE(probe.streamer_order < probe.runtime_order);
    TEST_ASSERT_TRUE(probe.runtime_order < probe.close_order);
    TEST_ASSERT_TRUE(probe.close_order < probe.restore_order);
    TEST_ASSERT_FALSE(s_play_snapshot_valid); TEST_ASSERT_FALSE(jce_editor_play_cleanup_pending());
    TEST_ASSERT_EQUAL_INT(JCE_PLAY_STOPPED, s.play_state); TEST_ASSERT_NULL(s_play_host.store);
}
static void test_timeout_advances_without_second_stop_and_no_duplicate_teardown(void)
{
    probe.close_status = JCE_HOST_STORE_TIMED_OUT; jce_state_stop();
    TEST_ASSERT_TRUE(jce_editor_play_cleanup_pending()); TEST_ASSERT_TRUE(s_play_snapshot_valid);
    TEST_ASSERT_EQUAL_INT(JCE_PLAY_PAUSED, s.play_state); TEST_ASSERT_EQUAL_UINT(0, probe.restores);
    unsigned warnings = probe.warnings; TEST_ASSERT_FALSE(jce_editor_play_advance_stop(0));
    TEST_ASSERT_EQUAL_UINT(warnings, probe.warnings); TEST_ASSERT_EQUAL_UINT(1, probe.toasts);
    TEST_ASSERT_EQUAL_UINT(1, probe.runtime_destroys); TEST_ASSERT_EQUAL_UINT(1, probe.stream_ends);
    probe.close_status = JCE_HOST_STORE_OK;
    TEST_ASSERT_TRUE(jce_editor_play_advance_stop(0)); TEST_ASSERT_EQUAL_UINT(0, probe.last_timeout);
    TEST_ASSERT_EQUAL_INT(JCE_PLAY_STOPPED, s.play_state); TEST_ASSERT_FALSE(s_play_snapshot_valid);
}
static void test_uncertain_cleanup_keeps_owner_and_exit_pending(void)
{
    probe.close_status = JCE_HOST_STORE_CLEANUP_REQUIRED;
    TEST_ASSERT_FALSE(jce_editor_play_prepare_exit(25));
    TEST_ASSERT_EQUAL_PTR(&store, s_play_host.store); TEST_ASSERT_TRUE(s_play_snapshot_valid);
    TEST_ASSERT_FALSE(jce_editor_play_prepare_exit(0));
    TEST_ASSERT_EQUAL_UINT(1, probe.runtime_destroys); TEST_ASSERT_EQUAL_UINT(1, probe.toasts);
    TEST_ASSERT_EQUAL_UINT(0, probe.restores); TEST_ASSERT_EQUAL_UINT(0, probe.stopped_logs);
}
static void test_nested_stop_and_exit_cannot_destroy_or_drain_twice(void)
{
    probe.nested = true; jce_state_stop();
    TEST_ASSERT_EQUAL_UINT(1, probe.runtime_destroys); TEST_ASSERT_EQUAL_UINT(1, probe.closes);
    TEST_ASSERT_TRUE(jce_editor_play_prepare_exit(25)); TEST_ASSERT_EQUAL_UINT(1, probe.closes);
}
static void test_constructing_stop_latches_until_constructor_returns(void)
{
    s_play_host.constructing = true; jce_state_stop();
    TEST_ASSERT_TRUE(s_play_host.stop_requested); TEST_ASSERT_FALSE(jce_editor_play_cleanup_pending());
    TEST_ASSERT_FALSE(jce_editor_play_prepare_exit(0)); TEST_ASSERT_EQUAL_UINT(0, probe.runtime_destroys);
    s_play_host.constructing = false; jce_state_stop();
    TEST_ASSERT_FALSE(s_play_host.stop_requested); TEST_ASSERT_EQUAL_INT(JCE_PLAY_STOPPED, s.play_state);
}
static void test_restore_failure_preserves_snapshot_but_not_retired_store(void)
{
    probe.restore_ok = false; jce_state_stop();
    TEST_ASSERT_NULL(s_play_host.store); TEST_ASSERT_TRUE(s_play_snapshot_valid);
    TEST_ASSERT_EQUAL_UINT(0, probe.stopped_logs);
    probe.restore_ok = true; jce_state_stop();
    TEST_ASSERT_FALSE(s_play_snapshot_valid); TEST_ASSERT_EQUAL_UINT(1, probe.runtime_destroys);
}
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_stop_final_submissions_precede_drain_and_snapshot_restore);
    RUN_TEST(test_timeout_advances_without_second_stop_and_no_duplicate_teardown);
    RUN_TEST(test_uncertain_cleanup_keeps_owner_and_exit_pending);
    RUN_TEST(test_nested_stop_and_exit_cannot_destroy_or_drain_twice);
    RUN_TEST(test_constructing_stop_latches_until_constructor_returns);
    RUN_TEST(test_restore_failure_preserves_snapshot_but_not_retired_store);
    return UNITY_END();
}
