/* QuickJS math for procedural animation and scene hierarchies. */
#ifndef JCE_SCRIPT_AFFINE_JS_H
#define JCE_SCRIPT_AFFINE_JS_H

#include <math.h>
#include <string.h>
#include <stdbool.h>

#if QJS_VERSION_MAJOR > 0 || QJS_VERSION_MINOR >= 16

#include "jce_script_noise_js.h"
#include "jce_script_float32_js.h"
#include "jce_script_triangles_js.h"
#include "jce_script_circles_js.h"

static double *js_affine_view(JSContext *ctx, JSValueConst value, bool writable)
{
    if (JS_GetTypedArrayType(value) != JS_TYPED_ARRAY_FLOAT64) {
        JS_ThrowTypeError(ctx, "matrix must be a Float64Array");
        return NULL;
    }
    size_t offset, length, size;
    JSValue buffer = JS_GetTypedArrayBuffer(ctx, value, &offset, &length, NULL);
    if (JS_IsException(buffer)) return NULL;
    if (!JS_IsArrayBuffer(buffer) || length != 16 * sizeof(double) ||
        (writable && JS_IsImmutableArrayBuffer(buffer))) {
        JS_FreeValue(ctx, buffer);
        JS_ThrowTypeError(ctx, "matrix must contain 16 doubles in a private ArrayBuffer");
        return NULL;
    }
    uint8_t *bytes = JS_GetArrayBuffer(ctx, &size, buffer);
    JS_FreeValue(ctx, buffer);
    /* The argument roots its buffer; no script callbacks run before the copy. */
    if (!bytes) return NULL;
    return (double *)(bytes + offset);
}

/* out = parent * T * Rxyz * S, column-major, angles in radians. The temporary
 * makes overlapping output/parent views safe. Use double until the scene write. */
static JSValue js_compose_affine_xyz(JSContext *ctx, JSValueConst self,
                                     int argc, JSValueConst *argv)
{
    (void)self;
    double args[9] = {0,0,0,0,0,0,1,1,1};
    if (argc < 8 || argc > 11) return JS_ThrowTypeError(ctx, "expected two matrices, XYZ translation, XYZ rotation and optional scale");
    for (int i = 2; i < argc; ++i) {
        const JSValue value = argv[i];
        const int tag = JS_VALUE_GET_TAG(value);
        if (tag == JS_TAG_INT) {
            args[i-2] = JS_VALUE_GET_INT(value);
        } else if (JS_TAG_IS_FLOAT64(tag)) {
            args[i-2] = JS_VALUE_GET_FLOAT64(value);
        } else if (i < 8 || !JS_IsUndefined(value)) {
            return JS_ThrowTypeError(ctx, "transform components must be numbers");
        }
    }
    double *out = js_affine_view(ctx, argv[0], true);
    if (!out) return JS_EXCEPTION;
    const double *p = NULL;
    if (!JS_IsNull(argv[1])) {
        p = js_affine_view(ctx, argv[1], false);
        if (!p) return JS_EXCEPTION;
    }
    const double rx=args[3], ry=args[4], rz=args[5];
    const double sx=args[6], sy=args[7], sz=args[8];
    double m[16] = {0};
    m[15] = 1;
    if (p && ry == 0 && rz == 0 && sx == 1 && sy == 1 && sz == 1) {
        const double x=sin(rx*.5), w=cos(rx*.5);
        const double c=1-x*(x+x), s=w*(x+x);
        for (int i=0; i<3; ++i) {
            m[i]=p[i];
            m[4+i]=p[4+i]*c+p[8+i]*s;
            m[8+i]=p[4+i]*-s+p[8+i]*c;
        }
    } else {
        const double c1=cos(rx*.5), c2=cos(ry*.5), c3=cos(rz*.5);
        const double s1=sin(rx*.5), s2=sin(ry*.5), s3=sin(rz*.5);
        const double x=s1*c2*c3+c1*s2*s3, y=c1*s2*c3-s1*c2*s3;
        const double z=c1*c2*s3+s1*s2*c3, w=c1*c2*c3-s1*s2*s3;
        const double x2=x+x,y2=y+y,z2=z+z;
        m[0]=(1-(y*y2+z*z2))*sx; m[1]=(x*y2+w*z2)*sx; m[2]=(x*z2-w*y2)*sx;
        m[4]=(x*y2-w*z2)*sy; m[5]=(1-(x*x2+z*z2))*sy; m[6]=(y*z2+w*x2)*sy;
        m[8]=(x*z2+w*y2)*sz; m[9]=(y*z2-w*x2)*sz; m[10]=(1-(x*x2+y*y2))*sz;
        if (p) {
            for (int col=0; col<12; col+=4) {
                const double a=m[col], b=m[col+1], c=m[col+2];
                for (int i=0;i<3;++i) m[col+i]=p[i]*a+p[i+4]*b+p[i+8]*c;
            }
        }
    }
    for (int i=0;i<3;++i)
        m[12+i]=p ? p[i]*args[0]+p[i+4]*args[1]+p[i+8]*args[2]+p[i+12] : args[i];
    memcpy(out,m,sizeof m);
    return JS_DupValue(ctx, argv[0]);
}

