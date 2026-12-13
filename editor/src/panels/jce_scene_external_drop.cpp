/* The Scene canvas is smaller than its panel and may be maximized. Retain
 * only the last actual submission's rectangle, window ID and frame stamp. */
#include "jce_scene_external_drop.h"
#include "jce_scene_view_input_policy.h"
#include "core/jce_editor_external_session.h"
#include "core/jce_editor_project.h"
#include "core/jce_editor_project_context.h"
#include "core/jce_editor_state.h"
#include <jce/tools/jce_imgui_internal.h>

namespace {
bool contains(const JceSceneViewOverlayRect &r, float x, float y)
{
    return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
}
}
void jce_editor_external_scene_canvas(float left, float top, float width, float height, bool axis)
{
    jce_editor_files::session().canvas = {ImGui::GetCurrentWindow()->ID, ImGui::GetFrameCount(),
              left, top, width, height, 0, 0, axis};
}
JceExternalDropTarget jce_editor_external_scene_target(unsigned window_id, float x, float y)
{
    const auto &canvas = jce_editor_files::session().canvas;
    if (canvas.window_id != window_id || canvas.frame != ImGui::GetFrameCount() ||
        jce_state_get_play_state() != JCE_PLAY_STOPPED || jce_state_is_scene_loading() ||
        !contains({canvas.left, canvas.top, canvas.left + canvas.width, canvas.top + canvas.height}, x, y))
        return {};
    const auto cube = jce_scene_view_cube_layout(canvas.left, canvas.top, canvas.width, canvas.height);
    const auto axis = jce_scene_view_axis_layout(canvas.left, canvas.top, canvas.width, canvas.height);
    if (contains(cube.bounds, x, y) || (canvas.axis && contains(axis.bounds, x, y))) return {};
    const JceProject *project = jce_editor_project_get();
    if (!project || !project->project_root || !jce_state_get_scene()) return {};
    const char *scene = jce_state_get_current_scene_path();
    JceExternalDropTarget target;
    target.scene_path = scene ? scene : "";
    if (target.scene_path.starts_with("bundle://")) return {};
    target.project = project->project_root;
    target.scene = canvas;
    target.scene.x = x;
    target.scene.y = y;
    return target;
}
bool jce_editor_external_scene_place(const JceExternalDropTarget &target, const std::string &path)
{
    if (!ImGui::GetCurrentContext() || jce_state_get_play_state() != JCE_PLAY_STOPPED ||
        jce_state_is_scene_loading() || !jce_state_get_scene() ||
        !jce_scene_view_supports_drop(path.c_str())) return false;
    const auto &p = target.scene;
    const int frame = ImGui::GetFrameCount();
    // A busy dialog or time-sliced load may have held this request while the
    // canvas or camera changed. Such a stale gesture can only preview a file.
    if (p.frame != jce_editor_files::session().canvas.frame || frame < p.frame || frame - p.frame > 1) return false;
    const auto *project = jce_editor_project_get();
    const char *scene = jce_state_get_current_scene_path();
    if (!project || !jce_editor_project_path_equal(project->project_root, target.project.c_str()) ||
        !jce_editor_project_path_equal(scene, target.scene_path.c_str()) ||
        !jce_editor_external_owned_asset(path)) return false;
    // OS drag modifiers vary by desktop (Alt may mean "link"). Replacement
    // belongs to the internal Alt drag. A native mesh drop always adds.
    return jce_scene_view_apply_drop(path.c_str(), {p.left,p.top}, {p.width,p.height}, {p.x,p.y}, false);
}
