/* Editor Play input ownership boundary.  Game View owns its input intent;
 * Play Stop invokes this API even when the Game View tab is hidden/clipped.
 * The function is idempotent and must run on the editor UI thread. */
#ifndef JCE_EDITOR_PLAY_INPUT_OWNER_H
#define JCE_EDITOR_PLAY_INPUT_OWNER_H
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

void jce_editor_game_view_release_play_input(void);
/* Main app update begins once even when paused/zero dt; preparation occurs
 * before pointer/touch/action commit and before explicit paused Step. */
void jce_editor_play_input_begin_frame(void);
void jce_editor_play_prepare_frame_input(void);

#ifdef __cplusplus
}
#endif
#endif
