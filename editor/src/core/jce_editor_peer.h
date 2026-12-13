#pragma once

#include <string>
#include <vector>

// GUI-only. The holder of the normal instance lock owns the inbox.
void jce_editor_peer_start();
void jce_editor_peer_poll();
void jce_editor_peer_stop();
bool jce_editor_peer_send(const std::vector<std::string>& paths);
