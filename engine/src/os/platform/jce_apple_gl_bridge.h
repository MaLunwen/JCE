/* Private Apple provider ABI. The window owns its context and the bridge.
 * Providers borrow both until shutdown. All calls run on the SDL thread. */
#ifndef JCE_APPLE_GL_BRIDGE_H
#define JCE_APPLE_GL_BRIDGE_H
#include <stdbool.h>
#include <stdint.h>
typedef void (*JceAppleGlProc)(void);
typedef struct JceAppleGlBridge {
    void *user;
    bool (*make_current)(void *user);
    bool (*swap)(void *user);
    JceAppleGlProc (*get_proc)(void *user, const char *name);
    uint32_t (*get_framebuffer)(void *user);
    bool (*set_interval)(void *user, int interval);
} JceAppleGlBridge;
#endif
