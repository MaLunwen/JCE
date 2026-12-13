#pragma once

#include "jce_editor_external_files_ui.h"
#include <list>
#include <vector>

namespace jce_editor_files {
enum class Kind { missing, project, scene, bundle, catalog, folder, file };
struct Batch {
    std::vector<std::string> paths;
    JceExternalDropTarget target;
};
struct Document {
    Kind kind = Kind::missing;
    std::string path;
};
struct Gesture {
    Batch batch;
    bool collecting = false;
    bool rejected = false;
};
/* Owned by the GUI editor lifecycle. The two SDL gesture streams may overlap
 * (e.g. Finder document-open while a window drag is in flight). */
struct Session {
    std::list<Batch> pending;
    Gesture window_gesture, application_gesture;
    bool overflow = false;
    size_t queued_paths = 0;
    std::string invalid_path;
    Document deferred;
    Batch companions;
    JceSceneDropPoint canvas;
};
Session &session();
}