/* Typed-array counterpart to jce.set_local_affine. Both call the same host
 * transform service, with float columns in the same order. */
static JSValue js_set_local_affine_view(JSContext *ctx, JSValueConst self,
                                        int argc, JSValueConst *argv)
{
    (void)self;
    if (argc != 2) return JS_ThrowTypeError(ctx, "expected an entity and an affine matrix");
    JceScriptEntity entity;
    if (JS_ToIndex(ctx, &entity, argv[0]) < 0) return JS_EXCEPTION;
    const double *m = js_affine_view(ctx, argv[1], false);
    if (!m) return JS_EXCEPTION;
    JceJsScript *script = JS_GetContextOpaque(ctx);
    if (!script || !script->have_host || !script->host.set_local_affine ||
        m[3] != 0.0 || m[7] != 0.0 || m[11] != 0.0 || m[15] != 1.0) {
        return JS_FALSE;
    }
    const bool applied = script->host.set_local_affine(script->host.user, entity,
        (float)m[0], (float)m[1], (float)m[2], (float)m[4], (float)m[5], (float)m[6],
        (float)m[8], (float)m[9], (float)m[10], (float)m[12], (float)m[13], (float)m[14]);
    return JS_NewBool(ctx, applied);
}

bool jce_script_js_install_math(JSContext *ctx, JSValue jce)
{
    JSValue math = JS_NewObject(ctx);
    if (JS_IsException(math)) return false;
    JSValue fn = JS_NewCFunction(ctx, js_compose_affine_xyz, "composeAffineXYZ", 8);
    if (JS_IsException(fn) || JS_SetPropertyStr(ctx, math, "composeAffineXYZ", fn) < 0) {
        JS_FreeValue(ctx, math);
        return false;
    }
    JSValue intervals = JS_NewCFunction(ctx, js_query_intervals_1d, "queryIntervals1D", 6);
    if (JS_IsException(intervals) || JS_SetPropertyStr(ctx, math, "queryIntervals1D", intervals) < 0) {
        JS_FreeValue(ctx, math);
        return false;
    }
    JSValue circles = JS_NewCFunction(ctx, js_separate_circles, "separateCircles2D", 4);
    if (JS_IsException(circles) || JS_SetPropertyStr(ctx, math, "separateCircles2D", circles) < 0) {
        JS_FreeValue(ctx, math);
        return false;
    }
    JSValue writer = JS_NewCFunction(ctx, js_write_float32, "writeFloat32", 3);
    if (JS_IsException(writer) || JS_SetPropertyStr(ctx, math, "writeFloat32", writer) < 0) {
        JS_FreeValue(ctx, math);
        return false;
    }
    JSValue flat = JS_NewCFunction(ctx, js_flat_triangles, "transformFlatTriangles", 16);
    if (JS_IsException(flat) || JS_SetPropertyStr(ctx, math, "transformFlatTriangles", flat) < 0) {
        JS_FreeValue(ctx, math);
        return false;
    }
    JSValue scan = JS_NewCFunction(ctx, js_scan_float32, "scanFloat32", 3);
    if (JS_IsException(scan) || JS_SetPropertyStr(ctx, math, "scanFloat32", scan) < 0) {
        JS_FreeValue(ctx, math);
        return false;
    }
    JSValue noise = JS_NewCFunction(ctx, js_value_noise_2d, "valueNoise2D", 2);
    if (JS_IsException(noise) || JS_SetPropertyStr(ctx, math, "valueNoise2D", noise) < 0) {
        JS_FreeValue(ctx, math);
        return false;
    }
    JSValue set_affine = JS_NewCFunction(ctx, js_set_local_affine_view, "setLocalAffine", 2);
    if (JS_IsException(set_affine) || JS_SetPropertyStr(ctx, math, "setLocalAffine", set_affine) < 0) {
        JS_FreeValue(ctx, math);
        return false;
    }
    return JS_SetPropertyStr(ctx, jce, "math", math) >= 0;
}
#else
bool jce_script_js_install_math(JSContext *ctx, JSValue jce)
{
    (void)ctx; (void)jce;
    return true;
}
#endif
#endif
