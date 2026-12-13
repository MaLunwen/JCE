# Stage the pinned bgfx GL renderer for the single-window Apple SDL host.
# Keep the upstream renderer, shaders and import table in the dependency cache.
include_guard(GLOBAL)

function(jce_bgfx_apple_gl src out)
    file(REAL_PATH "${src}" src)
    file(REAL_PATH "${out}" out)
    cmake_path(IS_PREFIX src "${out}" NORMALIZE inside_src)
    cmake_path(IS_PREFIX out "${src}" NORMALIZE inside_out)
    if(inside_src OR inside_out)
        message(FATAL_ERROR "Apple GL provider requires a separate build directory")
    endif()
    set(files renderer_gl.h renderer_gl.cpp glimports.h glcontext_egl.cpp glcontext_wgl.cpp glcontext_html5.cpp)
    set(hashes
        431821bd2e23aa5bca9baf92c016a0c74512ba642a584248c81cfe9f7ddb010a
        97557f48a1f90a63e2265f848eecc17d89d83b09595ae292514341e560a55b16
        e1b3cd669796ee2c6d5a91021c2c88e619917c78ecfe92407a69bf424c91303f
        c6bdf5c021059dfd68155dd4f3afce39da8bcab4e336c3f7e8c54ef651f73d1b
        f8803a88b2ea2e0bd7e98248bb77fc679f10c437c6d6175ec6dd13456fdb579e
        530dc9fd4a3f72a393d92579592cf42f57eff9089be67a464f0116bca16df5ed)
    foreach(name expected IN ZIP_LISTS files hashes)
        file(SHA256 "${src}/${name}" actual)
        if(NOT actual STREQUAL expected)
            message(FATAL_ERROR "Unexpected bgfx Apple GL input ${name} (${actual})")
        endif()
        if(NOT CMAKE_SCRIPT_MODE_FILE)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}/${name}")
        endif()
    endforeach()
    set(adapter jce-apple-gl-context.inc.h)
    foreach(name IN ITEMS ${files} ${adapter})
        if(IS_SYMLINK "${out}/${name}")
            message(FATAL_ERROR "Refusing to stage Apple GL through symbolic link ${name}")
        endif()
    endforeach()

    file(MAKE_DIRECTORY "${out}")
    # The amalgamation includes the platform contexts first. Their quoted header
    # lookup must find the staged renderer_gl.h before the upstream include guard.
    foreach(name IN ITEMS glcontext_egl.cpp glcontext_wgl.cpp glcontext_html5.cpp glimports.h)
        configure_file("${src}/${name}" "${out}/${name}" COPYONLY)
    endforeach()
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/toolchains/${adapter}" "${out}/${adapter}" COPYONLY)

    file(READ "${src}/renderer_gl.h" header)
    string(FIND "${header}" "#define BGFX_USE_EGL" begin)
    string(FIND "${header}" "// Keep a state cache" end)
    string(SUBSTRING "${header}" 0 ${begin} prefix)
    string(SUBSTRING "${header}" ${end} -1 suffix)
    set(header "${prefix}#include \"jce_apple_gl_bridge.h\"
#include <string.h>
#define BGFX_USE_EGL 0
#define BGFX_USE_HTML5 0
#define BGFX_USE_WGL 0
#define BGFX_USE_GL_DYNAMIC_LIB 1

${suffix}")
    string(REPLACE "#include \"glimports.h\"" "#include \"glimports.h\"\nstruct SwapChainGL;" header "${header}")
    file(CONFIGURE OUTPUT "${out}/renderer_gl.h" CONTENT "@header@" @ONLY)

    file(READ "${src}/renderer_gl.cpp" renderer)
    string(REPLACE "static char s_viewName[" "#include \"${adapter}\"\n\tstatic char s_viewName["
        renderer "${renderer}")
    string(REPLACE "void* m_renderdocdll;" "void* m_renderdocdll = nullptr;" renderer "${renderer}")
    string(REPLACE "m_glctx.create(_resolution);" "if (!m_glctx.create(_resolution)) return;
                m_backBufferFbo = m_msaaBackBufferFbo = m_glctx.m_defaultFbo;" renderer "${renderer}")
    string(REPLACE "setRenderContextSize(_init.resolution);" "setRenderContextSize(_init.resolution);
            if (!m_glctx.isValid()) {
                unloadRenderDoc(m_renderdocdll);
                return false;
            }" renderer "${renderer}")

    # Check the drawable before touching any GL state. A temporarily unavailable
    # drawable skips this submit, then retries on the next frame without a reset.
    string(REPLACE "m_glctx.makeCurrent(NULL);\n\n\t\tBGFX_GL_PROFILER_BEGIN_LITERAL"
        "if (!m_glctx.beginFrame()) return;
        if (m_backBufferFbo != m_glctx.m_defaultFbo)
            m_backBufferFbo = m_msaaBackBufferFbo = m_glctx.m_defaultFbo;

        BGFX_GL_PROFILER_BEGIN_LITERAL" renderer "${renderer}")
    string(REPLACE "m_currentFbo = 0;" "m_currentFbo = m_backBufferFbo;" renderer "${renderer}")
    string(REPLACE "0 == m_currentFbo" "m_backBufferFbo == m_currentFbo" renderer "${renderer}")
    file(CONFIGURE OUTPUT "${out}/renderer_gl.cpp" CONTENT "@renderer@" @ONLY)
endfunction()
