#pragma once

#include <jce/os/platform/jce_window_event.h>
#include <string>
#include <vector>

struct JceWindow;
inline constexpr unsigned jce_editor_external_max_paths = 128;
inline constexpr unsigned jce_editor_external_path_capacity = 512;

/* Main-thread entries. OS strings are copied before the next platform poll.
 * A launch/document-open has no drop target and cannot write project files. */
void jce_editor_external_open(const char *path);
bool jce_editor_external_open_batch(const std::vector<std::string> &paths);
bool jce_editor_external_event(const JceEvent &event, const JceWindow *window);
void jce_editor_external_tick(void);
void jce_editor_external_clear(void);
/* Continuations used only by the existing Save/Discard/Cancel gate. */
void jce_editor_external_confirm(void);
void jce_editor_external_cancel(void);
