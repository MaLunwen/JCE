#ifndef JCE_WEB_ADAPTER_POWER_H
#define JCE_WEB_ADAPTER_POWER_H

#include <emscripten/emscripten.h>
#include <emscripten/html5_webgl.h>

static inline EM_WEBGL_POWER_PREFERENCE jce_web_adapter_power_preference()
{
    return EM_ASM_INT({
        if (typeof location === 'undefined') return 0;
        const preference = new URLSearchParams(location.search).get('gpu');
        if (preference === 'low-power') return 1;
        if (preference === 'high-performance') return 2;
        return 0;
    });
}
#endif
