/*
 * jce_window_internal.h  Engine-internal window accessors.
 *
 * Provides access to the underlying SDL_Window for engine subsystems
 * that need it (renderer, engine lifecycle).  Not exposed to game code.
 */

#ifndef JCE_WINDOW_INTERNAL_H
#define JCE_WINDOW_INTERNAL_H

#include <jce/os/platform/jce_window.h>
#include <jce/os/platform/jce_window_event.h>

#include <SDL3/SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return the underlying SDL_Window.  Engine-internal only. */
SDL_Window *jce_window_sdl(JceWindow *win);

#if JCE_PLATFORM_APPLE
#include "jce_apple_gl_bridge.h"
bool jce_window_apple_prepare(JceWindow *win, bool gl, JceAppleGlBridge **out);
void jce_window_apple_gl_release(JceWindow *win);
#endif

#if JCE_PLATFORM_WEB && defined(__EMSCRIPTEN__)
/* Refresh browser DPR before the host reads SDL's physical drawable size. */
void jce_window_sync_web_pixel_ratio(JceWindow *win);
#endif

/* Return true for handled drop events, including when the callback is NULL.
 * Each invocation owns the drop string until its callback returns. */
bool jce_window_dispatch_sdl_drop(const SDL_Event *event,
                                   void (*callback)(const JceEvent *, void *),
                                   void *user_data);

#ifdef __cplusplus
}
#endif

#endif /* JCE_WINDOW_INTERNAL_H */
