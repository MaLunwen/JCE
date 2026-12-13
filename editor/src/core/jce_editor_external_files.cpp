/* Desktop document opens and native file-drop batches. No platform payload or
 * GUI object is retained, and all scene/project replacement uses the UI gate. */
#include "jce_editor_external_files.h"
#include "jce_editor_external_session.h"
#include "jce_editor_i18n.h"
#include "jce_editor_project_context.h"
#include "jce_editor_scene_route.h"
#include "jce_editor_state.h"
#include "jce_editor_toast.h"
#include "dialogs/jce_editor_dialogs.h"
#include "ui/jce_editor_layout.h"
#include "ui/jce_editor_panels.h"
#include "viewers/jce_file_viewer.h"
#include <jce/application/jce_project.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/platform/jce_window.h>
#include <algorithm>
#include <vector>

namespace {
constexpr size_t max_paths = jce_editor_external_max_paths;
constexpr size_t path_capacity = jce_editor_external_path_capacity; // Existing scene, viewer and project owners.

void error(const char *format, const char *path)
{
    jce_toast_error(format, path);
    jce_editor_console_log_level(JCE_CONSOLE_ERROR, format, path);
}
void opened(const char *action, const std::string &path)
{
    jce_editor_console_log("external file: action=%s path='%s'", action, path.c_str());
    jce_editor_external_show_content();
}
bool add(jce_editor_files::Batch &batch, const char *path)
{
    auto &state = jce_editor_files::session();
    if (!path || !*path) return false;
    if (std::strlen(path) >= path_capacity) {
        size_t end = path_capacity - 1;
        while (end && (static_cast<unsigned char>(path[end]) & 0xc0u) == 0x80u) --end;
        state.invalid_path.assign(path, end);
        state.invalid_path += "...";
        return false;
    }
#if !JCE_PLATFORM_WINDOWS
    // A literal backslash is a legal POSIX filename character. The document
    // owners treat it as a separator, so never open a different local entry.
    if (std::strchr(path, '\\')) { state.invalid_path = path; return false; }
#endif
    char absolute[path_capacity], joined[path_capacity];
    if (!jce_path_is_absolute(path)) {
        char cwd[path_capacity];
        if (!jce_fs_host_get_current_dir(cwd, sizeof(cwd)) ||
            !jce_path_join(joined, sizeof(joined), cwd, path)) {
            state.invalid_path = path;
            return false;
        }
        path = joined;
    }
    /* Several downstream document owners currently collapse a UNC prefix.
     * Refuse it before any IO instead of converting a share to a local path. */
    const bool share = (path[0] == '/' || path[0] == '\\') &&
                       (path[1] == '/' || path[1] == '\\');
    if (share || !jce_path_normalize(absolute, sizeof(absolute), path)) {
        state.invalid_path = path;
        return false;
    }
    if (std::find(batch.paths.begin(), batch.paths.end(), absolute) != batch.paths.end())
        return true;
    if (state.queued_paths + batch.paths.size() >= max_paths) {
        state.overflow = true;
        return false;
    }
    batch.paths.emplace_back(absolute);
    return true;
}
JceExternalDropTarget drop_target(const JceEvent &event, const JceWindow *window)
{
    float x, y;
    if (!event.drop.window_id || !jce_window_point_to_pixels(
            window, event.drop.x, event.drop.y, &x, &y)) return {};
    return jce_editor_external_target(x, y);
}
bool queue(jce_editor_files::Batch &&batch)
{
    auto &state = jce_editor_files::session();
    if (batch.paths.empty()) return false;
    if (state.queued_paths + batch.paths.size() > max_paths) {
        state.overflow = true;
        return false;
    }
    state.queued_paths += batch.paths.size();
    state.pending.push_back(std::move(batch));
    return true;
}
jce_editor_files::Kind project_directory_kind(const std::string &root)
{
    const auto manifest = jce_fs_host_entry_kind((root + "/" JCE_PROJECT_FILENAME).c_str());
    if (manifest == JCE_FS_HOST_ENTRY_FILE) return jce_editor_files::Kind::project;
    if (manifest != JCE_FS_HOST_ENTRY_MISSING) return jce_editor_files::Kind::missing;
    return jce_fs_host_entry_kind((root + "/project.jce").c_str()) == JCE_FS_HOST_ENTRY_FILE
        ? jce_editor_files::Kind::project : jce_editor_files::Kind::folder;
}
jce_editor_files::Kind classify(const std::string &path)
{
    const auto entry = jce_fs_host_entry_kind(path.c_str());
    if (entry == JCE_FS_HOST_ENTRY_DIRECTORY) return project_directory_kind(path);
    if (entry != JCE_FS_HOST_ENTRY_FILE) return jce_editor_files::Kind::missing;
    std::string name = path.substr(path.find_last_of('/') + 1);
    if (jce_editor_project_path_equal(name.c_str(), JCE_PROJECT_FILENAME) ||
        jce_editor_project_path_equal(name.c_str(), "project.jce")) return jce_editor_files::Kind::project;
    const bool catalog_name = jce_editor_project_path_equal(name.c_str(), "bundle_catalog.json");
    for (char &c : name) c = jce_editor_scene_route::fold_ascii(c);
    if (name.ends_with(".scene") || name.ends_with(".scene.json") || name.ends_with(".scn"))
        return jce_editor_files::Kind::scene;
    if (name.ends_with(".jbundle")) return jce_editor_files::Kind::bundle;
    if (catalog_name || name.ends_with(".jbundle.json")) return jce_editor_files::Kind::catalog;
    return jce_editor_files::Kind::file;
}
bool import_file(const std::string &source, const JceExternalDropTarget &target)
{
    const std::string name = source.substr(source.find_last_of('/') + 1);
    const std::string base = target.directory + "/";
    if (jce_editor_project_path_equal(source.c_str(), (base + name).c_str())) return true;
    // Keep compound resource suffixes (e.g. .mat.json, .import.json) intact.
    const size_t suffix = name.find('.', 1);
    for (unsigned copy = 1; copy < 10000; ++copy) {
        std::string candidate = base + name;
        if (copy > 1) {
            const size_t at = suffix == std::string::npos ? name.size() : suffix;
            candidate.insert(base.size() + at, " (" + std::to_string(copy) + ")");
        }
        if (candidate.size() >= path_capacity) return false;
        const auto present = jce_fs_host_entry_kind(candidate.c_str());
        if (present == JCE_FS_HOST_ENTRY_FILE || present == JCE_FS_HOST_ENTRY_DIRECTORY) continue;
        if (present != JCE_FS_HOST_ENTRY_MISSING) return false;
        bool created = false;
        if (jce_fs_host_copy_file_new(source.c_str(), candidate.c_str(), &created)) {
            jce_toast_success(jce_editor_i18n_or("externalFiles.imported", "Imported %s"), candidate.c_str());
            opened("import", candidate);
            return true;
        }
        if (created) (void)jce_fs_host_remove_file(candidate.c_str());
        return false;
    }
    return false;
}
void process_files(const jce_editor_files::Batch &batch)
{
    bool refresh = false;
    for (const std::string &path : batch.paths) {
        const jce_editor_files::Kind kind = classify(path);
        if (kind == jce_editor_files::Kind::folder && jce_editor_external_browse_folder(path.c_str())) {
            opened("folder", path);
        } else if (kind == jce_editor_files::Kind::file && batch.target.assets) {
            if (!jce_editor_external_target_current(batch.target)) {
                jce_toast_warn("%s", jce_editor_i18n_or("externalFiles.noImportFolder", "Open a project asset folder before importing files."));
                continue;
            }
            if (import_file(path, batch.target)) refresh = true;
            else error(jce_editor_i18n_or("externalFiles.importFailed", "Could not import %s"), path.c_str());
        } else if (kind == jce_editor_files::Kind::file && batch.target.scene.frame >= 0 &&
                   jce_editor_external_scene_place(batch.target, path)) {
            opened("place", path);
        } else if (kind == jce_editor_files::Kind::file && jce_file_viewer_preview_external(path.c_str())) {
            opened("preview", path);
        } else {
            error(jce_editor_i18n_or("externalFiles.cannotOpen", "Could not open %s"), path.c_str());
        }
    }
    if (refresh) jce_editor_external_refresh_imports();
}
}

