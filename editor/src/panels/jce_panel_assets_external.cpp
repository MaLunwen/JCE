/* Native drops use the presented window under the OS drop point. ImGui's
 * ordinary JCE_ASSET_PATH payload and internal asset widgets stay independent. */
#include "jce_panel_assets_internal.h"
#include "core/jce_assetdb.h"
#include "core/jce_editor_external_files_ui.h"
#include "core/jce_editor_project.h"
#include "core/jce_editor_scene_route.h"
#include <jce/tools/jce_imgui_internal.h>

namespace {
/* Inspect each selected component. The user-declared absolute external asset
 * root is an allowed anchor; an in-project root is checked from the project. */
bool ordinary_directories(const std::string &anchor, const std::string &directory)
{
    if (jce_fs_host_entry_kind(anchor.c_str()) != JCE_FS_HOST_ENTRY_DIRECTORY) return false;
    if (jce_editor_scene_route::same_absolute(anchor, directory)) return true;
    if (!jce_editor_scene_route::owned_scene(anchor, directory)) return false;
    size_t part = anchor.size();
    while (part < directory.size()) {
        if (directory[part] == '/') ++part;
        const size_t end = directory.find('/', part);
        if (jce_fs_host_entry_kind(directory.substr(0,end).c_str()) != JCE_FS_HOST_ENTRY_DIRECTORY)
            return false;
        if (end == std::string::npos) break;
        part = end;
    }
    return true;
}
JceExternalDropTarget displayed_folder()
{
    JceExternalDropTarget target;
    target.assets = true;
    const JceProject *project = jce_editor_project_get();
    if (!project || !project->project_root || s_assets.project_root_simulated ||
        s_assets.current_path.empty()) return target;
    const std::string root = jce_editor_scene_route::asset_root(
        project->project_root, project->source_assets ? project->source_assets : "assets");
    if (!jce_editor_scene_route::same_absolute(root, s_assets.project_root) ||
        !(jce_editor_scene_route::same_absolute(root, s_assets.current_path) ||
          jce_editor_scene_route::owned_scene(root, s_assets.current_path))) return target;
    const std::string project_path = jce_editor_scene_route::absolute_normalized(project->project_root);
    if ((jce_editor_scene_route::owned_scene(project_path, root) &&
         !ordinary_directories(project_path, root)) ||
        !ordinary_directories(root, s_assets.current_path)) return target;
    target.project = project->project_root;
    target.directory = s_assets.current_path;
    return target;
}
}
JceExternalDropTarget jce_editor_external_target(float x, float y)
{
    if (!ImGui::GetCurrentContext() || ImGui::GetFrameCount() == 0 ||
        (x == 0 && y == 0) || ImGui::GetTopMostPopupModal()) return {};
    const ImVec2 origin = ImGui::GetMainViewport()->Pos;
    const ImVec2 point(origin.x + x, origin.y + y);
    ImGuiWindow *panel = ImGui::FindWindowByName("###assets");
    ImGuiWindow *hit = nullptr;
    ImGui::FindHoveredWindowEx(point, true, &hit, nullptr);
    if (!hit) return {};
    if (!panel || !panel->Active || panel->Hidden ||
        !panel->InnerRect.Contains(point) ||
        (hit != panel && !ImGui::IsWindowChildOf(hit, panel, false, false)))
        return jce_editor_external_scene_target(hit->ID, point.x, point.y);
    return displayed_folder();
}
bool jce_editor_external_target_current(const JceExternalDropTarget &target)
{
    if (target.directory.empty() || target.project.empty()) return false;
    const JceExternalDropTarget current = displayed_folder();
    return jce_editor_scene_route::same_absolute(current.project, target.project) &&
           jce_editor_scene_route::same_absolute(current.directory, target.directory) &&
           jce_fs_host_exists_dir(target.directory.c_str());
}
bool jce_editor_external_browse_folder(const char *path)
{
    if (!set_asset_browser_simulated_root(path)) return false;
    *jce_editor_panel_visible_ptr(JCE_PANEL_ASSETS) = true;
    jce_editor_panel_request_focus("###assets");
    return true;
}
void jce_editor_external_refresh_imports()
{
    request_asset_resource_refresh();
    jce_assetdb_rescan();
}


bool jce_editor_external_owned_asset(const std::string &path)
{
    const JceProject *project = jce_editor_project_get();
    if (!project || !project->project_root) return false;
    const auto project_path = jce_editor_scene_route::absolute_normalized(project->project_root);
    const auto root = jce_editor_scene_route::asset_root(
        project_path, project->source_assets ? project->source_assets : "assets");
    if (!jce_editor_scene_route::owned_scene(root, path)) return false;
    if (jce_editor_scene_route::owned_scene(project_path, root) &&
        !ordinary_directories(project_path, root)) return false;
    return ordinary_directories(root, path.substr(0, path.find_last_of('/'))) &&
           jce_fs_host_entry_kind(path.c_str()) == JCE_FS_HOST_ENTRY_FILE;
}
