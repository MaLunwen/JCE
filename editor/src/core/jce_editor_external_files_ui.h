#pragma once
#include <string>

/* UI-thread snapshot of the actual drop surface. An asset panel without a
 * writable project destination remains an import target and reports refusal. */
struct JceSceneDropPoint {
    unsigned window_id = 0;
    int frame = -1;
    float left = 0, top = 0, width = 0, height = 0;
    float x = 0, y = 0;
    bool axis = false;
};
struct JceExternalDropTarget {
    bool assets = false;
    std::string project;
    std::string directory;
    std::string scene_path;
    JceSceneDropPoint scene;
};
JceExternalDropTarget jce_editor_external_target(float x, float y);
bool jce_editor_external_target_current(const JceExternalDropTarget &target);
bool jce_editor_external_browse_folder(const char *path);
void jce_editor_external_refresh_imports(void);
bool jce_editor_external_ui_busy(void);
void jce_editor_external_gate(void);
void jce_editor_external_show_content(void);

void jce_editor_external_scene_canvas(float left, float top, float width, float height, bool axis);
JceExternalDropTarget jce_editor_external_scene_target(unsigned window_id, float x, float y);
bool jce_editor_external_scene_place(const JceExternalDropTarget &target, const std::string &path);
bool jce_editor_external_owned_asset(const std::string &path);
