/* Consecutive numeric stores into a private QuickJS Float32Array. */
#ifndef JCE_SCRIPT_FLOAT32_JS_H
#define JCE_SCRIPT_FLOAT32_JS_H

#include <math.h>

static JSValue js_write_float32(JSContext *ctx, JSValueConst self, int argc,
                                JSValueConst *argv)
{
    (void)self;
    if (argc < 3 || JS_GetTypedArrayType(argv[0]) != JS_TYPED_ARRAY_FLOAT32 ||
        !JS_IsNumber(argv[1]))
        return JS_ThrowTypeError(ctx, "expected a Float32Array, numeric offset and numbers");

    /* Validate first. Object coercion could run script or detach the buffer. */
    for (int i = 2; i < argc; ++i)
        if (!JS_IsNumber(argv[i])) return JS_ThrowTypeError(ctx, "values must be numbers");

    double first;
    if (JS_ToFloat64(ctx, &first, argv[1]) < 0) return JS_EXCEPTION;
    size_t start, length, backing_size;
    JSValue buffer = JS_GetTypedArrayBuffer(ctx, argv[0], &start, &length, NULL);
    if (JS_IsException(buffer)) return JS_EXCEPTION;
    if (!JS_IsArrayBuffer(buffer) || JS_IsImmutableArrayBuffer(buffer)) {
        JS_FreeValue(ctx, buffer);
        return JS_ThrowTypeError(ctx, "expected a writable private ArrayBuffer");
    }
    uint8_t *bytes = JS_GetArrayBuffer(ctx, &backing_size, buffer);
    JS_FreeValue(ctx, buffer);
    if (!bytes && JS_HasException(ctx)) return JS_EXCEPTION;
    const size_t count = (size_t)(argc - 2);
    if (!bytes || start > backing_size || !(first >= 0 && first <= UINT32_MAX) ||
        first != floor(first))
        return JS_ThrowRangeError(ctx, "invalid float record offset");
    const size_t index = (size_t)first;
    const size_t available = (backing_size - start) / sizeof(float);
    if (index > available || count > available - index)
        return JS_ThrowRangeError(ctx, "float record exceeds the buffer");
    const size_t end = index + count;
    if (end > length / sizeof(float)) {
        /* QuickJS 0.16 reports the initial byte length for a length-tracking
         * view after growth. Its indexed own properties track the live end. */
        JSAtom last = JS_NewAtomUInt32(ctx, (uint32_t)(end - 1));
        if (last == JS_ATOM_NULL) return JS_EXCEPTION;
        const int exists = JS_GetOwnProperty(ctx, NULL, argv[0], last);
        JS_FreeAtom(ctx, last);
        if (exists < 0) return JS_EXCEPTION;
        if (!exists) return JS_ThrowRangeError(ctx, "float record exceeds the view");
    }

    /* argv roots the view. All conversions below are primitive and cannot reenter JS. */
    float *out = (float *)(bytes + start) + index;
    for (int i = 2; i < argc; ++i) {
        const JSValue value = argv[i];
        *out++ = JS_VALUE_GET_TAG(value) == JS_TAG_INT ? (float)JS_VALUE_GET_INT(value)
                                                       : (float)JS_VALUE_GET_FLOAT64(value);
    }
    return JS_UNDEFINED;
}

/* Validate a prefix and optionally reduce packed interleaved vector bounds.
 * No JS callbacks or allocation while reading the backing store. */
static JSValue js_scan_float32(JSContext *ctx, JSValueConst self, int argc,
                               JSValueConst *argv)
{
    (void)self;
    if (argc != 3 || JS_GetTypedArrayType(argv[0]) != JS_TYPED_ARRAY_FLOAT32 ||
        !JS_IsNumber(argv[1]) || !JS_IsNumber(argv[2]))
        return JS_ThrowTypeError(ctx, "expected Float32Array, element count and lane count");
    double n, lanes;
    if (JS_ToFloat64(ctx, &n, argv[1]) < 0 || JS_ToFloat64(ctx, &lanes, argv[2]) < 0)
        return JS_EXCEPTION;
    if (!(n >= 0 && n <= UINT32_MAX && n == floor(n) &&
          lanes >= 0 && lanes <= 4 && lanes == floor(lanes)))
        return JS_ThrowRangeError(ctx, "invalid element or lane count");
    const uint32_t count = (uint32_t)n, width = (uint32_t)lanes;
    if (width && (!count || count % width))
        return JS_ThrowRangeError(ctx, "expected complete nonempty vectors");

    size_t offset, length, size;
    JSValue buffer = JS_GetTypedArrayBuffer(ctx, argv[0], &offset, &length, NULL);
    if (JS_IsException(buffer)) return JS_EXCEPTION;
    if (!JS_IsArrayBuffer(buffer)) {
        JS_FreeValue(ctx, buffer);
        return JS_ThrowTypeError(ctx, "expected a private ArrayBuffer");
    }
    /* Check the live indexed extent for length-tracking views. QuickJS
     * can report their original byte length after a resize. */
    if (count) {
        JSAtom last = JS_NewAtomUInt32(ctx, count - 1);
        const int valid = last == JS_ATOM_NULL ? -1 : JS_GetOwnProperty(ctx, NULL, argv[0], last);
        JS_FreeAtom(ctx, last);
        if (valid <= 0) {
            JS_FreeValue(ctx, buffer);
            return valid < 0 ? JS_EXCEPTION : JS_ThrowRangeError(ctx, "scan exceeds the view");
        }
    }
    const uint8_t *bytes = JS_GetArrayBuffer(ctx, &size, buffer);
    JS_FreeValue(ctx, buffer);
    if (!bytes && JS_HasException(ctx)) return JS_EXCEPTION;
    if (offset > size || count > (size-offset)/sizeof(float) || (count && !bytes))
        return JS_ThrowRangeError(ctx, "scan exceeds the buffer");
    uint32_t low[4], high[4];
    for (uint32_t i = 0, k = 0; i < count; ++i) {
        uint32_t bits;
        memcpy(&bits, bytes + offset + (size_t)i * sizeof(float), sizeof(bits));
        if ((bits & 0x7f800000u) == 0x7f800000u) return JS_NULL;
        if (!width) continue;
        /* Monotonic IEEE keys also preserve Math.min/max signed zero. */
        const uint32_t key = bits >> 31 ? ~bits : bits ^ 0x80000000u;
        if (i < width || key < low[k]) low[k] = key;
        if (i < width || key > high[k]) high[k] = key;
        if (++k == width) k = 0;
    }
    if (!width) return JS_TRUE;
    JSValue out = JS_NewArray(ctx);
    if (JS_IsException(out)) return out;
    for (uint32_t i = 0; i < 2 * width; ++i) {
        const uint32_t key = i < width ? low[i] : high[i-width];
        const uint32_t bits = key >> 31 ? key ^ 0x80000000u : ~key;
        float value;
        memcpy(&value, &bits, sizeof(value));
        if (JS_DefinePropertyValueUint32(ctx, out, i, JS_NewFloat64(ctx, value), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
    }
    return out;
}

#endif