void jce_editor_external_open(const char *path)
{
    jce_editor_files::Batch batch;
    if (add(batch, path)) queue(std::move(batch));
}
bool jce_editor_external_open_batch(const std::vector<std::string> &paths)
{
    if (paths.empty()) return false;
    jce_editor_files::Batch batch;
    for (const auto &path : paths) {
        if (path.find('\0') != std::string::npos || !add(batch, path.c_str())) return false;
    }
    return queue(std::move(batch));
}
bool jce_editor_external_event(const JceEvent &event, const JceWindow *window)
{
    auto &state = jce_editor_files::session();
    if (event.type != JCE_EVENT_DROP_BEGIN && event.type != JCE_EVENT_DROP_POSITION &&
        event.type != JCE_EVENT_DROP_FILE && event.type != JCE_EVENT_DROP_TEXT &&
        event.type != JCE_EVENT_DROP_COMPLETE) return false;
    if (event.drop.window_id && event.drop.window_id != jce_window_get_id(window)) return false;
    jce_editor_files::Gesture &gesture = event.drop.window_id ? state.window_gesture : state.application_gesture;
    switch (event.type) {
    case JCE_EVENT_DROP_BEGIN:
        gesture = {};
        gesture.collecting = true;
        break;
    case JCE_EVENT_DROP_FILE:
        if (gesture.collecting) {
            if (!gesture.rejected && !add(gesture.batch, jce_event_drop_data(&event)))
                gesture.rejected = true;
        } else {
            jce_editor_files::Batch batch;
            batch.target = drop_target(event, window);
            if (add(batch, jce_event_drop_data(&event))) queue(std::move(batch));
        }
        break;
    case JCE_EVENT_DROP_COMPLETE:
        if (gesture.collecting && !gesture.rejected && !gesture.batch.paths.empty()) {
            gesture.batch.target = drop_target(event, window);
            queue(std::move(gesture.batch));
        }
        gesture = {};
        break;
    default: break; // Free-form text is neither a path nor a command.
    }
    return true;
}
void jce_editor_external_tick()
{
    auto &state = jce_editor_files::session();
    if (!state.invalid_path.empty()) {
        error(jce_editor_i18n_or("externalFiles.cannotOpen", "Could not open %s"), state.invalid_path.c_str());
        state.invalid_path.clear();
    }
    if (state.overflow) {
        jce_toast_warn("%s", jce_editor_i18n_or("externalFiles.queueFull", "Too many files in this request."));
        state.overflow = false;
    }
    if (state.pending.empty() || !state.deferred.path.empty() || jce_state_is_scene_loading() ||
        jce_editor_external_ui_busy()) return;
    jce_editor_files::Batch batch = std::move(state.pending.front());
    state.queued_paths -= batch.paths.size();
    state.pending.pop_front();
    jce_editor_files::Batch ordinary;
    jce_editor_files::Document document;
    for (const auto &path : batch.paths) {
        jce_editor_files::Kind kind = classify(path);
        if (kind == jce_editor_files::Kind::project || kind == jce_editor_files::Kind::scene || kind == jce_editor_files::Kind::bundle || kind == jce_editor_files::Kind::catalog) {
            if (!document.path.empty()) {
                jce_toast_warn("%s", jce_editor_i18n_or("externalFiles.multipleDocuments", "Open one project, scene or bundle at a time."));
                return;
            }
            document = {kind, path};
        } else {
            ordinary.paths.push_back(path);
        }
    }
    if (document.path.empty()) {
        ordinary.target = std::move(batch.target);
        process_files(ordinary);
        return;
    }
    if (jce_state_get_play_state() != JCE_PLAY_STOPPED) {
        jce_toast_warn(jce_editor_i18n_or("externalFiles.playBlocked", "Stop Play to open %s"), document.path.c_str());
        return;
    }
    state.deferred = std::move(document);
    state.companions = std::move(ordinary); // A project swap cannot import into the outgoing project.
    jce_editor_external_gate();
}
void jce_editor_external_confirm()
{
    auto &state = jce_editor_files::session();
    jce_editor_files::Document doc = std::move(state.deferred);
    jce_editor_files::Batch other = std::move(state.companions);
    jce_editor_external_cancel();
    if (doc.path.empty()) return;
    if (classify(doc.path) != doc.kind) {
        error(jce_editor_i18n_or("externalFiles.cannotOpen", "Could not open %s"), doc.path.c_str());
        return;
    }
    bool ok = false;
    const char *action = "";
    if (jce_state_get_play_state() != JCE_PLAY_STOPPED) {
        jce_toast_warn(jce_editor_i18n_or("externalFiles.playBlocked", "Stop Play to open %s"), doc.path.c_str());
        return;
    }
    switch (doc.kind) {
    case jce_editor_files::Kind::project: {
        char root[path_capacity];
        action = "project";
        const bool folder = jce_fs_host_entry_kind(doc.path.c_str()) == JCE_FS_HOST_ENTRY_DIRECTORY;
        if (!(folder ? jce_path_normalize(root, sizeof(root), doc.path.c_str())
                     : jce_path_parent(root, sizeof(root), doc.path.c_str()))) break;
        if (project_directory_kind(root) != jce_editor_files::Kind::project) break;
        // Legacy project.jce is an existing workspace marker. Only the
        // canonical manifest has JceProject metadata to parse and verify.
        const auto manifest = jce_fs_host_entry_kind((std::string(root) + "/" JCE_PROJECT_FILENAME).c_str());
        ok = (manifest == JCE_FS_HOST_ENTRY_MISSING ||
              jce_editor_project_context_resolve(root, root, sizeof(root))) &&
             jce_editor_open_project_root(root);
        break;
    }
    case jce_editor_files::Kind::scene:
        action = "scene"; ok = jce_state_load_scene_file_async(doc.path.c_str()); break;
    case jce_editor_files::Kind::bundle:
        action = "bundle"; ok = jce_state_load_scene_from_jbundle(doc.path.c_str()); break;
    case jce_editor_files::Kind::catalog:
        action = "bundle"; ok = jce_state_load_scene_from_catalog(doc.path.c_str(), nullptr); break;
    default: break;
    }
    if (!ok) {
        error(jce_editor_i18n_or("externalFiles.cannotOpen", "Could not open %s"), doc.path.c_str());
        return;
    }
    opened(action, doc.path);
    jce_editor_layout_request_focus_scene_view();
    process_files(other);
}
void jce_editor_external_cancel()
{
    auto &state = jce_editor_files::session();
    state.deferred = {};
    state.companions = {};
}
void jce_editor_external_clear()
{
    jce_editor_files::session() = {};
}
