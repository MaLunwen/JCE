/* Private browser launch inputs. Read only the renderer's own key. */
#ifndef JCE_WEB_LAUNCH_INTERNAL_H
#define JCE_WEB_LAUNCH_INTERNAL_H

#include <stdbool.h>
#include <emscripten/emscripten.h>

typedef enum JceWebBackendRequest {
    JCE_WEB_BACKEND_UNSET,
    JCE_WEB_BACKEND_AUTO,
    JCE_WEB_BACKEND_GL,
    JCE_WEB_BACKEND_GPU
} JceWebBackendRequest;

static inline JceWebBackendRequest jce_web_backend_request(void)
{
    return (JceWebBackendRequest)EM_ASM_INT({
        if (typeof location === 'undefined') return $0;
        const value = new URLSearchParams(location.search).get('backend');
        if (value === null) return $0;
        switch (value.trim().toLowerCase()) {
            case 'auto': return $1;
            case 'gl': case 'gles': case 'gles3':
            case 'opengl': case 'opengles':
            case 'webgl': case 'webgl2': return $2;
            case 'webgpu': case 'wgpu': return $3;
            default: return $0;
        }
    }, JCE_WEB_BACKEND_UNSET, JCE_WEB_BACKEND_AUTO,
       JCE_WEB_BACKEND_GL, JCE_WEB_BACKEND_GPU);
}

static inline bool jce_web_has_gpu_api(void)
{
    /* Emdawn needs an API object even to report a failed adapter request. */
    return EM_ASM_INT({
        return typeof navigator !== 'undefined' && !!navigator.gpu &&
            typeof navigator.gpu.requestAdapter === 'function';
    }) != 0;
}
#endif
