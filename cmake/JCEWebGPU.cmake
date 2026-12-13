# The browser provider uses a staged copy of the pinned Conan source.
option(JCE_WEBGPU_BROWSER "Build WebGPU with WebGL 2 fallback for Emscripten" OFF)
set(JCE_WEBGPU_BGFX_SOURCE_ROOT "" CACHE PATH
    "Pinned Conan bgfx source root containing bgfx, bx and bimg")

if(JCE_WEBGPU_BROWSER)
    if(NOT EMSCRIPTEN)
        message(FATAL_ERROR "JCE_WEBGPU_BROWSER requires Emscripten")
    endif()
    foreach(_jce_input bgfx/src/amalgamated.cpp bx/include/bx/bx.h bimg/include/bimg/bimg.h)
        if(NOT EXISTS "${JCE_WEBGPU_BGFX_SOURCE_ROOT}/${_jce_input}")
            message(FATAL_ERROR "Set JCE_WEBGPU_BGFX_SOURCE_ROOT to the pinned Conan bgfx source root")
        endif()
    endforeach()
endif()

function(jce_add_webgpu_browser_provider)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_package(Git REQUIRED)
    set(src "${JCE_WEBGPU_BGFX_SOURCE_ROOT}")
    set(adapter "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/build/webgpu")
    set(out "${CMAKE_CURRENT_BINARY_DIR}/generated/bgfx-browser")
    set(files amalgamated.cpp renderer_webgpu.cpp renderer_webgpu.h renderer_gl.cpp glcontext_html5.cpp)
    set(inputs "${adapter}/prepare_bgfx.py" "${adapter}/bgfx-browser.patch"
        "${adapter}/bgfx-browser-depth.patch" "${adapter}/bgfx-browser-pacing.patch"
        "${adapter}/jce_webgpu_pacing.h"
        "${adapter}/jce_webgpu_shade_batch.h" "${adapter}/bgfx-browser-shade-batch.patch"
        "${adapter}/jce_webgl_depth.inl" "${adapter}/bgfx-browser-gl-depth.patch"
        "${adapter}/jce_webgl_bindings.h" "${adapter}/bgfx-browser-bindings.patch"
        "${adapter}/jce_webgl_material.h" "${adapter}/bgfx-browser-material.patch"
        "${adapter}/jce_webgpu_opaque.h" "${adapter}/bgfx-browser-opaque.patch"
        "${adapter}/bgfx-browser-adapter-power.patch" "${adapter}/bgfx-browser-source.json")
    set(outputs "")
    foreach(file IN LISTS files)
        list(APPEND inputs "${src}/bgfx/src/${file}")
        list(APPEND outputs "${out}/${file}")
    endforeach()
    add_custom_command(OUTPUT ${outputs}
        COMMAND "${Python3_EXECUTABLE}" "${adapter}/prepare_bgfx.py"
            --source "${src}/bgfx/src" --output "${out}" --git "${GIT_EXECUTABLE}"
        DEPENDS ${inputs}
        VERBATIM)
    # A newly staged include can shadow the provider copy recorded by an older
    # compiler depfile. Recompile on the generated implementations explicitly.
    set_property(SOURCE "${out}/amalgamated.cpp" APPEND PROPERTY OBJECT_DEPENDS
        "${out}/renderer_webgpu.cpp" "${out}/renderer_webgpu.h" "${out}/renderer_gl.cpp"
        "${out}/glcontext_html5.cpp")
    add_library(jce_bgfx_browser STATIC "${out}/amalgamated.cpp")
    set_target_properties(jce_bgfx_browser PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED TRUE INTERPROCEDURAL_OPTIMIZATION FALSE)
    target_include_directories(jce_bgfx_browser PRIVATE
        "${adapter}"
        "${src}/bgfx/src" "${src}/bgfx/include" "${src}/bgfx/3rdparty"
        "${src}/bgfx/3rdparty/khronos" "${src}/bimg/include" "${src}/bx/include"
        "${src}/bx/3rdparty" "${src}/bx/include/compat/linux")
    target_compile_definitions(jce_bgfx_browser PRIVATE
        BGFX_CONFIG_RENDERER_WEBGPU=1 BGFX_CONFIG_RENDERER_OPENGLES=30
        # The provider embeds its WGSL clear-quad programs behind this guard.
        BGFX_PLATFORM_SUPPORTS_WGSL=1
        BGFX_CONFIG_MULTITHREADED=0 BGFX_CONFIG_PROFILER=0
        BGFX_CONFIG_DEBUG_ANNOTATION=0 BGFX_CONFIG_VIDEO=1 BX_CONFIG_DEBUG=0
        __STDC_CONSTANT_MACROS __STDC_FORMAT_MACROS __STDC_LIMIT_MACROS)
    target_compile_options(jce_bgfx_browser PRIVATE --use-port=emdawnwebgpu -msimd128 -O1)
    target_link_options(jce_bgfx_browser INTERFACE
        --use-port=emdawnwebgpu -sASYNCIFY=1 -sASYNCIFY_STACK_SIZE=131072)
endfunction()
