/* Include after the renderer layout: bounded render-owner observations only. */
#ifndef JCE_SR_MODEL_LOADING_LOG_H
#define JCE_SR_MODEL_LOADING_LOG_H
#include <stdlib.h>

/* Configuration and aggregates belong to the render owner, never workers. */
static void sr_model_loading_configure(JceSceneRenderer *sr)
{
    SrModelLoadingStats *stats = &sr->model_loading_stats;
    if (stats->configured) return;
    const char *candidate = getenv("JCE_DIAG_MODEL_UPLOAD_BUDGET");
    const char *assets = getenv("JCE_KPI_ASSET_LOG");
    const char *collect = getenv("JCE_COLLECT_DBG");
    stats->candidate = candidate && candidate[0] && candidate[0] != '0';
    stats->enabled = (assets && assets[0]) ||
        (collect && collect[0] && collect[0] != '0') || jce_trace_enabled();
    stats->configured = true;
}

/* A bounded table scan every 30 backend CPU rounds (or before retirement).
 * Pending/resident are this cache's CPU ownership, not a complete scene roster,
 * GPU completion, visibility or presentation. Repeated requests are not paths. */
static void sr_model_loading_report(JceSceneRenderer *sr, bool final)
{
    SrModelLoadingStats *stats = &sr->model_loading_stats;
    if (!stats->enabled) return;
    const uint32_t frame = jce_renderer_get_frame_index(sr->renderer);
    if (!final && stats->reported && (uint32_t)(frame - stats->last_report_frame) < 30u)
        return;
    uint32_t resident = 0, pending = 0, failed = 0;
    for (uint32_t i = 0; i < sr->model_cache_capacity; ++i) {
        const SrModelCache *entry = sr->model_cache[i];
        if (!entry) continue;
        if (entry->pending) ++pending;
        else if (entry->failed) ++failed;
        else if (entry->model) ++resident;
    }
    LOG_INFO(LOG_TAG, "model loading schema=1 owner=%p epoch=%llu backend_frame=%u "
        "candidate=%u attempts=%llu admitted=%llu deferred=%llu pending=%u resident=%u "
        "failed=%u handoffs=%llu upload_calls=%llu upload_successes=%llu upload_bytes=%llu "
        "count_complete=%u final=%u cpu_cache=1 soft_ns=%llu soft_bytes=%llu hard_count=%u "
        "budget_frame=%u budget_valid=%u last_handoffs=%u last_bytes=%llu last_ns=%llu budget_saturated=%u soft_overshoot=%u",
        (void *)sr, (unsigned long long)sr->model_cache_generation, (unsigned)frame,
        (unsigned)stats->candidate, (unsigned long long)stats->attempts,
        (unsigned long long)stats->admitted, (unsigned long long)stats->deferred,
        (unsigned)pending, (unsigned)resident, (unsigned)failed,
        (unsigned long long)stats->handoffs, (unsigned long long)stats->upload_calls,
        (unsigned long long)stats->upload_successes, (unsigned long long)stats->upload_bytes,
        (unsigned)!stats->saturated, (unsigned)final,
        stats->candidate ? (unsigned long long)SR_MODEL_UPLOAD_CANDIDATE_NS : 0ull,
        stats->candidate ? (unsigned long long)SR_MODEL_UPLOAD_CANDIDATE_BYTES : 0ull,
        stats->candidate ? (unsigned)SR_MODEL_UPLOAD_CANDIDATE_MAX : (unsigned)SR_MODEL_UPLOADS_PER_FRAME,
        (unsigned)sr->model_upload_frame, (unsigned)sr->model_upload_frame_valid,
        (unsigned)sr->model_upload_budget.handoffs,
        (unsigned long long)sr->model_upload_budget.bytes,
        (unsigned long long)sr->model_upload_budget.elapsed_ns,
        (unsigned)sr->model_upload_budget.saturated,
        (unsigned)(sr->model_upload_budget.bytes > SR_MODEL_UPLOAD_CANDIDATE_BYTES ||
            sr->model_upload_budget.elapsed_ns > SR_MODEL_UPLOAD_CANDIDATE_NS));
    stats->last_report_frame = frame;
    stats->reported = true;
}

#endif
