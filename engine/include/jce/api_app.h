/*
 * api_app.h  Layer 6 — Application.
 *
 * Engine lifecycle, application interface, configuration,
 * camera controller, entry point, subsystem registry, screenshots.
 */

#ifndef JCE_API_APP_H
#define JCE_API_APP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <jce/application/jce_app_interface.h>
#include <jce/application/jce_args.h>
#include <jce/application/jce_camera_controller.h>
#include <jce/os/core/jce_config.h>
#include <jce/application/jce_engine.h>
#include <jce/application/jce_lifecycle.h>
#include <jce/application/jce_project.h>
#include <jce/application/jce_runtime_boot.h>
#include <jce/application/jce_cook.h>
#include <jce/application/jce_runtime.h>
#include <jce/application/jce_runtime_stats_host.h>
#include <jce/application/jce_host_store.h>
#include <jce/application/jce_screenshot.h>
#include <jce/application/jce_subsystem.h>

/* Completed 2026-08-31.  These headers export JCE_API symbols and were
 * reachable from NO umbrella, so §4's promise -- `#include <jce/api.h>`
 * gives you the whole engine -- did not hold for them.  Several are named
 * in §4's own table by capability.
 */
#include <jce/application/jce_main.h>

/* NOTE: jce_main.h is intentionally excluded.
 * It defines SDL_MAIN_USE_CALLBACKS and generates entry-point functions
 * via the JCE_MAIN() macro — it must be included in exactly ONE .c file
 * (the application entry point), never from an umbrella header. */



#ifdef __cplusplus
}
#endif
#endif /* JCE_API_APP_H */
