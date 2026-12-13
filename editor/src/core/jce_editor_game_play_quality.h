/* Play owns effective project quality; Game View consumes a session snapshot.
 * Internal editor-only seam, project-agnostic and without runtime ABI changes. */
#ifndef JCE_EDITOR_GAME_PLAY_QUALITY_H
#define JCE_EDITOR_GAME_PLAY_QUALITY_H
#include <jce/renderer/jce_render_settings.h>
void jce_editor_game_render_set_play_quality(const JceRenderSettings *quality);
#endif
