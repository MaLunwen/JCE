/*
 * jce_script_vm_js.h — the "js" JceScriptVM, over a vendored quickjs-ng.
 *
 * ══ WHY .jcejs AND NOT .js ══════════════════════════════════════════════
 *
 * MEASURED, not chosen for taste.  editor/src/core/jce_assetdb.cpp already
 * classifies `.js` and `.ts` as JCE_ASSET_KIND_SCRIPT, and its comment says
 * exactly what that means: "the web-tooling extensions used by project-side
 * scripts" — build scripts, tooling, generators — listed beside `.c`/`.cpp`,
 * i.e. code the ENGINE DOES NOT EXECUTE.
 *
 * Claiming `.js` for this VM would collide with that decision head-on: every
 * project-side JavaScript file in a project would become an attachable
 * gameplay script in the editor's Script picker, and — through
 * jce_build_asset_policy.cpp, which treats "has a script language" as "ship
 * it" — would be packed into the shipped game as readable source.  A build
 * tool is not a gameplay script and must not be shipped as one.
 *
 * `.jcejs` follows the precedent `.jcecpp` and `.jcec` already set for exactly
 * this reason: a language whose natural extension means something else in a
 * project tree gets an unambiguous one.
 *
 * ══ ONE CONTEXT, N OBJECTS ══════════════════════════════════════════════
 *
 * A script instance is a JS OBJECT in one shared JSContext, never a context
 * of its own.  Measured on quickjs-ng v0.16.2, x64:
 *
 *     JS_NewContext                       49,680 B marginal, 0.120 ms
 *     a JS object with one property          120 B
 *
 * At 10,000 scripted entities that is ~500 MB and 1.2 s of construction
 * against ~1.2 MB and nothing — a 400x ratio.  A context per entity would
 * also give every entity its OWN globalThis and its own copy of every
 * intrinsic prototype, so two scripts could not share a value and an engine
 * binding would have to be installed 10,000 times.
 *
 * ══ NO EXCEPTION CAN CROSS INTO THE ENGINE ══════════════════════════════
 *
 * QuickJS does not throw; it RETURNS an exception JSValue and sets a pending
 * exception on the context.  So the barrier here is a check-and-clear at every
 * dispatch point, the same shape scripting/java uses (java_take_exception:
 * check, CLEAR, report through the host), and structurally the same guarantee
 * the cpp backend gets from being a C translation unit.  There is no unwind
 * path through the engine's C frames to protect against, which is one reason
 * this backend is cheaper to get right than a managed runtime would be.
 *
 * Current QuickJS runtimes expose jce.math.composeAffineXYZ(out, parent,
 * tx, ty, tz, rx, ry, rz[, sx, sy, sz]). It writes a column-major affine
 * transform into a private 16-element Float64Array. Parent may be null or
 * overlap out; rotation uses XYZ Euler radians and scale defaults to one.
 * jce.math.valueNoise2D(x, y[, seed]) samples cubic-interpolated lattice
 * noise in [0, 1]. The integer hash uses a 32-bit seed (default zero).
 * Nonfinite coordinates return NaN. jce.math.writeFloat32(view, index,
 * ...numbers) stores one or more consecutive numeric values into a writable
 * private Float32Array, starting at the nonnegative integer element index.
 * It returns undefined. Invalid input throws before any store takes place.
 * jce.math.transformFlatTriangles(src, dst, triangleCount, sx, sy, sz,
 * qx, qy, qz, qw, tx, ty, tz, uvScale, u0, v0) takes a private Float32
 * XYZ triangle list and a separate writable private Float64 view sized
 * for 24 numbers per triangle. Returns the number of vertices written.
 * Each output vertex contains position XYZ, unit face normal XYZ, and UV
 * projected on the dominant local plane after scaling, before rotation.
 * Pass a unit quaternion. Faces with cross-product length < 1e-12 are skipped.
 * jce.math.scanFloat32(view, elementCount, lanes) reads a private
 * Float32Array prefix. Nonfinite data returns null. Zero lanes requests
 * only a finiteness test (true on success). For 1..4 lanes it requires
 * complete nonempty vectors and returns [min..., max...] in lane order.
 * Invalid arguments and out-of-bounds reads throw.
 * jce.math.queryIntervals1D(view, count, origin, left, right, indices)
 * writes input-order indices of intervals overlapping the closed range
 * [-left, right] relative to origin. Returns the number written. Use up to
 * 65536 [center, radius] pairs in a private Float64Array and a writable
 * private Uint32Array with count slots. Active ranges must not overlap.
 * Nonfinite records and negative radii are skipped. Extents must be finite
 * and nonnegative, origin finite. Invalid arguments throw before writes.
 * jce.math.separateCircles2D(view, count, strength, minDistanceSquared)
 * applies one ordered i<j pass on up to 1024 private Float64Array records
 * [x, y, radius, mass]. Only centers change. Radius is nonnegative, mass
 * positive and each field has magnitude <= 1e100. Strength is in [0,1].
 * The finite squared cutoff is nonnegative. Coincident centers and pairs
 * below the cutoff are skipped. Invalid input throws before any writes.
 * Feature-detect these helpers on older runtimes.
 *
 * A dispatch that leaves a pending exception un-cleared poisons every later
 * call on that context, so js_take_exception() is called on EVERY path that
 * can fail, not only the ones that usually do.
 */

#ifndef JCE_SCRIPT_VM_JS_H
#define JCE_SCRIPT_VM_JS_H

#include <jce/os/core/jce_defs.h>

#include <stdbool.h>
#include <stdint.h>

JCE_EXTERN_C_BEGIN

/* The language key this backend registers, spelled ONCE.
 * tools/audit/check_script_language_catalog.py resolves this macro when it
 * cross-checks the extension claim against engine/src/resource/jce_asset_ext.c
 * and against scripting/js/jce_backend.cmake, so the three cannot drift. */
#define JCE_SCRIPT_VM_JS_LANGUAGE  "js"
#define JCE_SCRIPT_VM_JS_EXTENSION "jcejs"

/* Register the "js" language and claim ".jcejs" for it.
 *
 * Idempotent: a second call returns true without re-registering, matching
 * every other backend.  Returns false when the registry refuses — which it
 * does for a duplicate language name, or for a table with a NULL slot.
 *
 * CALL IT BEFORE THE FIRST SCENE LOADS.  Script components are instantiated
 * inside jce_runtime_create(), and a language registered after that is a
 * language the scene has already been refused by.  jce_script_enable()
 * generates the call for you; see scripting/js/register.c.in. */
JCE_API bool jce_script_vm_js_register(void);

/* Synchronous project callback. Each byte span is borrowed for the duration
 * of the call. Empty spans have a NULL pointer. Copy bytes needed afterward.
 * The callback must not reenter the VM. */
typedef bool (JCE_CALL *JceJsProjectFrameSink)(void *user, uint32_t channel,
                                double time_seconds,
                                const uint8_t *a, uint32_t a_size,
                                const uint8_t *b, uint32_t b_size,
                                const uint8_t *c, uint32_t c_size);

/* Register on the VM owner thread before creating project VMs. New contexts
 * expose jce.util.submitProjectFrame(time, a, b, c, channel = 0), returning the
 * sink's boolean result. The channel must be an unsigned 32-bit integer.
 * Pass NULL to clear the backend sink before freeing user data. Already-created
 * endpoints return false after the sink is cleared. */
JCE_API void JCE_CALL jce_script_vm_js_set_project_frame_sink(
    JceJsProjectFrameSink sink, void *user);

JCE_EXTERN_C_END

#endif /* JCE_SCRIPT_VM_JS_H */
