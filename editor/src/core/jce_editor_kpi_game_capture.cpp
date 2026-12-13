#include "core/jce_editor_kpi_game_capture.h"

extern "C" {
#include <jce/os/core/jce_log.h>
#include <jce/os/core/jce_str.h>
#include <jce/os/core/jce_timer.h>
}

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace {

struct GlobalCaptureState {
    JceEditorKpiGameCaptureSchedule schedule;
    uint16_t width = 1280;
    uint16_t height = 720;
    uint32_t rendered_frames = 0;
    uint32_t source_frame = 0;
    uint32_t submit_frame = 0;
    bool active = false;
    bool natural = false;
    bool started = false;
    bool run_closed = false;
};

GlobalCaptureState g_capture;

void end_run(const char *reason)
{
    if (!g_capture.active || g_capture.run_closed)
        return;
    g_capture.run_closed = true;
    jce_log_write(JCE_LOG_LEVEL_INFO, "editor.game_view", __FILE__, __LINE__,
                  "Game View capture schedule ended reason=%s elapsed_seconds=%.9f",
                  reason, g_capture.schedule.elapsed_seconds);
}

void set_error(char *error, size_t error_size, const char *message)
{
    if (!error || error_size == 0)
        return;
    jce_strlcpy(error, message ? message : "invalid capture schedule",
                error_size);
}

} // namespace

bool jce_editor_kpi_game_capture_parse(
    const char *spec, JceEditorKpiGameCaptureSchedule *out,
    char *error, size_t error_size)
{
    return jce_screenshot_schedule_parse(
        spec, out, error, error_size);
}

bool jce_editor_kpi_game_capture_parse_size(
    const char *spec, uint16_t *out_width, uint16_t *out_height)
{
    if (!spec || !spec[0] || !out_width || !out_height)
        return false;
    const char *split = std::strchr(spec, 'x');
    if (!split || split == spec || split[1] == '\0' ||
        std::strchr(split + 1, 'x')) {
        return false;
    }

    errno = 0;
    char *width_end = nullptr;
    const unsigned long width = std::strtoul(spec, &width_end, 10);
    if (errno == ERANGE || width_end != split)
        return false;
    char *height_end = nullptr;
    const unsigned long height = std::strtoul(split + 1, &height_end, 10);
    if (errno == ERANGE || !height_end || *height_end != '\0' ||
        width == 0 || height == 0 || width > UINT16_MAX || height > UINT16_MAX) {
        return false;
    }

    *out_width = static_cast<uint16_t>(width);
    *out_height = static_cast<uint16_t>(height);
    return true;
}

void jce_editor_kpi_game_capture_tick(
    JceEditorKpiGameCaptureSchedule *schedule,
    JceEditorKpiPlayState play_state, double dt_seconds)
{
    jce_screenshot_schedule_tick(
        schedule, static_cast<JceScreenshotClockState>(play_state),
        dt_seconds);
}

const JceEditorKpiGameCaptureEntry *jce_editor_kpi_game_capture_due(
    const JceEditorKpiGameCaptureSchedule *schedule)
{
    return jce_screenshot_schedule_due(schedule);
}

bool jce_editor_kpi_game_capture_mark_submitted(
    JceEditorKpiGameCaptureSchedule *schedule)
{
    return jce_screenshot_schedule_mark_submitted(schedule);
}

void jce_editor_kpi_game_capture_mark_complete(
    JceEditorKpiGameCaptureSchedule *schedule, bool success)
{
    jce_screenshot_schedule_mark_complete(schedule, success);
}

bool jce_editor_kpi_game_capture_finished(
    const JceEditorKpiGameCaptureSchedule *schedule)
{
    return jce_screenshot_schedule_finished(schedule);
}

bool jce_editor_kpi_game_capture_global_configure(
    const char *shots_spec, const char *size_spec,
    char *error, size_t error_size)
{
    g_capture = {};
    g_capture.width = 1280;
    g_capture.height = 720;
    if (!jce_editor_kpi_game_capture_parse(
            shots_spec, &g_capture.schedule, error, error_size)) {
        return false;
    }
    g_capture.natural = size_spec && std::strcmp(size_spec, "natural") == 0;
    if (!g_capture.natural && size_spec && size_spec[0] &&
        !jce_editor_kpi_game_capture_parse_size(
            size_spec, &g_capture.width, &g_capture.height)) {
        set_error(error, error_size,
                  "game capture size must be WIDTHxHEIGHT or natural");
        g_capture = {};
        return false;
    }
    g_capture.active = true;
    return true;
}

