/* Implementation-only stock host lifetime. Included after default-main globals. */
#ifndef JCE_DEFAULT_STORE_HOST_INC_H
#define JCE_DEFAULT_STORE_HOST_INC_H

#include <jce/application/jce_host_store.h>

static bool default_store_close(uint32_t timeout_ms)
{
    s_default_host.store_ready = false;
    const JceHostStoreStatus status = jce_host_store_try_close(
        &s_default_host.store, JCE_HOST_STORE_DRAIN, timeout_ms);
    if (status == JCE_HOST_STORE_OK && !s_default_host.store) {
        s_default_host.store_status_reported = false;
        return true;
    }
    if (!s_default_host.store_status_reported || s_default_host.store_status != status) {
        LOG_WARN("app", "store retirement pending status=%d; cleanup owner retained", (int)status);
        s_default_host.store_status = status;
        s_default_host.store_status_reported = true;
    }
    return false;
}

static void default_create_runtime(const JceRuntimeDesc *desc,
    const JceServices *services, const JceRuntimeCreateOptions *options)
{
    (void)services;
    if (s_runtime_host.runtime || s_default_host.store) {
        LOG_ERROR("app", "%s", "runtime creation refused: prior host cleanup remains owned");
        return;
    }
    const bool stats_configured = jce_runtime_stats_host_attach_env(&s_runtime_host);
    if (!stats_configured)
        LOG_WARN("app", "%s", "runtime stats configuration unavailable");
    char project_identity[JCE_PROJECT_IDENTITY_CAPACITY] = {0};
    const JceProjectIdentityStatus identity_status = s_engine_pak
        ? jce_runtime_boot_project_identity_load_pak(s_engine_pak,
            project_identity, sizeof project_identity)
        : JCE_PROJECT_IDENTITY_ABSENT;
    s_default_host.store_ready = false;
    /* Descriptor capability is observed from the actual admitted Engine,
     * including app.init. A historical custom void-only descriptor cannot own
     * asynchronous storage that its exit callback is unable to retain. */
    if (identity_status == JCE_PROJECT_IDENTITY_VALID && jce_engine_has_app_prepare_exit()) {
        JceHostStoreConfig config;
        jce_host_store_config_init(&config);
        config.project_id = project_identity;
        config.project_id_size = JCE_PROJECT_IDENTITY_HEX_BYTES;
        const JceHostStoreStatus opened = jce_host_store_open_owned(&config, &s_default_host.store);
        s_default_host.store_ready = opened == JCE_HOST_STORE_OK;
        if (!s_default_host.store_ready)
            LOG_WARN("app", "persistent store unavailable status=%d; ordinary gameplay remains session-only", (int)opened);
    }
    s_runtime_host.runtime = jce_runtime_create_with_store(desc,
        stats_configured ? s_runtime_host.stats : NULL, options, sizeof(*options),
        identity_status, project_identity, identity_status == JCE_PROJECT_IDENTITY_VALID
            ? JCE_PROJECT_IDENTITY_HEX_BYTES : 0u,
        s_default_host.store_ready ? s_default_host.store : NULL);
    if (!s_runtime_host.runtime) {
        LOG_WARN("app", "%s", "jce_runtime_create failed; host cleanup remains explicit");
        (void)default_store_close(25);
        if (!jce_runtime_stats_host_close(&s_runtime_host))
            LOG_WARN("app", "%s", "runtime stats flush failed after create failure");
    }
}

static bool app_prepare_exit(void *ud)
{
    (void)ud;
    if (s_default_host.preparing_exit) return false;
    s_default_host.preparing_exit = true;
    jce_runtime_host_policy_end(&s_default_host.policy);
    if (s_scene_renderer) {
        jce_scene_renderer_set_anim_event_fn(s_scene_renderer, NULL, NULL);
        jce_scene_renderer_set_anim_state_fn(s_scene_renderer, NULL, NULL);
        jce_scene_renderer_set_ground_query_fn(s_scene_renderer, NULL, NULL);
    }
    /* The streamer's real despawn callbacks still borrow Runtime. Its join
     * precedes Runtime on_destroy; both may enqueue final copied save bytes. */
    if (s_world_streamer) {
        jce_world_streamer_destroy(s_world_streamer);
        s_world_streamer = NULL;
    }
    if (s_runtime_host.runtime) {
        jce_runtime_destroy(s_runtime_host.runtime);
        s_runtime_host.runtime = NULL;
    }
    const bool retired = default_store_close(25);
    s_default_host.preparing_exit = false;
    return retired;
}

#endif
