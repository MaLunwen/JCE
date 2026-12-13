# compile_shaders.cmake
#
# bgfx shader compilation utilities for JCE.
# Provides jce_compile_shaders() for CMakeLists.txt integration.
#
# Scans a directory for vs_*.sc / fs_*.sc / cs_*.sc files and compiles
# each with bgfx shaderc to four API profiles:
#
#   D3D11      (vs_5_0 / ps_5_0)
#   Vulkan     (spirv)
#   OpenGL     (120)
#   OpenGL ES  (300_es)
#
# Output: {name}_{profile}.bin  (e.g. vs_color_dx11.bin)
#
# Requires: bgfx Conan package with tools=True  (provides shaderc).
#           find_package(bgfx) must be called before this function.
#
# Usage:
#   include(tools/compile_shaders.cmake)
#   jce_compile_shaders(
#       TARGET        CompileShaders
#       SHADER_DIR    ${CMAKE_CURRENT_SOURCE_DIR}/main/native/shaders
#       OUTPUT_DIR    ${CMAKE_CURRENT_BINARY_DIR}/generated/assets/shaders
#       OUT_FILES_VAR COMPILED_SHADER_FILES
#   )

include("${CMAKE_CURRENT_LIST_DIR}/shader_stock_policy.cmake")

function(jce_compile_shaders)
    cmake_parse_arguments(ARG "REQUIRED;STOCK"
        "TARGET;SHADER_DIR;VARYING_DEF;OUTPUT_DIR;OUT_FILES_VAR"
        "INCLUDE_DIRS" ${ARGN})

    # ── defaults ──────────────────────────────────────────────────
    if(NOT ARG_VARYING_DEF)
        set(ARG_VARYING_DEF "varying.def.sc")
    endif()

    # ── validation ────────────────────────────────────────────────
    foreach(_req TARGET SHADER_DIR OUTPUT_DIR)
        if(NOT ARG_${_req})
            message(FATAL_ERROR
                "jce_compile_shaders: ${_req} is required")
        endif()
    endforeach()

    if(ARG_STOCK)
        jce_shader_stock_policy_identity(_stock_policy _stock_digest)
    endif()

    # ── locate shaderc ────────────────────────────────────────────
    # Priority order:
    #   1. $ENV{JCE_SHADERC_EXECUTABLE}  — environment variable (CI / shell)
    #   2. JCE_SHADERC_EXECUTABLE        — CMake cache variable (-D flag)
    #   3. Conan package folder candidates
    # If none is found, emit a WARNING and skip shader custom commands so
    # that a pre-baked pak can still link the editor without re-compiling
    # shaders.  Do NOT FATAL_ERROR — shipped paks keep working.
    if(DEFINED ENV{JCE_SHADERC_EXECUTABLE} AND EXISTS "$ENV{JCE_SHADERC_EXECUTABLE}")
        set(_shaderc "$ENV{JCE_SHADERC_EXECUTABLE}")
    elseif(JCE_SHADERC_EXECUTABLE AND EXISTS "${JCE_SHADERC_EXECUTABLE}")
        set(_shaderc "${JCE_SHADERC_EXECUTABLE}")
    else()
        # Try Release package folder first (typical native build),
        # then Debug package folder (when CMAKE_BUILD_TYPE=Debug),
        # then the Debug build-tree location (Conan keeps shaderc only there).
        set(_shaderc_candidates
            "${bgfx_PACKAGE_FOLDER_RELEASE}/bin/shaderc${CMAKE_EXECUTABLE_SUFFIX}"
            "${bgfx_PACKAGE_FOLDER_DEBUG}/bin/shaderc${CMAKE_EXECUTABLE_SUFFIX}"
            "${bgfx_PACKAGE_FOLDER_DEBUG}/../b/build/Debug/cmake/bgfx/shaderc${CMAKE_EXECUTABLE_SUFFIX}"
            "${bgfx_PACKAGE_FOLDER_RELEASE}/../b/build/Release/cmake/bgfx/shaderc${CMAKE_EXECUTABLE_SUFFIX}")
        set(_shaderc "")
        foreach(_c IN LISTS _shaderc_candidates)
            if(_c AND EXISTS "${_c}")
                set(_shaderc "${_c}")
                break()
            endif()
        endforeach()
    endif()
    if(NOT _shaderc OR NOT EXISTS "${_shaderc}" OR IS_DIRECTORY "${_shaderc}")
        if(ARG_REQUIRED)
            message(FATAL_ERROR
                "shaderc not found; ${ARG_TARGET} requires project shader "
                "compilation. Set JCE_SHADERC_EXECUTABLE to a host shaderc.")
        endif()
        message(WARNING
            "shaderc not found — shader rebuilds disabled.\n"
            "Pre-baked pak shaders are still usable.\n"
            "To enable shader compilation set one of:\n"
            "  env  JCE_SHADERC_EXECUTABLE=/path/to/shaderc${CMAKE_EXECUTABLE_SUFFIX}\n"
            "  cmake -DJCE_SHADERC_EXECUTABLE=/path/to/shaderc${CMAKE_EXECUTABLE_SUFFIX}\n"
            "Or ensure bgfx is built with tools=True.")
        # Create an empty no-op target so callers that add_dependencies on
        # ARG_TARGET still configure cleanly.
        if(NOT TARGET ${ARG_TARGET})
            add_custom_target(${ARG_TARGET})
        endif()
        return()
    endif()

    # Every built-in family selects the same native executable. Reuse a
    # successful admission only inside this configure; never cache a failure.
    get_filename_component(_shaderc_path "${_shaderc}" ABSOLUTE)
    file(TIMESTAMP "${_shaderc_path}" _shaderc_mtime UTC)
    file(SIZE "${_shaderc_path}" _shaderc_size)
    string(SHA256 _probe_id "${_shaderc_path}|${_shaderc_mtime}|${_shaderc_size}|${CMAKE_CURRENT_BINARY_DIR}|$ENV{PATH}|$ENV{LD_LIBRARY_PATH}|$ENV{DYLD_LIBRARY_PATH}")
    get_property(_shaderc_ok GLOBAL PROPERTY "JCE_SHADERC_RUNS_${_probe_id}")
    set(_shaderc_probe_result 0)
    if(NOT _shaderc_ok)
        execute_process(
            COMMAND "${_shaderc}" --version
            RESULT_VARIABLE _shaderc_probe_result
            OUTPUT_QUIET
            ERROR_QUIET
            TIMEOUT 30)
        if(_shaderc_probe_result STREQUAL "0")
            set_property(GLOBAL PROPERTY "JCE_SHADERC_RUNS_${_probe_id}" TRUE)
        endif()
    endif()
    if(NOT _shaderc_probe_result STREQUAL "0")
        if(ARG_REQUIRED)
            message(FATAL_ERROR
                "shaderc exists but cannot execute on this build host: ${_shaderc}. "
                "Cross builds require a native host shaderc.")
        endif()
        message(WARNING
            "shaderc exists but cannot execute on this build host: ${_shaderc}; "
            "shader rebuilds disabled.")
        if(NOT TARGET ${ARG_TARGET})
            add_custom_target(${ARG_TARGET})
        endif()
        return()
    endif()

    # ── bgfx shader include path ──────────────────────────────────
    if(NOT BGFX_SHADER_INCLUDE_PATH)
        message(FATAL_ERROR
            "BGFX_SHADER_INCLUDE_PATH not set.\n"
            "Ensure find_package(bgfx) was called before "
            "jce_compile_shaders().")
    endif()

    set(_varying "${ARG_SHADER_DIR}/${ARG_VARYING_DEF}")
    if(NOT EXISTS "${_varying}")
        message(FATAL_ERROR
            "jce_compile_shaders: varying definition not found: ${_varying}")
    endif()

    set(_include_dirs "${BGFX_SHADER_INCLUDE_PATH}" ${ARG_INCLUDE_DIRS})
    list(REMOVE_DUPLICATES _include_dirs)
    set(_include_args)
    set(_lint_include_args)
    set(_include_inputs)
    foreach(_include_dir IN LISTS _include_dirs)
        if(NOT IS_DIRECTORY "${_include_dir}")
            message(FATAL_ERROR
                "jce_compile_shaders: include directory not found: "
                "${_include_dir}")
        endif()
        list(APPEND _include_args -i "${_include_dir}")
        list(APPEND _lint_include_args --include-dir "${_include_dir}")
        file(GLOB_RECURSE _dir_include_inputs CONFIGURE_DEPENDS
            "${_include_dir}/*.sh" "${_include_dir}/*.sc")
        list(APPEND _include_inputs ${_dir_include_inputs})
    endforeach()

    # ── cross-backend portability lint ────────────────────────────
    # tools/shader_lint.py bans constructs that COMPILE on every bgfx
    # profile but mean different things per backend (raw multi-arg
    # matrix constructors pack rows on HLSL / columns on GLSL; matrix
    # '*' is component-wise on HLSL) — the class of bug where fs_pbr's
    # mat3(T,B,N) TBN was transposed on OpenGL/WASM only and every
    # light pool rendered cut in half. A finding fails the build BEFORE
    # any shaderc invocation. Skipped with a warning when no Python is
    # available (matches the shaderc-missing policy above).
    set(_lint_stamp "")
    find_program(JCE_SHADER_LINT_PYTHON NAMES python3 python py)
    if(JCE_SHADER_LINT_PYTHON)
        set(_lint_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/shader_lint.py")
        file(GLOB_RECURSE _lint_inputs CONFIGURE_DEPENDS
            "${ARG_SHADER_DIR}/*.sc"
            "${ARG_SHADER_DIR}/*.sh")
        set(_lint_stamp
            "${CMAKE_BINARY_DIR}/shader_lint/${ARG_TARGET}.stamp")
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/shader_lint")
        add_custom_command(
            OUTPUT  "${_lint_stamp}"
            COMMAND "${JCE_SHADER_LINT_PYTHON}" "${_lint_script}"
                    --quiet ${_lint_include_args} "${ARG_SHADER_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_lint_stamp}"
            DEPENDS ${_lint_inputs} ${_include_inputs} "${_lint_script}"
            COMMENT "ShaderLint: ${ARG_TARGET}"
            VERBATIM)
        set(_lint_target "${ARG_TARGET}_lint")
        add_custom_target(${_lint_target} DEPENDS "${_lint_stamp}")
    else()
        message(WARNING
            "shader_lint skipped — no python interpreter found. "
            "Cross-backend shader portability is NOT being checked.")
    endif()

    # ── enumerate shader sources ──────────────────────────────────
    file(GLOB _sources CONFIGURE_DEPENDS
        "${ARG_SHADER_DIR}/vs_*.sc"
        "${ARG_SHADER_DIR}/fs_*.sc"
        "${ARG_SHADER_DIR}/cs_*.sc")

    # CMake 3.20's IDE generators do not accept DEPFILE. Keep their
    # dependency scheduling conservative; the per-shader cache remains precise.
    set(_supports_depfile FALSE)
    if(CMAKE_GENERATOR MATCHES "Ninja|Makefiles" OR
       (CMAKE_VERSION VERSION_GREATER_EQUAL 3.21 AND
        CMAKE_GENERATOR MATCHES "Visual Studio|Xcode"))
        set(_supports_depfile TRUE)
    endif()
    if(NOT _supports_depfile)
        file(GLOB_RECURSE _fallback_inputs CONFIGURE_DEPENDS
            "${ARG_SHADER_DIR}/*.sh" "${ARG_SHADER_DIR}/*.sc")
        list(APPEND _fallback_inputs ${_include_inputs})
    endif()

    if(NOT _sources)
        message(WARNING
            "jce_compile_shaders: no .sc files found in "
            "${ARG_SHADER_DIR}")
    endif()

    # ── profile table ─────────────────────────────────────────────
    #  suffix    platform   profile
    # essl1 = OpenGL ES 2.0 / WebGL 1.0 (P3-34).  Most modern shaders
    # cannot target it (no derivatives without ext, no MRT, no instancing,
    # no SSBO, no compute) — entries in the allowlist below are limited
    # to a hand-vetted basic-rendering subset.  Other profiles continue
    # to compile every shader.
    set(_suffixes  dx11     spv    glsl  essl    essl1   mtl)
    # shaderc defines BGFX_SHADER_LANGUAGE_SPIRV only on its SPIR-V ports.
    # Use Apple's target macros for the native GL and Metal variants only.
    if(JCE_PLATFORM_IOS OR CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(_platforms windows linux linux ios ios ios)
    elseif(JCE_PLATFORM_MACOS OR APPLE)
        set(_platforms windows linux osx android android osx)
    else()
        set(_platforms windows linux linux android android osx)
    endif()
    set(_profiles  s_5_0    spirv  120   300_es  100_es  metal)

    # WGSL remains opt-in while the WebGPU runtime is being integrated.
    # shaderc's Windows platform macros select its HLSL-to-Tint input.
    if("wgsl" IN_LIST JCE_SHADER_PROFILES)
        list(APPEND _suffixes wgsl)
        list(APPEND _platforms windows)
        list(APPEND _profiles wgsl)
    endif()

    list(LENGTH _suffixes _num_profiles)
    math(EXPR _max_idx "${_num_profiles} - 1")

    # JCE_SHADER_PROFILES (parent scope, set by top-level CMakeLists)
    # may restrict the set of suffixes we compile for.  Empty/unset =
    # compile every profile (legacy behaviour).
    set(_profile_filter "${JCE_SHADER_PROFILES}")

    # GLES2 / WebGL1 shader allowlist — only these names are compiled
    # for the essl1 profile.  Keep this in sync with what the renderer
    # actually needs on legacy mobile / WebGL1 backends.  Override from
    # the parent scope by setting JCE_SHADER_GLES2_ALLOWLIST.
    if(NOT DEFINED JCE_SHADER_GLES2_ALLOWLIST)
        set(JCE_SHADER_GLES2_ALLOWLIST
            vs_color fs_color
            vs_textured fs_textured
            fs_text_sdf
            vs_mesh fs_mesh
            vs_grid fs_grid
            vs_sky  fs_sky
            vs_imgui fs_imgui
            vs_postfx fs_chromatic fs_grayscale fs_vignette fs_tonemap)
            # fs_composite is NOT in the essl1 allowlist: it uses SAMPLER3D /
            # texture3D for the 3D-LUT colour grade, which are absent from
            # GLSL ES 1.00 (essl1/100_es).  The LUT grade is a non-trivial
            # feature that cannot be expressed in GLES2 anyway.
    endif()

    # Ensure output directory exists.
    set(_shader_work_dir "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${ARG_TARGET}.shaderdeps")
    file(MAKE_DIRECTORY "${ARG_OUTPUT_DIR}" "${_shader_work_dir}")

    # ── per-shader, per-profile custom commands ───────────────────
    set(_all_outputs "")

    foreach(_src IN LISTS _sources)
        get_filename_component(_name "${_src}" NAME_WE)

        # Determine shader type from filename prefix.
        if(_name MATCHES "^vs_")
            set(_type "vertex")
        elseif(_name MATCHES "^fs_")
            set(_type "fragment")
        elseif(_name MATCHES "^cs_")
            set(_type "compute")
        else()
            continue()
        endif()

        foreach(_idx RANGE 0 ${_max_idx})
            list(GET _suffixes  ${_idx} _suffix)
            list(GET _platforms ${_idx} _platform)
            list(GET _profiles  ${_idx} _profile)

            # Skip profiles not requested for this build's target platform.
            if(_profile_filter)
                if(NOT _suffix IN_LIST _profile_filter)
                    continue()
                endif()
            endif()

            # dx11/HLSL requires the DirectX shader compiler (DXC) which is
            # only available on Windows hosts.  Skip on macOS/Linux hosts.
            if(_suffix STREQUAL "dx11" AND NOT CMAKE_HOST_WIN32)
                continue()
            endif()

            # Only built-in stock opts into the declared compatibility subset.
            # Custom/SDK shader names are never filtered through the catalogue.
            if(ARG_STOCK)
                jce_shader_stock_admit(_stock_admitted "${_name}" "${_type}" "${_suffix}")
                if(NOT _stock_admitted)
                    continue()
                endif()
            endif()
            if(_suffix STREQUAL "essl1")
                # Preserve the existing full/default GLES2 command policy.
                # Compatibility stock uses its catalogue; compatibility custom
                # graphics remain unrestricted rather than inheriting stock names.
                if(NOT JCE_SHADER_COMPATIBILITY AND NOT _name IN_LIST JCE_SHADER_GLES2_ALLOWLIST)
                    continue()
                endif()
                if(_type STREQUAL "compute")
                    continue()
                endif()
            endif()

            # Compute shaders need compute-capable profile versions: GLSL 4.30
            # (ARB_compute_shader) / ESSL 3.10.  The vertex/fragment baselines
            # (120 / 300_es) predate compute; shaderc still EMITS a blob for
            # them (`#version 120` + SSBO/barrier/local_size), which then
            # silently fails glCompileShader at RUNTIME — bgfx's handle-level
            # create still "succeeds", so every dispatch becomes a no-op and
            # each GPU-driven feature (foliage cull, Hi-Z, GPU scene) reads
            # back zeros on OpenGL while D3D/Vulkan work.  (Root-caused via
            # RenderDoc + the compiled blob's `#version 120` header.)
            if(_type STREQUAL "compute")
                if(_suffix STREQUAL "glsl")
                    set(_profile "430")
                elseif(_suffix STREQUAL "essl")
                    set(_profile "310_es")
                endif()
            endif()

            set(_out "${ARG_OUTPUT_DIR}/${_name}_${_suffix}.bin")
            # Modern stock retains its existing palette and command identity.
            # Compatibility shader bodies must select a capability-qualified
            # palette; 128 mat4 exceeds the GL 2.1 minimum uniform budget.
            set(_shader_defines "BGFX_CONFIG_MAX_BONES=128")
            # bgfx does not advertise 2D array textures on Emscripten.
            # Leaving the cookie sampler active aliases sampler unit zero.
            if(EMSCRIPTEN AND ARG_STOCK AND _suffix STREQUAL "essl" AND
               _name MATCHES "^fs_(pbr($|_)|classic_lit$|material_unlit$|graph_template$)")
                string(APPEND _shader_defines ";JCE_PBR_NO_COOKIE_ARRAY=1")
            endif()
            if(JCE_SHADER_COMPATIBILITY AND NOT _type STREQUAL "compute" AND
               (_suffix STREQUAL "glsl" OR _suffix STREQUAL "essl" OR
                _suffix STREQUAL "essl1"))
                string(APPEND _shader_defines ";JCE_SHADER_COMPATIBILITY=1")
                if(ARG_STOCK AND _suffix STREQUAL "glsl" AND _profile STREQUAL "120")
                    if(_name STREQUAL "fs_pbr" OR _name STREQUAL "fs_pbr_noshadow")
                        string(APPEND _shader_defines ";JCE_PBR_GL21_STOCK=1")
                    elseif(_name STREQUAL "fs_composite")
                        string(APPEND _shader_defines ";JCE_POSTFX_GL21_STOCK=1")
                    elseif(_name STREQUAL "fs_sky")
                        string(APPEND _shader_defines ";JCE_SKY_GL21_STOCK=1")
                    endif()
                endif()
            endif()

            set(_depfile "${_shader_work_dir}/${_name}_${_suffix}.d")
            set(_depfile_args)
            set(_finish_depfile)
            set(_extra_flags)
            set(_compiler_output "${_out}")
            set(_prepare_output)
            set(_shader_command "${_shaderc}")
            set(_cache_dependencies "${_shaderc}")
            if(_supports_depfile)
                set(_depfile_args DEPFILE "${_depfile}")
            endif()
            if(JCE_SHADER_LINT_PYTHON)
                set(_cache_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/shader_cache.py")
                set(_cache_lock "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/build/cache_lock.py")
                if(NOT DEFINED JCE_SHADER_CACHE_DIR)
                    if(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../engine/CMakeLists.txt")
                        set(_cache_default "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../build/shader-cache")
                    else()
                        set(_cache_default "${CMAKE_BINARY_DIR}/shader-cache")
                    endif()
                    set(JCE_SHADER_CACHE_DIR "${_cache_default}"
                        CACHE PATH "First-party content-addressed shader cache")
                endif()
                set(_shader_command "${JCE_SHADER_LINT_PYTHON}" "${_cache_script}"
                    --compiler "${_shaderc}" --cache "${JCE_SHADER_CACHE_DIR}"
                    --depfile "${_depfile}" --)
                list(APPEND _cache_dependencies "${_cache_script}" "${_cache_lock}" "${_lint_script}")
            else()
                # Stage native output too: shaderc may truncate an existing file
                # before reporting an error. Only publish after successful exit.
                set(_normalizer "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/shader_depfile.cmake")
                list(APPEND _cache_dependencies "${_normalizer}")
                set(_compiler_output "${_depfile}.bin")
                set(_prepare_output COMMAND "${CMAKE_COMMAND}" -E rm -f
                    "${_compiler_output}" "${_compiler_output}.d")
                set(_extra_flags --depends)
                set(_finish_depfile COMMAND "${CMAKE_COMMAND}" "-DOUTPUT=${_out}"
                    "-DSTAGED=${_compiler_output}" "-DDEPFILE_PATH=${_depfile}"
                    "-DSOURCE=${_src}" "-DVARYING=${_varying}" -P "${_normalizer}")
            endif()

            add_custom_command(
                OUTPUT  "${_out}"
                ${_prepare_output}
                COMMAND ${_shader_command}
                        -f "${_src}"
                        -o "${_compiler_output}"
                        --type "${_type}"
                        --platform "${_platform}"
                        -p "${_profile}"
                        --varyingdef "${_varying}"
                        ${_include_args}
                        --define "${_shader_defines}"
                        # -O 3.  Passing NO -O is not the same as -O 0: shaderc
                        # takes a different path entirely, and on HLSL that path
                        # keeps debug information -- fs_pbr is 416168 bytes with
                        # no flag and 203160 with any level from 0 to 3.  Every
                        # engine shader on every backend went through the
                        # no-flag path.
                        #
                        # MEASURED BEFORE CHANGING, because a compiler flag is a
                        # claim about frame time and the driver recompiles the
                        # bytecode anyway, so a size difference is not by itself
                        # a performance difference:
                        #   compiles ... 530 of 530, all five profiles, 0 failed
                        #   OpenGL ..... pixel-identical, 0 differing pixels
                        #   D3D11 ...... max 1/255 on a handful of pixels, 0
                        #                above 2 (float reassociation)
                        #   GPU time ... graveyard at 2x render scale, D3D11,
                        #                seven interleaved samples each:
                        #                6.01 ms -> 5.50 ms, and the spread
                        #                narrows from 5.0-7.9 to 5.1-5.8
                        -O 3 ${_extra_flags}
                ${_finish_depfile}
                ${_depfile_args}
                DEPENDS "${_src}" "${_varying}" ${_lint_target}
                        ${_fallback_inputs} ${_cache_dependencies}
                COMMENT "Shader: ${_name} (${_suffix})"
                VERBATIM)

            list(APPEND _all_outputs "${_out}")
        endforeach()
    endforeach()

    # ── custom target ─────────────────────────────────────────────
    add_custom_target(${ARG_TARGET} DEPENDS ${_all_outputs})
    set_property(TARGET ${ARG_TARGET} PROPERTY JCE_SHADER_RULES_CONFIGURED TRUE)

    # ── return output list to caller ──────────────────────────────
    if(ARG_OUT_FILES_VAR)
        set(${ARG_OUT_FILES_VAR} ${_all_outputs} PARENT_SCOPE)
    endif()
endfunction()
