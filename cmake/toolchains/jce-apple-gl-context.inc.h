// Included once inside bgfx::gl by the staged Apple renderer.
// SDL owns the sole context and drawable. bgfx borrows them on the host thread.
#define GL_IMPORT(_optional, _proto, _func, _import) _proto _func = nullptr
#include "glimports.h"

struct GlContext
{
    JceAppleGlBridge* m_bridge = nullptr;
    uint32_t m_defaultFbo = 0;
    bool m_msaaContext = false;

    bool isValid() const { return nullptr != m_bridge; }
    uint64_t getCaps() const { return 0; } // No secondary swap chains.
    SwapChainGL* createSwapChain(void*, int32_t, int32_t) { return nullptr; }
    void destroySwapChain(SwapChainGL*) {}
    void makeCurrent(SwapChainGL*) {} // Offscreen FBO changes share the current context.

    void destroy()
    {
        // A failed attempt or a subsequent SDL context must resolve its own symbols.
#define GL_IMPORT(_optional, _proto, _func, _import) _func = nullptr
#include "glimports.h"
        m_bridge = nullptr;
        m_defaultFbo = 0;
    }

    bool beginFrame()
    {
        if (!m_bridge || !m_bridge->make_current(m_bridge->user))
            return false;
        // UIKit can replace the drawable even when the pixel dimensions stay fixed.
        const uint32_t fbo = m_bridge->get_framebuffer(m_bridge->user);
        if (UINT32_MAX == fbo || (BGFX_CONFIG_RENDERER_OPENGLES && 0 == fbo))
            return false;
        m_defaultFbo = fbo;
        return true;
    }

    void resize(const Resolution& resolution)
    {
        const int interval = (resolution.reset & BGFX_RESET_VSYNC) ? 1 : 0;
        if (m_bridge->set_interval && !m_bridge->set_interval(m_bridge->user, interval))
            BX_TRACE("SDL GL swap interval %d unavailable.", interval);
    }

    static bool matchesProfile()
    {
        // The host checks GL and GLSL versions. Reject an API/profile mismatch
        // before bgfx probes extensions or chooses desktop versus ES shaders.
#if BGFX_CONFIG_RENDERER_OPENGL
        GLint mask = 0;
        glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &mask);
        return (mask & GL_CONTEXT_CORE_PROFILE_BIT) != 0;
#else
        const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        return version && 0 == strncmp(version, "OpenGL ES ", 10);
#endif
    }

    bool create(const Resolution& resolution)
    {
        m_bridge = static_cast<JceAppleGlBridge*>(g_platformData.context);
        if (!m_bridge || !m_bridge->make_current || !m_bridge->get_proc
            || !m_bridge->swap || !m_bridge->get_framebuffer || !beginFrame())
        {
            destroy();
            return false;
        }

        // Resolve core names and extension aliases in bgfx's own order.
#define GL_EXTENSION(_optional, _proto, _func, _import)                                    \
        do {                                                                               \
            if (!_func)                                                                    \
                _func = reinterpret_cast<_proto>(m_bridge->get_proc(m_bridge->user, #_import)); \
            if (!(_optional) && !_func)                                                     \
            {                                                                              \
                BX_TRACE("Missing GL entry point: %s", #_import);                          \
                destroy();                                                                 \
                return false;                                                              \
            }                                                                              \
        } while (0)
#include "glimports.h"

        // Optional on older bgfx profiles, required on both Apple profiles.
        if (!glBindFramebuffer || !glGenFramebuffers || !glDeleteFramebuffers
            || !glCheckFramebufferStatus || !glFramebufferTexture2D
            || !glBindVertexArray || !glGenVertexArrays || !glDeleteVertexArrays
            || !glGetStringi || !matchesProfile())
        {
            destroy();
            return false;
        }
        resize(resolution);
        return true;
    }

    void swap(SwapChainGL* = nullptr)
    {
        if (!m_bridge->swap(m_bridge->user))
            BX_TRACE("SDL GL swap failed.");
    }
};
