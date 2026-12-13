#ifndef JCE_EDITOR_GAME_UI_DIAG_H
#define JCE_EDITOR_GAME_UI_DIAG_H

#include <climits>
#include <cstdlib>

/* Observation only: explicitly enabled, 64 rows per process, two ImGui frames
 * after a relevant platform edge. No input/focus mutation, worker or file. */
struct JceEditorGameUiDiagState {
    unsigned rows = 0, sequence = 0;
    int pending_until = -1, key = 0;
    int publish_frame = -1, prepare_frame = -1;
};
inline bool jce_editor_game_ui_diag_enabled()
{
    static const bool enabled = [] {
        const char *value = std::getenv("JCE_EDITOR_GAME_UI_DIAG");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    return enabled;
}
inline JceEditorGameUiDiagState &jce_editor_game_ui_diag_state()
{
    static JceEditorGameUiDiagState state;
    return state;
}
inline bool jce_editor_game_ui_diag_event_take(JceEditorGameUiDiagState &state,
    bool enabled, int frame, int key)
{
    if (!enabled || state.rows >= 64) return false;
    ++state.rows; ++state.sequence; state.key = key;
    state.pending_until = frame < 0 ? -1 : (frame > INT_MAX - 2 ? INT_MAX : frame + 2);
    return true;
}
inline bool jce_editor_game_ui_diag_sample_take(JceEditorGameUiDiagState &state,
    bool enabled, bool publish, int frame)
{
    if (!enabled || state.rows >= 64 || frame < 0 || frame > state.pending_until)
        return false;
    int &previous = publish ? state.publish_frame : state.prepare_frame;
    if (previous == frame) return false;
    previous = frame; ++state.rows;
    return true;
}
#endif
