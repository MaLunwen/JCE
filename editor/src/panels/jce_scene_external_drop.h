#pragma once
#include <jce/tools/jce_imgui.hpp>

/* One authoring operation for internal and native drops. Takes explicit ImGui
 * screen coordinates and records mutations with the existing history owner. */
bool jce_scene_view_apply_drop(const char *path, ImVec2 origin, ImVec2 size,
                               ImVec2 point, bool replace_mesh);
bool jce_scene_view_supports_drop(const char *path);
