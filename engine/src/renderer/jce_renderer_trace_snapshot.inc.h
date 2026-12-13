/* Most recent backend snapshot, not a GPU-completion or all-heap claim.
 * Sample counters at a bounded cadence; no readback, query or allocation. */
void jce_renderer_trace_snapshot(const JceRenderer *r)
{
    if (!r || r->is_fallback || r->headless ||
        !jce_renderer_snapshot_due_at_submission(s_device.frame_index,
            s_device.offscreen_submission_index))
        return;
    /* PERF_LOG independently consumes this existing bounded node. Read its
     * environment flag only after cadence admission, never on every frame. */
    const bool trace_on = jce_trace_enabled();
    const bool perf_on = jce_env_flag_enabled(getenv("JCE_PERF_LOG"));
    if (!trace_on && !perf_on) return;
    if (trace_on)
        jce_bgfx_trace_summary(&s_device.allocation_trace, JCE_BGFX_ALLOC_SUMMARY_SNAPSHOT);
    const bgfx_stats_t *st = bgfx_get_stats();
    if (!st) return;
    const bgfx_caps_t *caps = bgfx_get_caps();
    const JceRendererSnapshot snapshot = {
        .draw_count = st->numDraw,
        .compute_count = st->numCompute,
        .texture_count = st->numTextures,
        .framebuffer_count = st->numFrameBuffers,
        .program_count = st->numPrograms,
        .shader_count = st->numShaders,
        .vertex_buffer_count = st->numVertexBuffers,
        .index_buffer_count = st->numIndexBuffers,
        .transient_vb_used_bytes = st->transientVbUsed,
        .transient_ib_used_bytes = st->transientIbUsed,
        .texture_estimate_bytes = st->textureMemoryUsed,
        .rt_estimate_bytes = st->rtMemoryUsed,
        .adapter_reported_used_bytes = st->gpuMemoryUsed,
        .gpu_timer_frequency = st->gpuTimerFreq,
        .gpu_time_begin = st->gpuTimeBegin,
        .gpu_time_end = st->gpuTimeEnd,
        .encoder_frame_used = st->numEncoders,
        .adapter_reported_vendor_id = caps ? caps->vendorId : 0,
        .adapter_reported_device_id = caps ? caps->deviceId : 0,
        .bgfx_renderer_type = caps ? (uint32_t)caps->rendererType : 0,
        .host_submission_ordinal = s_device.offscreen_submission_index,
        .device_epoch = r->submitted_payload.valid ? r->submitted_payload.context_generation : 0,
        .gpu_frame_num = st->gpuFrameNum,
        .gpu_view_count = st->numViews,
        .gpu_view_data_available = st->numViews == 0 || st->viewStats != NULL,
    };
    if (trace_on)
        jce_renderer_snapshot_emit(s_device.frame_index, &snapshot,
            caps ? &caps->limits.maxEncoders : NULL);
    if (trace_on && st->viewStats) {
        /* numViews bounds this borrowed provider array; no sampled view is
         * silently truncated to the public overlay's smaller view list. */
        for (uint16_t i = 0; i < st->numViews; ++i) {
            const bgfx_view_stats_t *source = &st->viewStats[i];
            const JceRendererViewSnapshot view = {
                .view_id = source->view,
                .gpu_frame_num = source->gpuFrameNum,
                .gpu_time_begin = source->gpuTimeBegin,
                .gpu_time_end = source->gpuTimeEnd,
            };
            jce_renderer_snapshot_emit_view(s_device.frame_index, &snapshot, &view);
        }
    }
    if (perf_on) {
        /* Explicit diagnostic survives DIST; all raw values stay integers.
         * This one line is timing provenance, never a GPU/present fence. */
        jce_log_write(JCE_LOG_LEVEL_INFO, LOG_TAG, __FILE__, __LINE__,
            "gpu-provenance: api_frame=%u submission=%u device_epoch=%llu epoch_available=%u "
            "source_frame=%u begin_ticks=%lld end_ticks=%lld frequency=%lld interval_available=%u "
            "views=%u view_data_available=%u",
            s_device.frame_index, snapshot.host_submission_ordinal,
            (unsigned long long)snapshot.device_epoch,
            jce_renderer_snapshot_epoch_available(snapshot.device_epoch) ? 1u : 0u,
            snapshot.gpu_frame_num, (long long)snapshot.gpu_time_begin,
            (long long)snapshot.gpu_time_end, (long long)snapshot.gpu_timer_frequency,
            jce_renderer_gpu_interval_available(snapshot.gpu_timer_frequency,
                snapshot.gpu_time_begin, snapshot.gpu_time_end) ? 1u : 0u,
            (unsigned)snapshot.gpu_view_count, snapshot.gpu_view_data_available ? 1u : 0u);
        JceRendererViewNames names = jce_renderer_view_names_begin(st->numViews,
            snapshot.host_submission_ordinal, snapshot.gpu_view_data_available);
        if (st->viewStats) for (uint16_t i = 0; i < st->numViews; ++i) {
            const uint16_t index = (uint16_t)(((uint32_t)names.start + i) % st->numViews);
            const bgfx_view_stats_t *view = &st->viewStats[index];
            if (!jce_renderer_view_names_append(&names, view->view, view->gpuFrameNum,
                    view->name, sizeof(view->name))) break;
        }
        jce_renderer_snapshot_log_view_names(s_device.frame_index, &snapshot, &names);
    }
}
