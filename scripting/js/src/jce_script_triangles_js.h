/* Flat non-indexed triangles. Keep binary64 intermediates through the final
 * transform, including UV projection in the scaled local frame. */
#ifndef JCE_SCRIPT_TRIANGLES_JS_H
#define JCE_SCRIPT_TRIANGLES_JS_H

static bool js_triangle_extent(JSContext *ctx, JSValueConst view, uint32_t count)
{
    /* QuickJS length-tracking views can outgrow their initial byte length. */
    if (!count) return true;
    JSAtom last = JS_NewAtomUInt32(ctx, count - 1);
    if (last == JS_ATOM_NULL) return false;
    int valid = JS_GetOwnProperty(ctx, NULL, view, last);
    JS_FreeAtom(ctx, last);
    if (!valid) JS_ThrowRangeError(ctx, "triangle data exceeds the view");
    return valid > 0;
}

static void js_triangle_rotate(double *out, const double *v, const double *q)
{
    const double x = v[0], y = v[1], z = v[2];
    const double tx = 2 * (q[1] * z - q[2] * y);
    const double ty = 2 * (q[2] * x - q[0] * z);
    const double tz = 2 * (q[0] * y - q[1] * x);
    out[0] = x + q[3] * tx + q[1] * tz - q[2] * ty;
    out[1] = y + q[3] * ty + q[2] * tx - q[0] * tz;
    out[2] = z + q[3] * tz + q[0] * ty - q[1] * tx;
}

static uint32_t js_triangle_batch(const uint8_t *src, uint8_t *dst, uint32_t count,
                                  const double *params)
{
    const double *scale = params, *q = params + 3, *translate = params + 7;
    uint32_t used = 0;
    for (uint32_t i = 0; i < count; ++i) {
        float xyz[9];
        memcpy(xyz, src + i * sizeof(xyz), sizeof(xyz));
        double v[9], a[3], b[3];
        for (int k = 0; k < 9; ++k) v[k] = xyz[k] * scale[k % 3];
        for (int k = 0; k < 3; ++k) {
            a[k] = v[k+3] - v[k];
            b[k] = v[k+6] - v[k];
        }
        double n[3] = {a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0]};
        const double length = sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]);
        if (length < 1e-12) continue;
        const double inv = 1 / length;
        for (int k = 0; k < 3; ++k) n[k] *= inv;
        const double x = fabs(n[0]), y = fabs(n[1]), z = fabs(n[2]);
        const bool xz = y >= x && y >= z;
        const int u = !xz && x >= z ? 2 : 0, w = xz ? 2 : 1;
        double record[8];
        js_triangle_rotate(record + 3, n, q);
        for (int j = 0; j < 9; j += 3) {
            js_triangle_rotate(record, v + j, q);
            for (int k = 0; k < 3; ++k) record[k] += translate[k];
            record[6] = v[j+u] * params[10] + params[11];
            record[7] = v[j+w] * params[10] + params[12];
            memcpy(dst + used * sizeof(record), record, sizeof(record));
            ++used;
        }
    }
    return used;
}

static JSValue js_flat_triangles(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)self;
    if (argc != 16 || JS_GetTypedArrayType(argv[0]) != JS_TYPED_ARRAY_FLOAT32 ||
        JS_GetTypedArrayType(argv[1]) != JS_TYPED_ARRAY_FLOAT64)
        return JS_ThrowTypeError(ctx, "expected Float32 positions, Float64 output and transform");
    double args[14];
    for (int i = 0; i < 14; ++i) {
        if (!JS_IsNumber(argv[2+i]))
            return JS_ThrowTypeError(ctx, "triangle parameters must be numbers");
        if (JS_ToFloat64(ctx, &args[i], argv[2+i]) < 0) return JS_EXCEPTION;
    }
    if (!(args[0] >= 0 && args[0] <= UINT32_MAX / (24 * sizeof(double)) &&
          floor(args[0]) == args[0]))
        return JS_ThrowRangeError(ctx, "invalid triangle count");
    const uint32_t count = (uint32_t)args[0];
    size_t offset[2], length, size[2];
    JSValue buffers[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue result = JS_EXCEPTION;
    for (int i = 0; i < 2; ++i) {
        buffers[i] = JS_GetTypedArrayBuffer(ctx, argv[i], &offset[i], &length, NULL);
        if (JS_IsException(buffers[i])) goto done;
        if (!JS_IsArrayBuffer(buffers[i]) || (i && JS_IsImmutableArrayBuffer(buffers[i]))) {
            result = JS_ThrowTypeError(ctx, "need private buffers and writable output");
            goto done;
        }
        if (!js_triangle_extent(ctx, argv[i], count * (i ? 24 : 9))) goto done;
    }
    if (JS_IsStrictEqual(ctx, buffers[0], buffers[1])) {
        result = JS_ThrowTypeError(ctx, "triangle buffers must be distinct");
        goto done;
    }
    /* Both views and buffers remain rooted. No callbacks during raw access. */
    {
        uint8_t *bytes[2];
        for (int i = 0; i < 2; ++i) {
            bytes[i] = JS_GetArrayBuffer(ctx, &size[i], buffers[i]);
            if (!bytes[i] && JS_HasException(ctx)) goto done;
            const size_t stride = i ? 24 * sizeof(double) : 9 * sizeof(float);
            if (offset[i] > size[i] || count > (size[i] - offset[i]) / stride ||
                (count && !bytes[i])) {
                result = JS_ThrowRangeError(ctx, "triangle data exceeds the buffer");
                goto done;
            }
        }
        result = JS_NewUint32(ctx, count ? js_triangle_batch(bytes[0] + offset[0],
            bytes[1] + offset[1], count, args + 1) : 0);
    }
done:
    JS_FreeValue(ctx, buffers[0]);
    JS_FreeValue(ctx, buffers[1]);
    return result;
}
#endif
