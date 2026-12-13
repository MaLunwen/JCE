/* SDL window event adaptation for the application callback. */
#include "jce_window_internal.h"
#include "os/core/jce_memory.h"
#include <jce/os/core/jce_str.h>
#include <string.h>

const char *JCE_CALL jce_event_drop_data(const JceEvent *event)
{
    const char *data = NULL;
    if (event && (event->type == JCE_EVENT_DROP_FILE ||
                  event->type == JCE_EVENT_DROP_TEXT)) {
        memcpy(&data, event->drop.data_ref, sizeof data);
    }
    return data;
}

bool jce_window_dispatch_sdl_drop(const SDL_Event *src,
                                  void (*callback)(const JceEvent *, void *),
                                  void *user_data)
{
    JceEventType type;
    switch (src->type) {
    case SDL_EVENT_DROP_BEGIN:    type = JCE_EVENT_DROP_BEGIN; break;
    case SDL_EVENT_DROP_POSITION: type = JCE_EVENT_DROP_POSITION; break;
    case SDL_EVENT_DROP_FILE:     type = JCE_EVENT_DROP_FILE; break;
    case SDL_EVENT_DROP_TEXT:     type = JCE_EVENT_DROP_TEXT; break;
    case SDL_EVENT_DROP_COMPLETE: type = JCE_EVENT_DROP_COMPLETE; break;
    default: return false;
    }
    if (!callback) return true;
    JceEvent event = {0};
    event.type = type;
    event.drop.window_id = src->drop.windowID;
    if (event.type != JCE_EVENT_DROP_BEGIN) {
        event.drop.x = src->drop.x;
        event.drop.y = src->drop.y;
    }
    char *owned = NULL;
    if (event.type == JCE_EVENT_DROP_FILE || event.type == JCE_EVENT_DROP_TEXT) {
        /* Pumping more SDL events inside a callback can retire SDL's storage.
         * Each invocation keeps a separate copy, including nested callbacks. */
        owned = jce_strdup(src->drop.data);
        const char *data = owned;
        memcpy(event.drop.data_ref, &data, sizeof data);
    }
    callback(&event, user_data);
    if (owned) JCE_FREE(owned);
    return true;
}
