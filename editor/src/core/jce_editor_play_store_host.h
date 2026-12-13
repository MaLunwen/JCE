/* Private Editor lifecycle only; no regular gameplay save polling here. */
#ifndef JCE_EDITOR_PLAY_STORE_HOST_H
#define JCE_EDITOR_PLAY_STORE_HOST_H

#include <stdint.h>

/* Pending Stop retains its snapshot/Store and forbids Play/scene replacement.
 * The existing update may advance only this explicit retirement band with0ms;
 * an exit attempt may use a finite lifecycle budget. No new scheduler exists. */
bool jce_editor_play_cleanup_pending(void);
bool jce_editor_play_advance_stop(uint32_t timeout_ms);
bool jce_editor_play_prepare_exit(uint32_t timeout_ms);

#endif
