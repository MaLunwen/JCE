#ifndef JCE_SCRIPT_NOISE_JS_H
#define JCE_SCRIPT_NOISE_JS_H

#include <math.h>
#include <stdint.h>

/* Seeded 2-D lattice value noise with cubic smoothstep interpolation.
 * Work in doubles through interpolation, with modulo-2^32 lattice hashing. */
static uint32_t js_noise_coord(double cell)
{
    if (cell >= INT32_MIN && cell <= INT32_MAX) return (uint32_t)(int32_t)cell;
    const double remainder = fmod(cell, 4294967296.0);
    return (uint32_t)(int64_t)remainder;
}

static double js_noise_corner(uint32_t x, uint32_t y, uint32_t seed)
{
    uint32_t hash = x * 0x27d4eb2du ^ y * 0x165667b1u ^ seed * 0x9e3779b1u;
    hash = (hash ^ (hash >> 15)) * 0x85ebca6bu;
    hash = (hash ^ (hash >> 13)) * 0xc2b2ae35u;
    return (hash ^ (hash >> 16)) / 4294967296.0;
}

static JSValue js_value_noise_2d(JSContext *ctx, JSValueConst self,
                                 int argc, JSValueConst *argv)
{
    (void)self;
    if (argc < 2 || argc > 3 || !JS_IsNumber(argv[0]) || !JS_IsNumber(argv[1]))
        return JS_ThrowTypeError(ctx, "expected numeric x, y and optional seed");
    uint32_t seed = 0;
    if (argc == 3 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsNumber(argv[2])) return JS_ThrowTypeError(ctx, "seed must be numeric");
        if (JS_ToUint32(ctx, &seed, argv[2]) < 0) return JS_EXCEPTION;
    }
    double x, y;
    if (JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(x) || !isfinite(y)) return JS_NewFloat64(ctx, NAN);
    const double ix = floor(x), iy = floor(y), fx = x - ix, fy = y - iy;
    const double u = fx * fx * (3.0 - 2.0 * fx), v = fy * fy * (3.0 - 2.0 * fy);
    const uint32_t x0 = js_noise_coord(ix), x1 = js_noise_coord(ix + 1.0);
    const uint32_t y0 = js_noise_coord(iy), y1 = js_noise_coord(iy + 1.0);
    const double a = js_noise_corner(x0, y0, seed), b = js_noise_corner(x1, y0, seed);
    const double c = js_noise_corner(x0, y1, seed), d = js_noise_corner(x1, y1, seed);
    return JS_NewFloat64(ctx, a + (b - a) * u + (c - a) * v + (a - b - c + d) * u * v);
}

#endif