void jce_editor_kpi_game_capture_global_disable(void)
{
    end_run("shutdown");
    if (g_capture.active && g_capture.schedule.in_flight) {
        const auto &entry =
            g_capture.schedule.entries[g_capture.schedule.next_index];
        jce_log_write(JCE_LOG_LEVEL_INFO, "editor.game_view", __FILE__, __LINE__,
                      "Game View capture unresolved reason=shutdown "
                      "source_frame=%u submit_frame=%u path=%s",
                      static_cast<unsigned>(g_capture.source_frame),
                      static_cast<unsigned>(g_capture.submit_frame), entry.path);
    }
    g_capture = {};
}

bool jce_editor_kpi_game_capture_global_active(void)
{
    return g_capture.active;
}

bool jce_editor_kpi_game_capture_global_forces_render(void)
{
    return g_capture.active && !g_capture.natural;
}

bool jce_editor_kpi_game_capture_global_in_flight(void)
{
    return g_capture.active && g_capture.schedule.in_flight;
}

bool jce_editor_kpi_game_capture_global_needs_focus(void)
{
    return g_capture.active && !g_capture.natural && !g_capture.run_closed &&
           !g_capture.schedule.failed &&
           !jce_editor_kpi_game_capture_finished(&g_capture.schedule) &&
           g_capture.rendered_frames < 10u;
}

void jce_editor_kpi_game_capture_global_tick(
    JceEditorKpiPlayState play_state, double dt_seconds)
{
    if (!g_capture.active)
        return;
    /* Size policy does not confer ownership of another capture run. Stop
     * cancels unsubmitted requests for every mode, while an accepted readback
     * keeps its identity until the ordinary owner publishes a terminal result. */
    if (play_state == JCE_EDITOR_KPI_PLAY_STOPPED) {
        if (g_capture.started)
            end_run("stopped");
        return;
    }
    if (g_capture.run_closed)
        return;
    if (play_state == JCE_EDITOR_KPI_PLAY_PLAYING)
        g_capture.started = true;
    jce_editor_kpi_game_capture_tick(
        &g_capture.schedule, play_state, dt_seconds);
}

bool jce_editor_kpi_game_capture_global_render_size(
    uint16_t *out_width, uint16_t *out_height)
{
    if (!g_capture.active || g_capture.natural || !out_width || !out_height)
        return false;
    *out_width = g_capture.width;
    *out_height = g_capture.height;
    return true;
}

void jce_editor_kpi_game_capture_global_note_rendered(void)
{
    if (g_capture.active && g_capture.rendered_frames < UINT32_MAX)
        ++g_capture.rendered_frames;
}

const char *jce_editor_kpi_game_capture_global_due_path(void)
{
    const JceEditorKpiGameCaptureEntry *entry =
        g_capture.active && !g_capture.run_closed
            ? jce_editor_kpi_game_capture_due(&g_capture.schedule)
            : nullptr;
    return entry ? entry->path : nullptr;
}

void jce_editor_kpi_game_capture_global_mark_submitted(
    uint32_t source_frame, uint32_t submit_frame)
{
    if (!g_capture.active || g_capture.run_closed)
        return;
    auto &schedule = g_capture.schedule;
    const auto *entry = jce_editor_kpi_game_capture_due(&schedule);
    if (!entry || !jce_editor_kpi_game_capture_mark_submitted(&schedule))
        return;
    g_capture.source_frame = source_frame;
    g_capture.submit_frame = submit_frame;
    const uint64_t counter = jce_time_perf_counter();
    const uint64_t frequency = jce_time_perf_freq();
    jce_log_write(JCE_LOG_LEVEL_INFO, "editor.game_view", __FILE__, __LINE__,
                  "Game View capture admitted source_frame=%u submit_frame=%u "
                  "due_seconds=%.9f admitted_seconds=%.9f "
                  "counter=%llu frequency=%llu path=%s",
                  static_cast<unsigned>(source_frame),
                  static_cast<unsigned>(submit_frame),
                  entry->seconds, schedule.elapsed_seconds,
                  static_cast<unsigned long long>(counter),
                  static_cast<unsigned long long>(frequency), entry->path);
}

void jce_editor_kpi_game_capture_global_mark_complete(bool success)
{
    if (!g_capture.active || !g_capture.schedule.in_flight)
        return;
    const auto &entry = g_capture.schedule.entries[g_capture.schedule.next_index];
    const uint64_t counter = jce_time_perf_counter();
    const uint64_t frequency = jce_time_perf_freq();
    jce_log_write(JCE_LOG_LEVEL_INFO, "editor.game_view", __FILE__, __LINE__,
                  "Game View capture terminal success=%d source_frame=%u "
                  "submit_frame=%u counter=%llu frequency=%llu path=%s",
                  success ? 1 : 0,
                  static_cast<unsigned>(g_capture.source_frame),
                  static_cast<unsigned>(g_capture.submit_frame),
                  static_cast<unsigned long long>(counter),
                  static_cast<unsigned long long>(frequency), entry.path);
    jce_editor_kpi_game_capture_mark_complete(&g_capture.schedule, success);
}
