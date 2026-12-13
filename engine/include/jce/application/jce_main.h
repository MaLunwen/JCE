/*
 * jce_main.h  Public, SDL-free entry-point glue for JCE applications.
 *
 * Usage (in exactly one .c TU per application):
 *
 *     #include <jce/application/jce_main.h>
 *     #include "my_app.h"
 *
 *     JCE_MAIN(my_app_get_desc)
 *
 * where `my_app_get_desc` returns a JceAppDesc.
 *
 * This header does NOT include SDL.  The SDL3 callback backend lives
 * in engine/src/application/jce_main_sdl.c (compiled into jce_application), which
 * calls the application-defined fixed-signature registration entry.
 *
 * Phase A ABI firewall — see THIRD_PARTY_LICENSES.md and the engine
 * cross-platform contract.  Treat this header as the only public
 * touch-point for application bootstrap.
 */

#ifndef JCE_MAIN_H
#define JCE_MAIN_H

#include <jce/application/jce_app_interface.h>
#include <jce/application/jce_engine.h>
#include <jce/os/core/jce_defs.h>

JCE_EXTERN_C_BEGIN

/*
 * Deprecated lockstep-only by-value factory declaration, retained for explicit
 * legacy consumers. Stock SDL/JNI hosts no longer call it and JCE_MAIN does not
 * emit it. An old hand-written factory/object must be rebuilt/migrated to the
 * registration entry below; there is deliberately no weak-symbol fallback.
 */
JCE_API JceAppDesc jce_app_get_desc(void);

/** Application-provided stable entry, emitted in exactly one application TU.
 * Register through jce_engine_set_app_desc_sized with the producer's sizeof;
 * the SDK must never receive JceAppDesc by value across this boundary.
 * A manual implementation must perform that same sized registration before
 * Engine creation. A legacy factory object lacking this symbol fails to link.
 * The v1 entry signature is independent of future descriptor tail growth. */
JCE_API void JCE_CALL jce_app_register_desc_v1(void);

JCE_EXTERN_C_END

/*
 * JCE_MAIN(get_desc_fn)
 *
 * Emits only the required fixed-signature entry. The private get_desc_fn and
 * this macro TU must use the same descriptor headers; rebuild both together.
 * The existing sized setter owns prefix copying/defaults. Old entry hosts also
 * fail to link new macro objects, which do not emit the deprecated factory.
 */
#define JCE_MAIN(get_desc_fn)                                  \
    JceAppDesc get_desc_fn(void);                              \
    void JCE_CALL jce_app_register_desc_v1(void)                \
    {                                                          \
        JceAppDesc desc = get_desc_fn();                        \
        jce_engine_set_app_desc_sized(&desc, sizeof desc);       \
    }

#endif /* JCE_MAIN_H */
