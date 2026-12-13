/*
 * jce_app_interface.h  Application interface (IApp pattern).
 *
 * Defines the contract between engine and game code.
 * The game provides a JceAppDesc containing lifecycle callbacks;
 * the engine provides a JceServices struct with subsystem handles.
 *
 * Inspired by The-Forge's IApp interface.
 * Layer: Application (Layer 5).
 *
 * This header is SDL-free; game/application code does not need SDL.
 */

#ifndef JCE_APP_INTERFACE_H
#define JCE_APP_INTERFACE_H


#include <jce/os/core/jce_defs.h>
#include <jce/os/platform/jce_window_event.h>

#include <stdbool.h>
#include <stdint.h>

JCE_EXTERN_C_BEGIN

/* Forward-declare subsystems so game headers need not pull them in. */
typedef struct JceWindow       JceWindow;
typedef struct JceInput        JceInput;
typedef struct JceInputActions JceInputActions;
typedef struct JceAudio        JceAudio;
typedef struct JceRenderer     JceRenderer;
typedef struct JcePakArchive      JcePakArchive;
typedef struct JceConfig       JceConfig;
typedef struct JceAssetManager JceAssetManager;

/* ================================================================== */
/* Services provided by the engine to the application                  */
/* ================================================================== */

typedef struct JceServices {
    JceWindow         *window;
    JceInput          *input;
    JceInputActions   *actions;     /* action-map layer; may be NULL */
    JceAudio          *audio;
    JceRenderer       *renderer;
    JcePakArchive        *pak;
    const JceConfig   *config;
    JceAssetManager   *assets;
} JceServices;

/* ================================================================== */
/* Application descriptor (IApp vtable)                                */
/* ================================================================== */

typedef struct JceAppDesc {
    /* Application name (shown in title bar, logs). */
    const char *name;

    /* Called once after all subsystems are ready.
       svc is valid for the lifetime of the application.
       Return true on success, false to abort startup. */
    bool (*init)(const JceServices *svc, void *user_data);

    /* Called once before subsystems are torn down. */
    void (*exit)(void *user_data);

    /* CPU update, including permitted minimized/non-drawable ticks. dt is
       accepted bounded seconds; resumed suspension time is discarded. No
       render frame is guaranteed here: draw/submit work belongs in draw(). */
    void (*update)(float dt, void *user_data);

    /* Called between renderer begin_frame / end_frame.
       Perform all draw/submit calls here. */
    void (*draw)(const JceServices *svc, void *user_data);

    /* Called for each platform event (after input system processes it).
       The event is delivered as a backend-neutral JceEvent so the
       application never needs to depend on SDL or any other windowing
       library. Drop file/text strings are borrowed through callback return.
       Most apps should use JceInput queries instead and leave
       this NULL. */
    void (*on_event)(const JceEvent *event, void *user_data);

    /* Optional: called on window resize. NULL = ignored. */
    void (*on_resize)(uint32_t w, uint32_t h, void *user_data);

    /* Optional: return true when app wants to quit. */
    bool (*should_quit)(void *user_data);

    /* Opaque pointer passed to all callbacks.
       Typically points to game state struct. */
    void *user_data;

    /* Default windowed maximization. Default: false. An INI [window]
     * maximized key overrides this value; fullscreen takes precedence
     * for the created window. */
    bool  maximized;

    /* Default logical dimensions. Zero or values not representable as
     * positive int retain the engine default. INI [window] width/height
     * keys override each dimension independently. */
    uint32_t window_width;
    uint32_t window_height;

    /* Dedicated-server / headless boot.  When true, the engine creates no
     * window, no GPU device (NullRHI: bgfx NOOP), and no audio/UI, and inits
     * SDL with events only — so it runs on a display-less host.  The app's
     * update() still ticks (ECS/scene/AI/physics/save/network); draw() is
     * never called.  The JCE_HEADLESS=1 env var forces this on regardless.
     * Default: false. */
    bool  headless;

    /* Optional teardown-only barrier, APPENDED for sized-descriptor callers.
       Called after default async/audio retirement, before exit, on the host
       thread. Return false to retain the DRAINING Engine and all remaining
       services; host must retry owned destruction. Return true once no owned
       asynchronous work can outlive exit; success is latched for this Engine.
       May retire Runtime and drain an independently owned executor, but must
       not restart gameplay or the retired default services. Bound its own wait;
       Engine cannot preempt a callback. Failed init that entered init also
       reaches this barrier. NULL retains the legacy one-call exit behavior.
       Callers must use set_app_desc_sized (normally applied by its header shim).
       A host that abandons retained ownership cannot acknowledge full cleanup. */
    bool (*prepare_exit)(void *user_data);
} JceAppDesc;

JCE_EXTERN_C_END

#endif /* JCE_APP_INTERFACE_H */
