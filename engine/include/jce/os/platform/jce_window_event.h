/*
 * jce_window_event.h  Backend-neutral input/window event type for JCE.
 *
 * Replaces the leaky  on_event(const void*)  contract that used to
 * forward raw SDL_Event pointers to applications. With JceEvent the
 * application sees a stable, SDL-free struct that is safe to depend on
 * across SDL major-version bumps (or, eventually, alternative window
 * backends).
 *
 * Modifier-flag values (JCE_KMOD_*) and mouse-button codes
 * (JCE_MOUSE_BUTTON_*) match SDL3 numerically so the engine-internal
 * translator can copy them through unchanged.
 */

#ifndef JCE_PLATFORM_WINDOW_EVENT_H
#define JCE_PLATFORM_WINDOW_EVENT_H

#include <jce/os/core/jce_defs.h>
#include <jce/os/platform/jce_keys.h>

#include <stdbool.h>
#include <stdint.h>

JCE_EXTERN_C_BEGIN

/* ── Mouse buttons (match SDL3) ────────────────────────────────── */
#define JCE_MOUSE_BUTTON_LEFT    1
#define JCE_MOUSE_BUTTON_MIDDLE  2
#define JCE_MOUSE_BUTTON_RIGHT   3
#define JCE_MOUSE_BUTTON_X1      4
#define JCE_MOUSE_BUTTON_X2      5

/* ── Key modifiers (match SDL_KMOD_*) ──────────────────────────── */
#define JCE_KMOD_NONE     0x0000u
#define JCE_KMOD_LSHIFT   0x0001u
#define JCE_KMOD_RSHIFT   0x0002u
#define JCE_KMOD_LCTRL    0x0040u
#define JCE_KMOD_RCTRL    0x0080u
#define JCE_KMOD_LALT     0x0100u
#define JCE_KMOD_RALT     0x0200u
#define JCE_KMOD_LGUI     0x0400u
#define JCE_KMOD_RGUI     0x0800u
#define JCE_KMOD_NUM      0x1000u
#define JCE_KMOD_CAPS     0x2000u
#define JCE_KMOD_MODE     0x4000u
#define JCE_KMOD_SCROLL   0x8000u

#define JCE_KMOD_CTRL    (JCE_KMOD_LCTRL  | JCE_KMOD_RCTRL)
#define JCE_KMOD_SHIFT   (JCE_KMOD_LSHIFT | JCE_KMOD_RSHIFT)
#define JCE_KMOD_ALT     (JCE_KMOD_LALT   | JCE_KMOD_RALT)
#define JCE_KMOD_GUI     (JCE_KMOD_LGUI   | JCE_KMOD_RGUI)

/* ── Event type tag ────────────────────────────────────────────── */

typedef enum JceEventType {
    JCE_EVENT_NONE = 0,
    JCE_EVENT_QUIT,

    JCE_EVENT_KEY_DOWN,
    JCE_EVENT_KEY_UP,
    JCE_EVENT_TEXT_INPUT,

    JCE_EVENT_MOUSE_MOTION,
    JCE_EVENT_MOUSE_BUTTON_DOWN,
    JCE_EVENT_MOUSE_BUTTON_UP,
    JCE_EVENT_MOUSE_WHEEL,

    JCE_EVENT_WINDOW_FOCUS_GAINED,
    JCE_EVENT_WINDOW_FOCUS_LOST,
    JCE_EVENT_WINDOW_RESIZED,
    JCE_EVENT_WINDOW_CLOSE,
    JCE_EVENT_WINDOW_EXPOSED,

    JCE_EVENT_OTHER,    /* untranslated backend event */

    JCE_EVENT_DROP_BEGIN,
    JCE_EVENT_DROP_POSITION,
    JCE_EVENT_DROP_FILE,
    JCE_EVENT_DROP_TEXT,
    JCE_EVENT_DROP_COMPLETE
} JceEventType;

/* ── Per-category payload structs ──────────────────────────────── */

typedef struct JceKeyboardEvent {
    JceKey   scancode;   /* JCE_KEY_* (matches SDL_Scancode value) */
    uint16_t mod;        /* OR of JCE_KMOD_* */
    bool     repeat;
} JceKeyboardEvent;

typedef struct JceMouseMotionEvent {
    float x, y;          /* window-relative position */
    float xrel, yrel;    /* movement since last event */
} JceMouseMotionEvent;

typedef struct JceMouseButtonEvent {
    uint8_t button;      /* JCE_MOUSE_BUTTON_* */
    uint8_t clicks;      /* 1 = single, 2 = double, ... */
    float   x, y;
} JceMouseButtonEvent;

typedef struct JceMouseWheelEvent {
    float x, y;          /* +y = scroll up */
} JceMouseWheelEvent;

typedef struct JceTextInputEvent {
    /* UTF-8, null-terminated. Matches SDL3's 32-byte buffer + slack. */
    char text[64];
} JceTextInputEvent;

typedef struct JceWindowResizeEvent {
    uint32_t w, h;       /* new size in pixels */
} JceWindowResizeEvent;

/* Desktop drag and drop. A gesture may contain multiple FILE/TEXT events.
 * window_id is the destination's ID, or zero when no window was reported
 * (e.g. a platform open-file event). Coordinates are window-relative points.
 * BEGIN has no position. Use jce_window_point_to_pixels for drawable pixels. */
typedef struct JceDropEvent {
    uint32_t window_id;
    float x, y;
    /* Private representation for jce_event_drop_data(). Byte storage keeps
     * the established alignment of every member of the JceEvent union. */
    unsigned char data_ref[sizeof(const char *)];
} JceDropEvent;

/* ── Tagged union ──────────────────────────────────────────────── */

typedef struct JceEvent {
    JceEventType type;
    union {
        JceKeyboardEvent      key;
        JceMouseMotionEvent   motion;
        JceMouseButtonEvent   button;
        JceMouseWheelEvent    wheel;
        JceTextInputEvent     text;
        JceWindowResizeEvent  resize;
        JceDropEvent          drop;
    };
} JceEvent;

/* FILE returns a host path and TEXT returns literal text. Both are UTF-8,
 * NUL-terminated and borrowed until the current on_event callback returns.
 * Copy the string to retain it. Returns NULL for other event types, a NULL
 * event, missing data, or failure to allocate callback-lifetime storage. */
JCE_API const char *JCE_CALL jce_event_drop_data(const JceEvent *event);

JCE_EXTERN_C_END

#endif /* JCE_PLATFORM_WINDOW_EVENT_H */
