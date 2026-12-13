/* Ordered, in-place separation for small 2D crowds. */
#ifndef JCE_SCRIPT_CIRCLES_JS_H
#define JCE_SCRIPT_CIRCLES_JS_H

/* Later pairs must see the displacement from earlier pairs. Keep expression
 * order and binary64 rounding identical to an ordered JS reference loop. */
static void js_separate_pairs(double *data, size_t count, double strength, double min_d2)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    for (size_t i = 0; i < count; ++i) {
        double *a = data + 4*i;
        for (size_t j = i+1; j < count; ++j) {
            double *b = data + 4*j;
            const double dx = b[0]-a[0], dy = b[1]-a[1], radius = a[2]+b[2];
            const double d2 = dx*dx + dy*dy;
            if (d2 >= radius*radius || d2 < min_d2 || d2 == 0) continue;
            const double d = sqrt(d2), push = (radius-d)*strength;
            const double sum = a[3]+b[3], wa = b[3]/sum, wb = a[3]/sum;
            const double x = dx/d*push, y = dy/d*push;
            a[0] -= x*wa;
            a[1] -= y*wa;
            b[0] += x*wb;
            b[1] += y*wb;
        }
    }
}

/* Ordered overlap query on packed [center, radius] pairs. A relative test
 * preserves the JS caller's subtraction order close to interval endpoints. */
static JSValue js_query_intervals_1d(JSContext *ctx, JSValueConst self, int argc,
                                     JSValueConst *argv)
{
    (void)self;
    if (argc != 6 || JS_GetTypedArrayType(argv[0]) != JS_TYPED_ARRAY_FLOAT64 ||
        JS_GetTypedArrayType(argv[5]) != JS_TYPED_ARRAY_UINT32)
        return JS_ThrowTypeError(ctx, "expected Float64Array, count, origin, left, right and Uint32Array");
    double args[4];
    for (int i = 0; i < 4; ++i) {
        if (!JS_IsNumber(argv[1+i])) return JS_ThrowTypeError(ctx, "interval arguments must be numbers");
        if (JS_ToFloat64(ctx, &args[i], argv[1+i]) < 0) return JS_EXCEPTION;
    }
    const double n = args[0], origin = args[1], left = args[2], right = args[3];
    if (!(n >= 0 && n <= 65536 && n == floor(n) && isfinite(origin) &&
          left >= 0 && isfinite(left) && right >= 0 && isfinite(right)))
        return JS_ThrowRangeError(ctx, "invalid interval count, origin or extents");
    const size_t count = (size_t)n;
    uint8_t *views[2];
    for (int i = 0; i < 2; ++i) {
        size_t start, length, size;
        JSValue buffer = JS_GetTypedArrayBuffer(ctx, argv[i * 5], &start, &length, NULL);
        if (JS_IsException(buffer)) return JS_EXCEPTION;
        if (!JS_IsArrayBuffer(buffer) || (i && JS_IsImmutableArrayBuffer(buffer))) {
            JS_FreeValue(ctx, buffer);
            return JS_ThrowTypeError(ctx, "expected private buffers and writable indices");
        }
        uint8_t *bytes = JS_GetArrayBuffer(ctx, &size, buffer);
        JS_FreeValue(ctx, buffer);
        if (!bytes && JS_HasException(ctx)) return JS_EXCEPTION;
        const size_t need = count * (i ? sizeof(uint32_t) : 2 * sizeof(double));
        if (need && (!bytes || need > length || start > size || need > size-start))
            return JS_ThrowRangeError(ctx, "interval data exceeds view");
        views[i] = bytes ? bytes + start : NULL;
    }
    if (!count) return JS_NewInt32(ctx, 0);
    const uintptr_t a = (uintptr_t)views[0], b = (uintptr_t)views[1];
    if (a < b + count*sizeof(uint32_t) && b < a + count*2*sizeof(double))
        return JS_ThrowRangeError(ctx, "overlapping interval and output ranges");
    const double *data = (const double *)views[0];
    uint32_t *out = (uint32_t *)views[1];
    uint32_t hits = 0;
    for (size_t i = 0; i < count; ++i) {
        const double delta = data[2*i]-origin, radius = data[2*i+1];
        if (isfinite(data[2*i]) && isfinite(radius) && radius >= 0 &&
            delta >= -left-radius && delta <= right+radius)
            out[hits++] = (uint32_t)i;
    }
    return JS_NewInt32(ctx, (int32_t)hits);
}

static JSValue js_separate_circles(JSContext *ctx, JSValueConst self, int argc,
                                    JSValueConst *argv)
{
    (void)self;
    if (argc != 4 || JS_GetTypedArrayType(argv[0]) != JS_TYPED_ARRAY_FLOAT64 ||
        !JS_IsNumber(argv[1]) || !JS_IsNumber(argv[2]) || !JS_IsNumber(argv[3]))
        return JS_ThrowTypeError(ctx, "expected Float64Array, count, strength and squared cutoff");
    double n, strength, cutoff;
    if (JS_ToFloat64(ctx, &n, argv[1]) < 0 || JS_ToFloat64(ctx, &strength, argv[2]) < 0 ||
        JS_ToFloat64(ctx, &cutoff, argv[3]) < 0) return JS_EXCEPTION;
    /* Limit quadratic work between VM interruption checks. */
    if (!(n >= 0 && n <= 1024 && n == floor(n) && strength >= 0 && strength <= 1 &&
          cutoff >= 0 && isfinite(cutoff)))
        return JS_ThrowRangeError(ctx, "invalid circle count, strength or cutoff");
    const size_t count = (size_t)n, required = count*4*sizeof(double);
    size_t start, length, size;
    JSValue buffer = JS_GetTypedArrayBuffer(ctx, argv[0], &start, &length, NULL);
    if (JS_IsException(buffer)) return JS_EXCEPTION;
    if (!JS_IsArrayBuffer(buffer) || JS_IsImmutableArrayBuffer(buffer)) {
        JS_FreeValue(ctx, buffer);
        return JS_ThrowTypeError(ctx, "expected a writable private buffer");
    }
    uint8_t *bytes = JS_GetArrayBuffer(ctx, &size, buffer);
    JS_FreeValue(ctx, buffer);
    if (!bytes && JS_HasException(ctx)) return JS_EXCEPTION;
    if (!count) return JS_UNDEFINED;
    if (!bytes || required > length || start > size || required > size-start)
        return JS_ThrowRangeError(ctx, "circle data exceeds view");
    /* argv roots the private view. No script calls or allocations during mutation. */
    double *data = (double *)(bytes+start);
    for (size_t i = 0; i < count; ++i) {
        const double *a = data + 4*i;
        if (!(fabs(a[0]) <= 1e100 && fabs(a[1]) <= 1e100 &&
              a[2] >= 0 && a[2] <= 1e100 && a[3] > 0 && a[3] <= 1e100))
            return JS_ThrowRangeError(ctx, "invalid circle center, radius or mass");
    }
    js_separate_pairs(data, count, strength, cutoff);
    return JS_UNDEFINED;
}
#endif
