# JCESDKHelpers.cmake
#
# Convenience helpers exposed to end-user projects that consume the
# pre-built JCE SDK via `find_package(JCE REQUIRED)`.
#
# Shipped to <sdk>/lib/cmake/JCE/ and auto-included by JCEConfig.cmake.
#
# Public:
#   jce_shader_profiles(<out-var>)
#   jce_shader_pak_exclude_flags(<out-var> [PROFILES <p> [<p>...]])
#   jce_add_project_shaders(TARGET <target> SOURCE_DIR <dir>
#       OUTPUT_DIR <dir> VARYING_DEF <file> [INCLUDE_DIRS <dir> ...]
#       [PROFILES <suffix> ...] [OUT_FILES_VAR <var>])
#
#   jce_target_embed_pak(<target>
#       RESOURCE_DIRS  <dir> [<dir>...]
#       [PAK_FILE      <path>]                  # default: <bin>/<target>_assets.pak
#       [SYMBOL_PREFIX <symbol>]                # default: assets_pak_data
#       [EXCLUDE_SEGMENTS <seg> [<seg>...]]
#       [STRIP_DEBUG_PATHS])
#
# Links editor-prebuilt assets into <target> when
# `JCE_PROJECT_PREBUILT_ASSETS_PAK` (Web), `JCE_PROJECT_PREBUILT_ASSETS_OBJ`, `JCE_PROJECT_PREBUILT_ASSETS_ASM`, or
# `JCE_PROJECT_PREBUILT_ASSETS_C` is set.  Manual SDK consumers can still
# provide `${JCE_PAK_EXECUTABLE}` and let this helper pack resource dirs.
#
# The packer produces the archive; the shared host binary wrapper emits
# a COFF object (MSVC) or preprocessed assembly (GNU/Clang/Apple).
#
# The embedded symbols are: <SYMBOL_PREFIX> (uint8_t[]) and
# <SYMBOL_PREFIX>_size (size_t).  The engine's bootstrap looks for
# assets_pak_data / assets_pak_data_size by default.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/JCESDKTarget.cmake")

# The SDK and engine share the same optional linker-map layout. A target
# index pairs artifacts with their actual CMake targets even when OUTPUT_NAME,
# the target directory, or a multi-configuration generator changes the path.
option(JCE_EMIT_LINK_MAP "Emit target linker maps and a binary inventory index" OFF)
function(jce_emit_link_map tgt)
    if(NOT JCE_EMIT_LINK_MAP AND NOT "${ARGV1}" STREQUAL "REQUIRED")
        return()
    endif()
    get_target_property(_map "${tgt}" JCE_BINARY_MAP)
    if(_map)
        return()
    endif()
    set(_dir "${CMAKE_BINARY_DIR}/reports")
    if(CMAKE_CONFIGURATION_TYPES)
        foreach(_cfg IN LISTS CMAKE_CONFIGURATION_TYPES)
            file(MAKE_DIRECTORY "${_dir}/${_cfg}")
        endforeach()
        string(APPEND _dir "/$<CONFIG>")
    else()
        file(MAKE_DIRECTORY "${_dir}")
    endif()
    set(_map "${_dir}/${tgt}.map")
    if(MSVC)
        target_link_options("${tgt}" PRIVATE "/MAP:${_map}")
    elseif(APPLE)
        target_link_options("${tgt}" PRIVATE "LINKER:-map,${_map}")
    else()
        target_link_options("${tgt}" PRIVATE "LINKER:-Map=${_map}")
    endif()
    set_property(TARGET "${tgt}" PROPERTY JCE_BINARY_MAP "${_map}")
endfunction()

function(_jce_list_size_targets dir)
    get_property(_targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_target IN LISTS _targets)
        get_target_property(_type "${_target}" TYPE)
        if(_type MATCHES "^(EXECUTABLE|SHARED_LIBRARY|MODULE_LIBRARY|STATIC_LIBRARY)$")
            set(_map "")
            if(NOT _type STREQUAL "STATIC_LIBRARY")
                jce_emit_link_map("${_target}")
                get_target_property(_map "${_target}" JCE_BINARY_MAP)
            endif()
            set_property(GLOBAL APPEND_STRING PROPERTY JCE_BINARY_INDEX_ROWS
                "${_target}\t${_type}\t$<TARGET_FILE:${_target}>\t${_map}\n")
        endif()
    endforeach()
    get_property(_children DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(_child IN LISTS _children)
        _jce_list_size_targets("${_child}")
    endforeach()
endfunction()

function(_jce_write_size_index)
    _jce_list_size_targets("${CMAKE_SOURCE_DIR}")
    get_property(_rows GLOBAL PROPERTY JCE_BINARY_INDEX_ROWS)
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/reports/size-targets-$<CONFIG>.tsv" CONTENT "${_rows}")
endfunction()
if(JCE_EMIT_LINK_MAP)
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _jce_write_size_index)
endif()

# Language activation belongs to directory scope, never a helper function.
# Prebuilt assembly and generated PAK/bundle wrappers share this requirement.
if(NOT MSVC AND NOT EMSCRIPTEN)
	enable_language(ASM)
endif()

# One binary-to-native-object contract for archives and bundles.
function(_jce_target_embed_binary TARGET INPUT SYMBOL OUTPUT)
	if(NOT JCE_BIN2OBJ_EXECUTABLE)
		message(FATAL_ERROR "Binary embedding requires JCE_BIN2OBJ_EXECUTABLE.")
	endif()
	set(_arch_flags)
	if(MSVC)
		set(_fmt "coff")
		_jce_msvc_coff_arch(_arch)
		list(APPEND _arch_flags --arch "${_arch}")
	else()
		set(_fmt "asm")
	endif()
	add_custom_command(
		OUTPUT "${OUTPUT}"
		COMMAND "${JCE_BIN2OBJ_EXECUTABLE}"
			--input "${INPUT}" --symbol "${SYMBOL}"
			--output "${OUTPUT}" --format "${_fmt}" ${_arch_flags}
		DEPENDS "${JCE_BIN2OBJ_EXECUTABLE}" "${INPUT}"
		COMMENT "Embedding ${INPUT} -> ${SYMBOL}"
		VERBATIM)
	set_source_files_properties("${OUTPUT}" PROPERTIES GENERATED TRUE)
	if(MSVC)
		set_source_files_properties("${OUTPUT}" PROPERTIES EXTERNAL_OBJECT TRUE)
	else()
		set_source_files_properties("${OUTPUT}" PROPERTIES OBJECT_DEPENDS "${INPUT}")
	endif()
	target_sources(${TARGET} PRIVATE "${OUTPUT}")
endfunction()

# ------------------------------------------------------------------ #
# jce_shader_profiles(<out-var>)                                      #
#                                                                     #
# THE per-platform bgfx shader-profile matrix.  Single definition:    #
# the in-tree engine build includes this file for it, and an          #
# out-of-tree `find_package(JCE)` consumer gets it because this file  #
# is what the SDK installs next to JCEConfig.cmake.  Keeping two      #
# copies drifted before (the SDK's unknown-platform fallback still    #
# listed `essl1`, which the runtime can never load).                  #
#                                                                     #
# Compile (and pak) only the bgfx renderer back-ends the target       #
# platform can actually load: saves compile time and keeps a shipped  #
# .pak slim (e.g. no Metal binaries in a Windows build).              #
#                                                                     #
# The in-tree build sets JCE_PLATFORM_*; a standalone SDK consumer    #
# never processes the engine's root CMakeLists and therefore has only #
# the stock CMake platform variables.  Both arms must answer the      #
# same — that is the point of having one function.                    #
# ------------------------------------------------------------------ #
function(jce_shader_profiles OUT_VAR)
	if(JCE_PLATFORM_WINDOWS)
		set(_plat windows)
	elseif(JCE_PLATFORM_IOS)
		set(_plat ios)
	elseif(JCE_PLATFORM_MACOS)
		set(_plat macos)
	elseif(JCE_PLATFORM_ANDROID)
		set(_plat android)
	elseif(JCE_PLATFORM_WEB)
		set(_plat web)
	elseif(JCE_PLATFORM_LINUX)
		set(_plat linux)
	elseif(EMSCRIPTEN)
		set(_plat web)
	elseif(ANDROID)
		set(_plat android)
	elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
		set(_plat ios)
	elseif(APPLE)
		set(_plat macos)
	elseif(WIN32)
		set(_plat windows)
	elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
		set(_plat linux)
	else()
		set(_plat other)
	endif()

	if(_plat STREQUAL "windows")
		set(_profiles dx11 spv glsl)
	elseif(_plat STREQUAL "macos" OR _plat STREQUAL "ios")
		if(_plat STREQUAL "ios")
			set(_profiles mtl spv essl)
		else()
			set(_profiles mtl spv glsl)
		endif()
		# A consumer cannot add a fallback absent from the producer's stock.
		# SDKs predating profile metadata shipped only Metal and SPIR-V.
		if(DEFINED JCE_SDK_SHADER_PROFILES)
			foreach(_profile IN LISTS _profiles)
				if(NOT _profile IN_LIST JCE_SDK_SHADER_PROFILES)
					list(REMOVE_ITEM _profiles "${_profile}")
				endif()
			endforeach()
			if(NOT _profiles)
				message(FATAL_ERROR "No matching Apple shader profiles in this JCE SDK")
			endif()
		elseif(DEFINED JCE_SDK_TARGET_SYSTEM OR TARGET JCE::JCE)
			set(_profiles mtl spv)
		endif()
	elseif(_plat STREQUAL "android")
		# NOTE: no essl1 — the runtime shader loader (jce_shaders.c
		# shader_suffix) maps BGFX_RENDERER_TYPE_OPENGLES to "essl"
		# unconditionally, so essl1 binaries were built + PAKed but
		# never loadable (dead .pak weight).  If a real GLES2 tier is
		# ever wanted, add a caps-based suffix pick there first.
		set(_profiles essl spv)
	elseif(_plat STREQUAL "web")
		# NOTE: no essl1 — see the Android note above (never loaded).
		set(_profiles essl)
		if(JCE_WEBGPU_BROWSER OR JCE_SDK_WEBGPU_BROWSER)
			list(APPEND _profiles wgsl)
		endif()
	elseif(_plat STREQUAL "linux")
		set(_profiles spv glsl)
	else()
		# Unknown platform: keep every *loadable* profile.  essl1 is
		# excluded here too, for the reason spelled out above.
		set(_profiles dx11 spv glsl essl mtl)
	endif()

	set(${OUT_VAR} ${_profiles} PARENT_SCOPE)
endfunction()

# ------------------------------------------------------------------ #
# jce_shader_pak_exclude_flags(<out-var> [PROFILES <p> [<p>...]])     #
#                                                                     #
# Turn a profile selection into the `--exclude-suffix _<sfx>.bin`     #
# flags jce_pak needs, so neither a stale binary left in a shared     #
# output dir by a previous build for another platform, nor an SDK     #
# resource tree that ships every platform's precompiled variant, ends #
# up inside the .pak.  PROFILES defaults to jce_shader_profiles().    #
# ------------------------------------------------------------------ #
function(jce_shader_pak_exclude_flags OUT_VAR)
	cmake_parse_arguments(SX "" "" "PROFILES" ${ARGN})

	# Every suffix jce_compile_shaders can emit (tools/compile_shaders.cmake).
	set(_all_profiles dx11 spv glsl essl essl1 mtl wgsl)

	# An explicitly passed but EMPTY profile list means "exclude every
	# backend"; only an absent PROFILES keyword falls back to the matrix.
	if(SX_PROFILES OR "PROFILES" IN_LIST SX_KEYWORDS_MISSING_VALUES)
		set(_profiles ${SX_PROFILES})
	else()
		jce_shader_profiles(_profiles)
	endif()

	set(_flags)
	foreach(_p IN LISTS _all_profiles)
		if(NOT _p IN_LIST _profiles)
			list(APPEND _flags --exclude-suffix "_${_p}.bin")
		endif()
	endforeach()

	set(${OUT_VAR} ${_flags} PARENT_SCOPE)
endfunction()

# ------------------------------------------------------------------ #
# jce_add_project_shaders(...)                                       #
#                                                                     #
# Project shaders use the engine's exact shaderc/profile/lint path.   #
# The output stays a normal project asset and is never linked into    #
# the engine library. Missing compiler/include inputs are fatal: an   #
# executable with silently absent project shaders is not releasable.  #
# ------------------------------------------------------------------ #
function(jce_add_project_shaders)
	cmake_parse_arguments(PS ""
		"TARGET;SOURCE_DIR;OUTPUT_DIR;VARYING_DEF;OUT_FILES_VAR"
		"INCLUDE_DIRS;PROFILES" ${ARGN})
	foreach(_required TARGET SOURCE_DIR OUTPUT_DIR VARYING_DEF)
		if(NOT PS_${_required})
			message(FATAL_ERROR
				"jce_add_project_shaders: ${_required} is required.")
		endif()
	endforeach()
	if(TARGET ${PS_TARGET})
		message(FATAL_ERROR
			"jce_add_project_shaders: target '${PS_TARGET}' already exists.")
	endif()
	if(NOT IS_DIRECTORY "${PS_SOURCE_DIR}")
		message(FATAL_ERROR
			"jce_add_project_shaders: SOURCE_DIR not found: ${PS_SOURCE_DIR}")
	endif()
	if(NOT EXISTS "${PS_SOURCE_DIR}/${PS_VARYING_DEF}")
		message(FATAL_ERROR
			"jce_add_project_shaders: VARYING_DEF not found: "
			"${PS_SOURCE_DIR}/${PS_VARYING_DEF}")
	endif()

	if(NOT BGFX_SHADER_INCLUDE_PATH AND JCE_BGFX_SHADER_INCLUDE_PATH)
		set(BGFX_SHADER_INCLUDE_PATH "${JCE_BGFX_SHADER_INCLUDE_PATH}")
	endif()
	if(NOT BGFX_SHADER_INCLUDE_PATH)
		message(FATAL_ERROR
			"jce_add_project_shaders: BGFX shader ABI include path is unavailable.")
	endif()

	set(_compile_module
		"${CMAKE_CURRENT_FUNCTION_LIST_DIR}/JCECompileShaders.cmake")
	if(NOT EXISTS "${_compile_module}")
		set(_compile_module
			"${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/compile_shaders.cmake")
	endif()
	if(NOT EXISTS "${_compile_module}")
		message(FATAL_ERROR
			"jce_add_project_shaders: compile module is unavailable.")
	endif()
	include("${_compile_module}")
	set(_project_include_dirs ${PS_INCLUDE_DIRS})
	if(JCE_SHADER_INCLUDE_PATH)
		list(APPEND _project_include_dirs "${JCE_SHADER_INCLUDE_PATH}")
	elseif(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../engine/shaders/include")
		list(APPEND _project_include_dirs
			"${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../engine/shaders/include")
	endif()

	if(PS_PROFILES)
		set(JCE_SHADER_PROFILES ${PS_PROFILES})
	elseif(NOT JCE_SHADER_PROFILES)
		jce_shader_profiles(JCE_SHADER_PROFILES)
	endif()
	jce_compile_shaders(
		REQUIRED
		TARGET        ${PS_TARGET}
		SHADER_DIR    "${PS_SOURCE_DIR}"
		VARYING_DEF   "${PS_VARYING_DEF}"
		OUTPUT_DIR    "${PS_OUTPUT_DIR}"
		INCLUDE_DIRS  ${_project_include_dirs}
		OUT_FILES_VAR _project_shader_outputs)
	set_property(TARGET ${PS_TARGET} PROPERTY
		JCE_PROJECT_SHADER_OUTPUTS "${_project_shader_outputs}")
	if(PS_OUT_FILES_VAR)
		set(${PS_OUT_FILES_VAR} ${_project_shader_outputs} PARENT_SCOPE)
	endif()
endfunction()

# ------------------------------------------------------------------ #
# jce_configure_application_target(<target>)                           #
#                                                                     #
# Apply the portable shipping policy to an SDK-consumer executable.   #
# `dist` is a JCE variant layered on top of CMake Release, so checking #
# CMAKE_BUILD_TYPE for "Dist" is incorrect.                           #
# ------------------------------------------------------------------ #
# Shared single-HTML policy, independent of asset source and build variant.
function(_jce_configure_web_target TARGET)
	if(NOT EMSCRIPTEN)
		return()
	endif()
	get_target_property(_jce_web_configured ${TARGET} JCE_WEB_TARGET_CONFIGURED)
	if(_jce_web_configured)
		return()
	endif()
	set_target_properties(${TARGET} PROPERTIES
		JCE_WEB_TARGET_CONFIGURED TRUE SUFFIX ".html")
	# The private bridge ships beside this helper in an installed SDK. Repo
	# builds resolve the same owned file, never an upstream or browser patch.
	set(_jce_web_bridge "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/jce_webgl_interop.js")
	if(NOT EXISTS "${_jce_web_bridge}")
		set(_jce_web_bridge "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../engine/src/os/platform/jce_webgl_interop.js")
	endif()
	if(NOT EXISTS "${_jce_web_bridge}")
		message(FATAL_ERROR "JCE Web query bridge unavailable; refresh the SDK")
	endif()
	target_link_options(${TARGET} PRIVATE
		# The linked JS/WASM is optimized already. Re-minifying the complete
		# shell also parses the multi-megabyte base64 payload a second time.
		-sSINGLE_FILE=1 -sSINGLE_FILE_BINARY_ENCODE=0 -sMINIFY_HTML=0
		-Wl,--wrap=emscripten_glGetInternalformativ
		"SHELL:--js-library \"${_jce_web_bridge}\"")
	set(_jce_web_lifetime "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/jce_web_single_file.js")
	target_link_options(${TARGET} PRIVATE "SHELL:--js-library \"${_jce_web_lifetime}\"")
	set_property(TARGET ${TARGET} APPEND PROPERTY LINK_DEPENDS "${_jce_web_bridge}" "${_jce_web_lifetime}")
	option(JCE_WEB_COMPACT_MODULE "Losslessly pack the embedded WebAssembly module in standalone HTML" OFF)
	if(JCE_WEB_COMPACT_MODULE)
		find_program(JCE_WEB_PACK_NODE NAMES node nodejs NO_CMAKE_FIND_ROOT_PATH REQUIRED)
		set(_packer "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/jce_compact_web.cjs")
		set(_codec "${EMSCRIPTEN_ROOT_PATH}/third_party/mini-lz4.js")
		if(NOT EXISTS "${_codec}")
			message(FATAL_ERROR "Compact Web delivery requires MiniLZ4 from the Emscripten toolchain")
		endif()
		add_custom_command(TARGET ${TARGET} POST_BUILD
			COMMAND "${JCE_WEB_PACK_NODE}" "${_packer}" "$<TARGET_FILE:${TARGET}>"
				"$<TARGET_FILE:${TARGET}>" "${EMSCRIPTEN_ROOT_PATH}"
			VERBATIM)
		set_property(TARGET ${TARGET} APPEND PROPERTY LINK_DEPENDS "${_packer}" "${_codec}")
	endif()
endfunction()

# CheckIPOSupported rebuilds its scratch project on every call. Cache only an
# actual success for an exact native C/CXX probe identity. Opaque toolchains and
# unknown identities keep the original real-probe behavior, including failures.
function(_jce_run_ipo_probe OUT_RESULT OUT_ERROR)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _ok OUTPUT _error)
    set(${OUT_RESULT} "${_ok}" PARENT_SCOPE)
    set(${OUT_ERROR} "${_error}" PARENT_SCOPE)
endfunction()

function(_jce_ipo_fingerprint OUT_FINGERPRINT)
    set(${OUT_FINGERPRINT} "" PARENT_SCOPE)
    set(_reason_out "${ARGV1}")
    if(_reason_out)
        set(${_reason_out} "" PARENT_SCOPE)
    endif()
    get_property(_enabled_languages GLOBAL PROPERTY ENABLED_LANGUAGES)
    if(NOT _enabled_languages OR CMAKE_VERSION VERSION_LESS 3.23)
        if(_reason_out)
            set(_key ENABLED_LANGUAGES)
            if(_enabled_languages)
                set(_key CMAKE_VERSION)
            endif()
            set(${_reason_out} "languages_or_version|${_key}" PARENT_SCOPE)
        endif()
        return()
    endif()
    # The default CMake probe selects CXX/C/CUDA/Fortran, ignoring RC and ASM.
    # Keep its full enabled set in the identity, but never change the real probe's
    # language arguments. Only its native C/CXX subset is cache-qualified here.
    set(_languages "")
    foreach(_language IN LISTS _enabled_languages)
        if(NOT _language MATCHES "^(C|CXX|RC|ASM)$")
            if(_reason_out)
                set(${_reason_out} "language_or_compiler|ENABLED_LANGUAGES" PARENT_SCOPE)
            endif()
            return()
        endif()
    endforeach()
    foreach(_language IN ITEMS CXX C)
        if(_language IN_LIST _enabled_languages)
            list(APPEND _languages "${_language}")
        endif()
    endforeach()
    if(NOT _languages)
        if(_reason_out)
            set(${_reason_out} "languages_or_version|ENABLED_LANGUAGES" PARENT_SCOPE)
        endif()
        return()
    endif()
    foreach(_language IN LISTS _enabled_languages)
        set(_parts COMPILER_LOADED COMPILER)
        if(_language MATCHES "^(C|CXX)$")
            list(APPEND _parts COMPILER_ID COMPILER_VERSION)
        endif()
        foreach(_part IN LISTS _parts)
            if(NOT CMAKE_${_language}_${_part})
                if(_reason_out)
                    set(${_reason_out} "language_or_compiler|CMAKE_${_language}_${_part}" PARENT_SCOPE)
                endif()
                return()
            endif()
        endforeach()
    endforeach()
    # These inputs may execute nested, try-compile-specific includes which are
    # not represented by the parent's effective compiler variables. Do not guess.
    foreach(_opaque IN ITEMS CMAKE_TOOLCHAIN_FILE CMAKE_MODULE_PATH
            CMAKE_USER_MAKE_RULES_OVERRIDE CMAKE_USER_MAKE_RULES_OVERRIDE_C
            CMAKE_USER_MAKE_RULES_OVERRIDE_CXX CMAKE_USER_MAKE_RULES_OVERRIDE_RC
            CMAKE_USER_MAKE_RULES_OVERRIDE_ASM CMAKE_C_COMPILER_LAUNCHER
            CMAKE_CXX_COMPILER_LAUNCHER CMAKE_C_LINKER_LAUNCHER
            CMAKE_CXX_LINKER_LAUNCHER CMAKE_RC_COMPILER_LAUNCHER
            CMAKE_ASM_COMPILER_LAUNCHER CMAKE_RC_LINKER_LAUNCHER
            CMAKE_ASM_LINKER_LAUNCHER CMAKE_PROJECT_INCLUDE
            CMAKE_PROJECT_INCLUDE_BEFORE CMAKE_PROJECT_TOP_LEVEL_INCLUDES
            CMAKE_TRY_COMPILE_PLATFORM_VARIABLES)
        if(DEFINED ${_opaque} AND NOT "${${_opaque}}" STREQUAL "")
            if(_reason_out)
                set(${_reason_out} "opaque_input|${_opaque}" PARENT_SCOPE)
            endif()
            return()
        endif()
    endforeach()
    set(_names CMAKE_VERSION CMAKE_COMMAND CMAKE_ROOT CMAKE_GENERATOR
        CMAKE_GENERATOR_PLATFORM CMAKE_GENERATOR_TOOLSET CMAKE_GENERATOR_INSTANCE
        CMAKE_MAKE_PROGRAM CMAKE_BUILD_TYPE CMAKE_CONFIGURATION_TYPES
        CMAKE_MSVC_RUNTIME_LIBRARY CMAKE_MSVC_DEBUG_INFORMATION_FORMAT
        CMAKE_SYSTEM_NAME CMAKE_SYSTEM_VERSION CMAKE_SYSTEM_PROCESSOR
        CMAKE_SIZEOF_VOID_P CMAKE_CROSSCOMPILING CMAKE_SYSROOT
        CMAKE_SYSROOT_COMPILE CMAKE_SYSROOT_LINK CMAKE_OSX_SYSROOT
        CMAKE_OSX_ARCHITECTURES CMAKE_OSX_DEPLOYMENT_TARGET
        CMAKE_TOOLCHAIN_FILE CMAKE_TRY_COMPILE_CONFIGURATION
        CMAKE_TRY_COMPILE_TARGET_TYPE CMAKE_TRY_COMPILE_NO_PLATFORM_VARIABLES
        CMAKE_AR CMAKE_RANLIB CMAKE_LINKER CMAKE_MT)
    foreach(_language IN LISTS _enabled_languages)
        foreach(_suffix IN ITEMS COMPILER COMPILER_ARG1 COMPILER_ID
                COMPILER_VERSION COMPILER_VERSION_INTERNAL COMPILER_TARGET
                COMPILER_EXTERNAL_TOOLCHAIN COMPILER_FRONTEND_VARIANT
                COMPILER_ARCHITECTURE_ID COMPILER_AR COMPILER_RANLIB
                COMPILER_LINKER COMPILER_WORKS STANDARD STANDARD_REQUIRED
                STANDARD_LIBRARIES EXTENSIONS SIMULATE_ID SIMULATE_VERSION
                SIZEOF_DATA_PTR LIBRARY_ARCHITECTURE)
            list(APPEND _names "CMAKE_${_language}_${_suffix}")
        endforeach()
    endforeach()
    get_cmake_property(_variables VARIABLES)
    foreach(_name IN LISTS _variables)
        # Compiler-ID log/scratch variables exist only on the first configure;
        # they are observations, not inputs to the IPO compiler/link invocation.
        if(_name MATCHES "^CMAKE_(C|CXX|RC|ASM)_FLAGS($|_)" OR
           _name MATCHES "^CMAKE_(C|CXX|RC|ASM)_(IMPLICIT|COMPILE|LINK|ARCHIVE)_" OR
           _name MATCHES "^_CMAKE_(C|CXX)_IPO_" OR
           _name MATCHES "^CMAKE_(EXE|STATIC|SHARED|MODULE)_LINKER_FLAGS" OR
           _name MATCHES "^CMAKE_FIND_ROOT_PATH")
            list(APPEND _names "${_name}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _names)
    list(SORT _names)
    set(_identity "jce-ipo-native-success-v1;enabled=${_enabled_languages};probe=${_languages}\n")
    foreach(_name IN LISTS _names)
        if(DEFINED ${_name})
            string(LENGTH "${${_name}}" _length)
            string(APPEND _identity "${_name}:defined:${_length}:${${_name}}\n")
        else()
            string(APPEND _identity "${_name}:undefined\n")
        endif()
    endforeach()
    foreach(_policy IN ITEMS CMP0069 CMP0137 CMP0138 CMP0091 CMP0141)
        if(POLICY ${_policy})
            cmake_policy(GET ${_policy} _value)
            string(APPEND _identity "${_policy}:${_value}\n")
        endif()
    endforeach()
    foreach(_name IN ITEMS PATH INCLUDE LIB LIBPATH CL _CL_ LINK _LINK_ CC CXX CFLAGS
            CXXFLAGS LDFLAGS SDKROOT MACOSX_DEPLOYMENT_TARGET)
        if(DEFINED ENV{${_name}})
            string(LENGTH "$ENV{${_name}}" _length)
            string(APPEND _identity "ENV_${_name}:defined:${_length}:$ENV{${_name}}\n")
        else()
            string(APPEND _identity "ENV_${_name}:undefined\n")
        endif()
    endforeach()
    set(_files "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
        "${CMAKE_ROOT}/Modules/CheckIPOSupported.cmake")
    foreach(_language IN LISTS _languages)
        if(_language STREQUAL "C")
            set(_extension c)
        else()
            set(_extension cpp)
        endif()
        list(APPEND _files
            "${CMAKE_ROOT}/Modules/CheckIPOSupported/CMakeLists-${_language}.txt.in"
            "${CMAKE_ROOT}/Modules/CheckIPOSupported/foo.${_extension}"
            "${CMAKE_ROOT}/Modules/CheckIPOSupported/main.${_extension}")
    endforeach()
    set(_tools CMAKE_COMMAND CMAKE_MAKE_PROGRAM CMAKE_AR CMAKE_RANLIB CMAKE_LINKER CMAKE_MT)
    foreach(_language IN LISTS _enabled_languages)
        list(APPEND _tools CMAKE_${_language}_COMPILER
            CMAKE_${_language}_COMPILER_AR CMAKE_${_language}_COMPILER_RANLIB
            CMAKE_${_language}_COMPILER_LINKER)
    endforeach()
    foreach(_tool IN LISTS _tools)
        if(DEFINED ${_tool} AND NOT "${${_tool}}" STREQUAL "" AND
           NOT "${${_tool}}" STREQUAL ":")
            if(NOT IS_ABSOLUTE "${${_tool}}")
                if(_reason_out)
                    set(${_reason_out} "non_absolute_tool|${_tool}" PARENT_SCOPE)
                endif()
                return()
            endif()
            list(APPEND _files "${${_tool}}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _files)
    # Only within this configure: metadata selects the already computed digest.
    # Every new configure content-hashes the real files again, even at identical
    # mtime/size. Tools and modules must remain stable during configuration.
    set(_state "${_identity}")
    foreach(_file IN LISTS _files)
        if(NOT EXISTS "${_file}" OR IS_DIRECTORY "${_file}")
            if(_reason_out)
                set(${_reason_out} "missing_input_file|${_file}" PARENT_SCOPE)
            endif()
            return()
        endif()
        file(REAL_PATH "${_file}" _real)
        file(SIZE "${_real}" _size)
        file(TIMESTAMP "${_real}" _mtime "%Y-%m-%dT%H:%M:%S.%fZ" UTC)
        string(APPEND _state "${_file}:${_real}:${_size}:${_mtime}\n")
    endforeach()
    string(SHA256 _state_key "${_state}")
    get_property(_fingerprint GLOBAL PROPERTY "_JCE_IPO_IDENTITY_${_state_key}")
    if(NOT _fingerprint)
        foreach(_file IN LISTS _files)
            file(REAL_PATH "${_file}" _real)
            file(SHA256 "${_real}" _sha)
            string(APPEND _identity "FILE:${_file}:${_real}:${_sha}\n")
        endforeach()
        string(SHA256 _fingerprint "${_identity}")
        set_property(GLOBAL PROPERTY "_JCE_IPO_IDENTITY_${_state_key}" "${_fingerprint}")
        list(LENGTH _files _hash_count)
        message(STATUS "JCE dist IPO: fingerprinted ${_hash_count} input files")
    endif()
    set(${OUT_FINGERPRINT} "${_fingerprint}" PARENT_SCOPE)
endfunction()

function(_jce_check_ipo_cached OUT_RESULT OUT_ERROR)
    _jce_ipo_fingerprint(_fingerprint _reason)
    set(_cache "JCE_IPO_SUCCESS_${_fingerprint}")
    if(_fingerprint AND DEFINED CACHE{${_cache}} AND "${${_cache}}" STREQUAL "YES")
        set(${OUT_RESULT} YES PARENT_SCOPE)
        set(${OUT_ERROR} "" PARENT_SCOPE)
        message(VERBOSE "JCE dist IPO: reuse verified successful probe ${_fingerprint}")
        return()
    endif()
    if(NOT _fingerprint)
        string(SHA256 _reason_key "${_reason}")
        get_property(_reported GLOBAL PROPERTY "_JCE_IPO_FALLBACK_${_reason_key}")
        if(NOT _reported)
            string(REPLACE "|" ";" _detail "${_reason}")
            list(GET _detail 0 _code)
            list(GET _detail 1 _key)
            message(STATUS "JCE dist IPO: real probe; cache unavailable reason=${_code} key=${_key}")
            set_property(GLOBAL PROPERTY "_JCE_IPO_FALLBACK_${_reason_key}" TRUE)
        endif()
    endif()
    _jce_run_ipo_probe(_ok _error)
    if(_fingerprint AND _ok STREQUAL "YES")
        set(${_cache} YES CACHE INTERNAL "Successful IPO probe for exact JCE inputs")
    endif()
    set(${OUT_RESULT} "${_ok}" PARENT_SCOPE)
    set(${OUT_ERROR} "${_error}" PARENT_SCOPE)
endfunction()

# Cache only LLVM's content-addressed ThinLTO objects. The final wasm-opt
# passes, the application archive and HTML packing still run for a changed link.
function(_jce_web_thinlto_cache TARGET)
    if(NOT EMSCRIPTEN OR (DEFINED JCE_WEB_THINLTO_CACHE AND NOT JCE_WEB_THINLTO_CACHE))
        return()
    endif()
    if(NOT "-flto=thin" IN_LIST CMAKE_C_COMPILE_OPTIONS_IPO AND
       NOT "-flto=thin" IN_LIST CMAKE_CXX_COMPILE_OPTIONS_IPO)
        return()
    endif()
    get_target_property(_opts ${TARGET} LINK_OPTIONS)
    if("${_opts};${CMAKE_EXE_LINKER_FLAGS};${CMAKE_EXE_LINKER_FLAGS_RELEASE};${CMAKE_EXE_LINKER_FLAGS_MINSIZEREL}"
       MATCHES "thinlto-cache-" OR CMAKE_BINARY_DIR MATCHES "[,;]")
        return()
    endif()

    # Toolchains vary. Check the real emcc link rather than the host CMAKE_LINKER.
    set(_lang C)
    if(NOT CMAKE_C_COMPILER_LOADED)
        set(_lang CXX)
    endif()
    set(_dir "-Wl,--thinlto-cache-dir=${CMAKE_BINARY_DIR}/CMakeFiles/jce-thinlto")
    set(_limits "-Wl,--thinlto-cache-policy=cache_size_bytes=256m:prune_after=168h:prune_interval=0s")
    # A static-library try_compile never invokes wasm-ld. Keep the probe
    # executable-only and scope successful checks to this toolchain.
    set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
    set(_driver "${CMAKE_${_lang}_COMPILER}")
    set(_identity "${_driver};${CMAKE_${_lang}_COMPILER_VERSION};${EMSCRIPTEN_VERSION};${_dir};${_limits}")
    foreach(_tool IN ITEMS "${_driver}" "${EMSCRIPTEN_ROOT_PATH}/emcc.py"
            "${EMSCRIPTEN_ROOT_PATH}/../bin/wasm-ld" "${EMSCRIPTEN_ROOT_PATH}/../bin/wasm-ld.exe")
        if(EXISTS "${_tool}")
            file(TIMESTAMP "${_tool}" _stamp "%s.%f" UTC)
            string(APPEND _identity ";${_tool}=${_stamp}")
        endif()
    endforeach()
    string(SHA256 _key "${_identity}")
    set(_test "_JCE_WEB_THINLTO_${_key}")
    include(CheckLinkerFlag)
    check_linker_flag(${_lang} "${_dir};${_limits}" ${_test})
    if(${_test})
        target_link_options(${TARGET} PRIVATE
            "$<$<CONFIG:Release,MinSizeRel>:${_dir}>"
            "$<$<CONFIG:Release,MinSizeRel>:${_limits}>")
    else()
        unset(${_test} CACHE)
    endif()
endfunction()

function(jce_configure_application_target TARGET)
	if(NOT TARGET ${TARGET})
		message(FATAL_ERROR
			"jce_configure_application_target: '${TARGET}' is not a target.")
	endif()
	get_target_property(_jce_target_type ${TARGET} TYPE)
	if(NOT _jce_target_type STREQUAL "EXECUTABLE")
		return()
	endif()
	_jce_configure_web_target(${TARGET})
	if(NOT JCE_BUILD_VARIANT STREQUAL "dist")
		return()
	endif()
	get_target_property(_jce_dist_configured ${TARGET} JCE_DIST_TARGET_CONFIGURED)
	if(NOT _jce_target_type STREQUAL "EXECUTABLE" OR _jce_dist_configured)
		return()
	endif()
	set_target_properties(${TARGET} PROPERTIES JCE_DIST_TARGET_CONFIGURED TRUE)

	target_compile_definitions(${TARGET} PRIVATE JCE_DIST=1)
	set_target_properties(${TARGET} PROPERTIES
		C_VISIBILITY_PRESET hidden
		CXX_VISIBILITY_PRESET hidden
		VISIBILITY_INLINES_HIDDEN YES)

	_jce_check_ipo_cached(_jce_ipo_ok _jce_ipo_error)
	if(_jce_ipo_ok)
		set_target_properties(${TARGET} PROPERTIES
			INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE
			INTERPROCEDURAL_OPTIMIZATION_MINSIZEREL TRUE)
		_jce_web_thinlto_cache(${TARGET})
	else()
		message(WARNING
			"JCE dist: IPO/LTO unavailable for ${TARGET}: ${_jce_ipo_error}")
	endif()

	if(WIN32)
		# GUI subsystem: the shipped application opens no terminal window.
		set_target_properties(${TARGET} PROPERTIES WIN32_EXECUTABLE TRUE)
	endif()

	if(MSVC)
		target_compile_options(${TARGET} PRIVATE
			$<$<CONFIG:Release>:/GS>
			$<$<CONFIG:Release>:/guard:cf>
			$<$<CONFIG:Release>:/Gy>
			$<$<CONFIG:Release>:/Gw>)
		target_link_options(${TARGET} PRIVATE
			$<$<CONFIG:Release>:/DYNAMICBASE>
			$<$<CONFIG:Release>:/NXCOMPAT>
			$<$<CONFIG:Release>:/HIGHENTROPYVA>
			$<$<CONFIG:Release>:/GUARD:CF>
			$<$<CONFIG:Release>:/OPT:REF>
			$<$<CONFIG:Release>:/OPT:ICF>
			$<$<CONFIG:Release>:/INCREMENTAL:NO>)
	elseif(APPLE)
		target_compile_options(${TARGET} PRIVATE
			$<$<CONFIG:Release>:-fstack-protector-strong>)
		target_link_options(${TARGET} PRIVATE
			$<$<CONFIG:Release>:LINKER:-dead_strip>)
	elseif(UNIX AND NOT EMSCRIPTEN)
		target_compile_options(${TARGET} PRIVATE
			$<$<CONFIG:Release>:-fstack-protector-strong>)
		target_link_options(${TARGET} PRIVATE
			$<$<CONFIG:Release>:LINKER:-z,relro>
			$<$<CONFIG:Release>:LINKER:-z,now>
			$<$<CONFIG:Release>:LINKER:-z,noexecstack>)
	endif()
endfunction()

# ------------------------------------------------------------------ #
# _jce_embed_pak_key(<target>)                                        #
#                                                                     #
# Links the embedded asset-decryption key TU into <target> when the   #
# editor-driven build provides one through                            #
# JCE_PROJECT_PREBUILT_PAK_KEY_C (jce_generated/jce_pak_key.c, two    #
# XOR shares regenerated per build).  No target-local stub is linked   #
# otherwise: the SDK dependency archive carries a zero fallback member #
# that is linked normally, outside the force-loaded engine core.  A     #
# generated target object resolves the symbols first, so the fallback   #
# member is not extracted.                                              #
# Idempotent per target.                                              #
# ------------------------------------------------------------------ #
function(_jce_embed_pak_key TARGET)
	get_target_property(_done ${TARGET} JCE_PAK_KEY_LINKED)
	if(_done)
		return()
	endif()
	set_target_properties(${TARGET} PROPERTIES JCE_PAK_KEY_LINKED TRUE)

	if(DEFINED JCE_PROJECT_PREBUILT_PAK_KEY_C AND
	   EXISTS "${JCE_PROJECT_PREBUILT_PAK_KEY_C}")
		set_source_files_properties("${JCE_PROJECT_PREBUILT_PAK_KEY_C}"
			PROPERTIES GENERATED TRUE)
		target_sources(${TARGET} PRIVATE "${JCE_PROJECT_PREBUILT_PAK_KEY_C}")
	endif()
endfunction()

# ------------------------------------------------------------------ #
# _jce_prepare_runtime_boot_manifest(<target> <project-json> <out-dir>
#                                    <out-file>)                     #
#                                                                     #
# Shipping applications boot from their embedded PAK, not from the   #
# authoring-only project files staged beside an executable.  Emit the #
# narrow boot contract and, when authored, the runtime input map into #
# reserved virtual paths under one generated resource root.           #
# ------------------------------------------------------------------ #
# A file list is also an input: deleting one path, or adding an old file,
# may otherwise leave a newer cook/PAK output looking current.
function(_jce_asset_membership FILE)
    set(_members ${ARGN})
    list(REMOVE_DUPLICATES _members)
    list(SORT _members)
    string(SHA256 _digest "${_members}")
    file(CONFIGURE OUTPUT "${FILE}" CONTENT "@_digest@\n" @ONLY)
endfunction()

function(_jce_prepare_runtime_boot_manifest TARGET PROJECT_FILE OUT_DIR OUT_FILE)

	set(${OUT_DIR} "" PARENT_SCOPE)
	set(${OUT_FILE} "" PARENT_SCOPE)
	get_filename_component(_project_dir "${PROJECT_FILE}" DIRECTORY)
	file(GLOB _boot_sources CONFIGURE_DEPENDS "${PROJECT_FILE}"
		"${_project_dir}/.jce/project-settings.json" "${_project_dir}/.jce/input_actions.json")
	if(NOT EXISTS "${PROJECT_FILE}")
		return()
	endif()

	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
		"${PROJECT_FILE}")
	file(READ "${PROJECT_FILE}" _project_json)
	string(JSON _startup_scene ERROR_VARIABLE _boot_error
		GET "${_project_json}" startup_scene)
	if(_boot_error)
		if(_boot_error MATCHES "member.*not found")
			set(_startup_scene "")
		else()
			message(FATAL_ERROR
				"jce_add_pak: cannot read startup_scene from ${PROJECT_FILE}: "
				"${_boot_error}")
		endif()
	endif()

	# Escape JSON syntax here; the runtime parser remains the authority for
	# virtual-path validity when it reads the packed manifest at boot.
	set(_scene_json "${_startup_scene}")
	string(REPLACE "\\" "\\\\" _scene_json "${_scene_json}")
	string(REPLACE "\"" "\\\"" _scene_json "${_scene_json}")
	string(REPLACE "\r" "\\r" _scene_json "${_scene_json}")
	string(REPLACE "\n" "\\n" _scene_json "${_scene_json}")

	set(_identity_json "")
	string(JSON _project_id_type ERROR_VARIABLE _identity_error
		TYPE "${_project_json}" project_id)
	if(NOT _identity_error)
		string(JSON _project_id GET "${_project_json}" project_id)
		string(LENGTH "${_project_id}" _project_id_length)
		if(NOT _project_id_type STREQUAL "STRING" OR NOT _project_id_length EQUAL 32
			OR NOT _project_id MATCHES "^[0-9a-f]+$" OR _project_id MATCHES "^0+$")
			message(FATAL_ERROR "Invalid project_id in ${PROJECT_FILE}")
		endif()
		set(_identity_json ",\n  \"project_id\": \"${_project_id}\"")
	elseif(NOT _identity_error MATCHES "member.*not found")
		message(FATAL_ERROR "Cannot read project_id in ${PROJECT_FILE}: ${_identity_error}")
	endif()

	set(_boot_dir "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_runtime_boot")
	set(_boot_file "${_boot_dir}/jce/runtime_boot.json")
	file(MAKE_DIRECTORY "${_boot_dir}/jce")
	# Preserve timestamps on a no-op configure. Pack rules depend on this manifest.
	file(CONFIGURE OUTPUT "${_boot_file}" CONTENT [=[{
  "contract": "jce.runtime_boot",
  "schema": 1,
  "startup_scene": "@_scene_json@"@_identity_json@
}
]=] @ONLY)
	# Runtime settings must survive relocation alongside the startup contract.
	set(_project_settings "${_project_dir}/.jce/project-settings.json")
	set(_project_settings_out "${_boot_dir}/settings/project-settings.json")
	if(EXISTS "${_project_settings}")
		file(MAKE_DIRECTORY "${_boot_dir}/settings")
		configure_file("${_project_settings}" "${_project_settings_out}" COPYONLY)
	else()
		file(REMOVE "${_project_settings_out}")
	endif()
	set(_input_actions "${_project_dir}/.jce/input_actions.json")
	set(_input_actions_out "${_boot_dir}/settings/input_actions.json")
	if(EXISTS "${_input_actions}")
		file(MAKE_DIRECTORY "${_boot_dir}/settings")
		configure_file("${_input_actions}" "${_input_actions_out}" COPYONLY)
	else()
		file(REMOVE "${_input_actions_out}")
	endif()

	set(${OUT_DIR} "${_boot_dir}" PARENT_SCOPE)
	set(${OUT_FILE} "${_boot_file}" PARENT_SCOPE)
endfunction()

# Web projects can link the boot archive directly or expose it as a MEMFS file.
function(_jce_embed_web_archive TARGET PAK SYMBOL)
	_jce_configure_web_target(${TARGET})
	file(TO_CMAKE_PATH "${PAK}" _web_pak)
	if(JCE_WEB_LINK_PAK AND SYMBOL STREQUAL "assets_pak_data")
		# Emscripten supports module-level assembly in a C translation unit.
		# Keep the archive out of MEMFS so boot can borrow its linear-memory bytes.
		string(REPLACE "\"" "\\\"" JCE_WEB_ARCHIVE_PATH "${_web_pak}")
		set(_source "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_linked_pak.c")
		configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/jce_web_linked_pak.c.in"
			"${_source}" @ONLY)
		# Emit a relocatable Wasm object: LLVM bitcode cannot describe the
		# data symbols defined by module assembly to the ThinLTO linker.
		set_source_files_properties("${_source}" PROPERTIES OBJECT_DEPENDS "${PAK}" COMPILE_OPTIONS "-fno-lto")
		target_sources(${TARGET} PRIVATE "${_source}")
		return()
	endif()
	target_link_options(${TARGET} PRIVATE
		"SHELL:--embed-file \"${_web_pak}@/game_assets.pak\"")
	set_property(TARGET ${TARGET} APPEND PROPERTY LINK_DEPENDS "${PAK}")
	set(_stub "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_wasm_pak_stub.c")
	file(CONFIGURE OUTPUT "${_stub}" CONTENT [=[const unsigned char @SYMBOL@[1] = {0};
const unsigned long @SYMBOL@_size = 0;
]=] @ONLY)
	target_sources(${TARGET} PRIVATE "${_stub}")
endfunction()

function(jce_target_embed_pak TARGET)
	if(NOT TARGET ${TARGET})
		message(FATAL_ERROR "jce_target_embed_pak: '${TARGET}' is not a target.")
	endif()

	# Apply shipping policy before every prebuilt-assets early return.
	jce_configure_application_target(${TARGET})

	# Always resolve the embedded asset-key externs (generated TU or stub),
	# regardless of which assets path below is taken.
	_jce_embed_pak_key(${TARGET})

	set(_opts NO_ENGINE_RESOURCES STRIP_DEBUG_PATHS)
	set(_one  PAK_FILE SYMBOL_PREFIX)
	set(_multi RESOURCE_DIRS EXCLUDE_SEGMENTS EXTRA_DEPENDS AUTHORITATIVE_SHADER_DIRS SUPERSEDED_SHADER_DIRS)
	cmake_parse_arguments(EP "${_opts}" "${_one}" "${_multi}" ${ARGN})

	if(NOT EP_SYMBOL_PREFIX)
		# Default matches the engine's expected externs:
		# `assets_pak_data` + `assets_pak_data_size`.
		set(EP_SYMBOL_PREFIX "assets_pak_data")
	endif()

	if(DEFINED JCE_PROJECT_PREBUILT_ASSETS_PAK AND
	   NOT "${JCE_PROJECT_PREBUILT_ASSETS_PAK}" STREQUAL "")
		if(NOT EMSCRIPTEN OR NOT EXISTS "${JCE_PROJECT_PREBUILT_ASSETS_PAK}")
			message(FATAL_ERROR "Prebuilt Web PAK requires Emscripten and an existing archive.")
		endif()
		if(NOT EP_SYMBOL_PREFIX STREQUAL "assets_pak_data")
			message(FATAL_ERROR "Prebuilt Web PAK uses symbol prefix assets_pak_data.")
		endif()
		_jce_embed_web_archive(${TARGET} "${JCE_PROJECT_PREBUILT_ASSETS_PAK}" "${EP_SYMBOL_PREFIX}")
		add_custom_target(${TARGET}_pak DEPENDS "${JCE_PROJECT_PREBUILT_ASSETS_PAK}")
		add_dependencies(${TARGET} ${TARGET}_pak)
		return()
	endif()

	if(DEFINED JCE_PROJECT_PREBUILT_ASSETS_OBJ AND
	   EXISTS "${JCE_PROJECT_PREBUILT_ASSETS_OBJ}")
		if(NOT EP_SYMBOL_PREFIX STREQUAL "assets_pak_data")
			message(FATAL_ERROR
				"jce_target_embed_pak: editor prebuilt assets use "
				"symbol prefix assets_pak_data, but '${TARGET}' requested "
				"'${EP_SYMBOL_PREFIX}'.")
		endif()
		set_source_files_properties("${JCE_PROJECT_PREBUILT_ASSETS_OBJ}"
			PROPERTIES
				GENERATED       TRUE
				EXTERNAL_OBJECT TRUE)
		target_sources(${TARGET} PRIVATE "${JCE_PROJECT_PREBUILT_ASSETS_OBJ}")
		add_custom_target(${TARGET}_pak
			DEPENDS "${JCE_PROJECT_PREBUILT_ASSETS_OBJ}")
		add_dependencies(${TARGET} ${TARGET}_pak)
		return()
	endif()

	if(DEFINED JCE_PROJECT_PREBUILT_ASSETS_ASM AND
	   EXISTS "${JCE_PROJECT_PREBUILT_ASSETS_ASM}")
		if(NOT EP_SYMBOL_PREFIX STREQUAL "assets_pak_data")
			message(FATAL_ERROR
				"jce_target_embed_pak: editor prebuilt assets use "
				"symbol prefix assets_pak_data, but '${TARGET}' requested "
				"'${EP_SYMBOL_PREFIX}'.")
		endif()
		if(NOT CMAKE_ASM_COMPILER_LOADED)
			enable_language(ASM)
		endif()
		set_source_files_properties("${JCE_PROJECT_PREBUILT_ASSETS_ASM}"
			PROPERTIES GENERATED TRUE)
		target_sources(${TARGET} PRIVATE "${JCE_PROJECT_PREBUILT_ASSETS_ASM}")
		add_custom_target(${TARGET}_pak
			DEPENDS "${JCE_PROJECT_PREBUILT_ASSETS_ASM}")
		add_dependencies(${TARGET} ${TARGET}_pak)
		return()
	endif()

	if(DEFINED JCE_PROJECT_PREBUILT_ASSETS_C AND
	   EXISTS "${JCE_PROJECT_PREBUILT_ASSETS_C}")
		if(NOT EP_SYMBOL_PREFIX STREQUAL "assets_pak_data")
			message(FATAL_ERROR
				"jce_target_embed_pak: editor prebuilt assets use "
				"symbol prefix assets_pak_data, but '${TARGET}' requested "
				"'${EP_SYMBOL_PREFIX}'.")
		endif()
		set_source_files_properties("${JCE_PROJECT_PREBUILT_ASSETS_C}"
			PROPERTIES GENERATED TRUE)
		target_sources(${TARGET} PRIVATE "${JCE_PROJECT_PREBUILT_ASSETS_C}")
		add_custom_target(${TARGET}_pak
			DEPENDS "${JCE_PROJECT_PREBUILT_ASSETS_C}")
		add_dependencies(${TARGET} ${TARGET}_pak)
		return()
	endif()

	if(JCE_BUILD_VARIANT STREQUAL "dist")
		message(FATAL_ERROR
			"jce_target_embed_pak: dist requires the editor's authenticated "
			"prebuilt PAK and key-share source. Build/package the project "
			"through JCE Editor; manual raw-resource packing is available for "
			"debug/release only.")
	endif()

	# Every SDK embedding entry point carries the reserved startup contract.
	# Prebuilt editor archives above already contain it.
	_jce_prepare_runtime_boot_manifest(${TARGET}
		"${CMAKE_CURRENT_SOURCE_DIR}/jce_project.json"
		_runtime_boot_dir _runtime_boot_file)
	if(_runtime_boot_dir)
		list(APPEND EP_RESOURCE_DIRS "${_runtime_boot_dir}")
	endif()

	if(NOT JCE_PAK_EXECUTABLE)
		message(FATAL_ERROR
			"jce_target_embed_pak: no prebuilt assets were provided "
			"(JCE_PROJECT_PREBUILT_ASSETS_PAK/OBJ/ASM/C), and "
			"JCE_PAK_EXECUTABLE is not set. Build through the JCE "
			"editor, or provide a host packer explicitly for manual "
			"CMake builds.")
	endif()

	if(NOT EP_RESOURCE_DIRS)
		message(FATAL_ERROR "jce_target_embed_pak: RESOURCE_DIRS is required.")
	endif()

	# Prepend the engine's stock resource trees (RML HUDs, fallback font,
	# default shaders, license file) shipped with the SDK so the engine
	# can find them at boot.  Caller can opt out with NO_ENGINE_RESOURCES
	# for fully self-contained dist builds.
	if(NOT EP_NO_ENGINE_RESOURCES)
		set(_engine_dirs)
		if(DEFINED JCE_ENGINE_RESOURCES_DIR AND IS_DIRECTORY "${JCE_ENGINE_RESOURCES_DIR}")
			list(APPEND _engine_dirs "${JCE_ENGINE_RESOURCES_DIR}")
		endif()
		if(DEFINED JCE_ENGINE_UI_DIR AND IS_DIRECTORY "${JCE_ENGINE_UI_DIR}")
			list(APPEND _engine_dirs "${JCE_ENGINE_UI_DIR}")
		endif()
		if(_engine_dirs)
			list(PREPEND EP_RESOURCE_DIRS ${_engine_dirs})
		endif()
	endif()

	# The SDK's third-party notices accompany linked code, including when
	# the application elects to omit the engine's stock resource trees.
	if(JCE_THIRD_PARTY_LICENSES_FILE)
		set(_notice_dir "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_notices")
		configure_file("${JCE_THIRD_PARTY_LICENSES_FILE}"
			"${_notice_dir}/licenses/THIRD_PARTY_LICENSES.md" COPYONLY)
		list(APPEND EP_RESOURCE_DIRS "${_notice_dir}")
	endif()

	if(NOT EP_PAK_FILE)
		set(EP_PAK_FILE "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_assets.pak")
	endif()

	# Per-dir CLI flags (+ resolved dir list for the file-level deps below).
	set(_res_flags)
	set(_res_dirs_abs)
	foreach(_d IN LISTS EP_RESOURCE_DIRS)
		if(NOT IS_ABSOLUTE "${_d}")
			set(_d "${CMAKE_CURRENT_SOURCE_DIR}/${_d}")
		endif()
		list(APPEND _res_flags --resource-dir "${_d}")
		list(APPEND _res_dirs_abs "${_d}")
	endforeach()

	# JCE_AUTHORED_GENERATED_SHADER_OVERLAY_V1: a user project may declare
	# generated shader roots as the authoritative version of its own stale
	# precompiled .bin entries. This is opt-in; ordinary duplicate addresses
	# remain fatal inside jce_pak. Never admit an external/source directory.
	set(_authoritative_shader_flags)
	foreach(_g IN LISTS EP_AUTHORITATIVE_SHADER_DIRS)
		if(NOT IS_ABSOLUTE "${_g}")
			set(_g "${CMAKE_CURRENT_SOURCE_DIR}/${_g}")
		endif()
		get_filename_component(_g "${_g}" ABSOLUTE)
		get_filename_component(_build_root "${CMAKE_CURRENT_BINARY_DIR}" ABSOLUTE)
		file(RELATIVE_PATH _relative_generated "${_build_root}" "${_g}")
		if(_relative_generated STREQUAL ".." OR
		   _relative_generated MATCHES "^\\.\\./" OR IS_ABSOLUTE "${_relative_generated}")
			message(FATAL_ERROR "Authoritative Shader directory must be under this project's CMake build tree: ${_g}")
		endif()
		list(FIND _res_dirs_abs "${_g}" _g_idx)
		if(_g_idx LESS 0)
			message(FATAL_ERROR "Authoritative Shader directory must be listed in RESOURCE_DIRS: ${_g}")
		endif()
		if(NOT EP_EXTRA_DEPENDS)
			message(FATAL_ERROR "Authoritative Shader directory requires generated files in EXTRA_DEPENDS")
		endif()
		list(APPEND _authoritative_shader_flags --authoritative-shader-dir "${_g}")
	endforeach()
	if(EP_AUTHORITATIVE_SHADER_DIRS AND NOT EP_SUPERSEDED_SHADER_DIRS)
		message(FATAL_ERROR "Generated Shader authority requires SUPERSEDED_SHADER_DIRS")
	endif()
	foreach(_src IN LISTS EP_SUPERSEDED_SHADER_DIRS)
		if(NOT IS_ABSOLUTE "${_src}")
			set(_src "${CMAKE_CURRENT_SOURCE_DIR}/${_src}")
		endif()
		get_filename_component(_src "${_src}" ABSOLUTE)
		list(FIND _res_dirs_abs "${_src}" _src_idx)
		if(_src_idx LESS 0)
			message(FATAL_ERROR "Superseded Shader directory must be in RESOURCE_DIRS: ${_src}")
		endif()
		list(APPEND _authoritative_shader_flags --superseded-shader-dir "${_src}")
	endforeach()
	# Generated roots must be visited after the project-authored stale copies.
	foreach(_g IN LISTS EP_AUTHORITATIVE_SHADER_DIRS)
		list(FIND _res_dirs_abs "${_g}" _g_idx)
		foreach(_src IN LISTS EP_SUPERSEDED_SHADER_DIRS)
			list(FIND _res_dirs_abs "${_src}" _src_idx)
			if(NOT _src_idx LESS _g_idx)
				message(FATAL_ERROR "Generated Shader resource roots must follow superseded roots")
			endif()
		endforeach()
	endforeach()

	set(_excl_flags)
	foreach(_s IN LISTS EP_EXCLUDE_SEGMENTS)
		list(APPEND _excl_flags --exclude-segment "${_s}")
	endforeach()

	# Shader bytecode is backend-specific. Use the shared profile matrix
	# (jce_shader_profiles above — the same one the engine build uses) so an
	# SDK consumer does not embed unreachable ESSL/Metal/etc. binaries merely
	# because the SDK resource tree contains every platform's precompiled
	# variant. Callers may override the selected set with
	# JCE_PAK_SHADER_PROFILES (for example "dx11;spv" on a D3D/Vulkan-only app).
	set(_shader_profile_args)
	if(DEFINED JCE_PAK_SHADER_PROFILES)
		set(_shader_profile_args PROFILES ${JCE_PAK_SHADER_PROFILES})
	endif()
	jce_shader_pak_exclude_flags(_shader_exclude_flags ${_shader_profile_args})


	# Release packages use hash-only archive indices. Keep debug strings for
	# Debug builds unless the caller explicitly requests stripping them.
	set(_debug_path_flags)
	if(EP_STRIP_DEBUG_PATHS OR
	   CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel)$")
		list(APPEND _debug_path_flags --strip-debug-paths)
	endif()

	# Repack when any packed FILE changes — not just when the packer exe
	# does. Without these deps an edited texture re-cooked by jce_add_pak()
	# (or an edited raw resource) never dirtied the .pak: the only recorded
	# dependency was JCE_PAK_EXECUTABLE, so Ninja happily reused a stale
	# pak/obj and the exe shipped old assets. The in-tree pipeline lists
	# every asset file in DEPENDS for exactly this reason. EXTRA_DEPENDS
	# lets callers add ordering files (jce_add_pak passes its cook stamp).
	set(_pak_deps)
	foreach(_d IN LISTS _res_dirs_abs)
		# Its producer's cook stamp already covers this generated root. Globbing
		# it would trigger a second configure and repack after each first cook.
		if(_d STREQUAL _jce_owned_cooked_root)
			continue()
		endif()
		file(GLOB_RECURSE _dir_files CONFIGURE_DEPENDS "${_d}/*")
		list(APPEND _pak_deps ${_dir_files})
	endforeach()
	set(_pak_members "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${TARGET}_pak_inputs.sha256")
	_jce_asset_membership("${_pak_members}" ${_pak_deps})
	list(APPEND _pak_deps "${_pak_members}")
	if(EP_EXTRA_DEPENDS)
		list(APPEND _pak_deps ${EP_EXTRA_DEPENDS})
	endif()

	# MSVC: COFF .obj that we link directly.  Other compilers: a .S
	# wrapper using `.incbin` that target_sources() will compile.
	if(MSVC)
		set(_obj_ext    ".obj")
	else()
		set(_obj_ext    ".S")
	endif()
	set(_obj_file      "${EP_PAK_FILE}${_obj_ext}")
	set(_header_file   "${EP_PAK_FILE}.h")
	set(_manifest_file "${EP_PAK_FILE}.manifest.json")
	set(_reports_dir   "${CMAKE_CURRENT_BINARY_DIR}/reports")
	set(_bom_file      "${_reports_dir}/${TARGET}_assets.pak.bom.json")
	file(MAKE_DIRECTORY "${_reports_dir}")

	# Emscripten: pack the PAK and embed it into the single executable output.
	# The file packager stores MEMFS data inside the wasm image via embed-file.
	# Link a 1-byte stub providing the
	# assets_pak_data / _size externs the engine references unconditionally
	# (JCE_PLATFORM_WEB is a CMake var, never a -D macro).
	if(EMSCRIPTEN)
		add_custom_command(
			OUTPUT  "${EP_PAK_FILE}" "${_bom_file}"
			COMMAND "${CMAKE_COMMAND}" -E env JCE_PAK_INCREMENTAL=1 "${JCE_PAK_EXECUTABLE}"
				${_res_flags}
				${_authoritative_shader_flags}
				${_excl_flags}
				${_shader_exclude_flags}
				${_debug_path_flags}
				--pak-file       "${EP_PAK_FILE}"
				--header-file    "${_header_file}"
				--manifest-file  "${_manifest_file}"
				--json           "${_bom_file}"
				--symbol-prefix  "${EP_SYMBOL_PREFIX}"
			DEPENDS "${JCE_PAK_EXECUTABLE}" ${_pak_deps}
			COMMENT "Packing ${TARGET} assets (wasm) -> ${EP_PAK_FILE}"
			VERBATIM)

		add_custom_target(${TARGET}_pak DEPENDS "${EP_PAK_FILE}" "${_bom_file}")
		add_dependencies(${TARGET} ${TARGET}_pak)

		_jce_embed_web_archive(${TARGET} "${EP_PAK_FILE}" "${EP_SYMBOL_PREFIX}")
		return()
	endif()

	add_custom_command(
		OUTPUT  "${EP_PAK_FILE}" "${_header_file}" "${_manifest_file}" "${_bom_file}"
		COMMAND "${CMAKE_COMMAND}" -E env JCE_PAK_INCREMENTAL=1 "${JCE_PAK_EXECUTABLE}"
			${_res_flags}
			${_authoritative_shader_flags}
			${_excl_flags}
			${_shader_exclude_flags}
			${_debug_path_flags}
			--pak-file       "${EP_PAK_FILE}"
			--header-file    "${_header_file}"
			--manifest-file  "${_manifest_file}"
			--json           "${_bom_file}"
			--symbol-prefix  "${EP_SYMBOL_PREFIX}"
		DEPENDS "${JCE_PAK_EXECUTABLE}" ${_pak_deps}
		COMMENT "Packing assets for ${TARGET} -> ${EP_PAK_FILE}"
		VERBATIM)

	_jce_target_embed_binary(${TARGET} "${EP_PAK_FILE}"
		"${EP_SYMBOL_PREFIX}" "${_obj_file}")

	# Force the custom command to run as a dependency of the target.
	add_custom_target(${TARGET}_pak DEPENDS "${EP_PAK_FILE}" "${_obj_file}" "${_bom_file}")
	add_dependencies(${TARGET} ${TARGET}_pak)
endfunction()


# ------------------------------------------------------------------ #
# jce_target_embed_bundle(<target>
#     BUNDLE <path>                                                   #
#     [SYMBOL <ident>])     # default: bundle_<sanitised basename>    #
#                                                                     #
# Wraps a pre-built `.jbundle` file into a COFF .obj (MSVC) or GAS    #
# .S (everyone else) and links it into <target>.  At runtime the      #
# template main.c declares                                             #
#     extern const unsigned char <SYMBOL>[];                          #
#     extern const size_t       <SYMBOL>_size;                        #
# and feeds them to jce_bundle_file_open_memory() so the shipped exe  #
# is a single self-contained file — no sidecar `bundles/` directory.  #
#                                                                     #
# Editor-driven builds consume pre-generated C sources from           #
# JCE_PROJECT_PREBUILT_BUNDLE_DIR.  Manual SDK consumers may still    #
# provide JCE_BIN2OBJ_EXECUTABLE for host-side wrapping.               #
# ------------------------------------------------------------------ #

function(jce_target_embed_bundle TARGET)
	if(NOT TARGET ${TARGET})
		message(FATAL_ERROR "jce_target_embed_bundle: '${TARGET}' is not a target.")
	endif()

	# Apply shipping policy before every prebuilt-assets early return.
	jce_configure_application_target(${TARGET})

	set(_opts)
	set(_one  BUNDLE SYMBOL)
	set(_multi)
	cmake_parse_arguments(EB "${_opts}" "${_one}" "${_multi}" ${ARGN})

	if(NOT EB_BUNDLE)
		message(FATAL_ERROR "jce_target_embed_bundle: BUNDLE <path> is required.")
	endif()
	if(NOT IS_ABSOLUTE "${EB_BUNDLE}")
		set(EB_BUNDLE "${CMAKE_CURRENT_SOURCE_DIR}/${EB_BUNDLE}")
	endif()
	if(NOT EXISTS "${EB_BUNDLE}")
		message(FATAL_ERROR "jce_target_embed_bundle: bundle not found: ${EB_BUNDLE}")
	endif()

	get_filename_component(_bname "${EB_BUNDLE}" NAME_WE)
	if(NOT EB_SYMBOL)
		# Sanitize basename → valid C identifier, prefixed with bundle_.
		string(REGEX REPLACE "[^A-Za-z0-9_]" "_" _sym "${_bname}")
		set(EB_SYMBOL "bundle_${_sym}")
	endif()

	if(DEFINED JCE_PROJECT_PREBUILT_BUNDLE_DIR AND
	   IS_DIRECTORY "${JCE_PROJECT_PREBUILT_BUNDLE_DIR}")
		set(_prebuilt "")
		set(_prebuilt_is_obj OFF)
		if(MSVC)
			set(_candidate "${JCE_PROJECT_PREBUILT_BUNDLE_DIR}/_embed_bundle_${EB_SYMBOL}.obj")
			if(EXISTS "${_candidate}")
				set(_prebuilt "${_candidate}")
				set(_prebuilt_is_obj ON)
			endif()
		else()
			set(_candidate "${JCE_PROJECT_PREBUILT_BUNDLE_DIR}/_embed_bundle_${EB_SYMBOL}.S")
			if(EXISTS "${_candidate}")
				set(_prebuilt "${_candidate}")
			endif()
		endif()
		if(NOT _prebuilt)
			set(_candidate "${JCE_PROJECT_PREBUILT_BUNDLE_DIR}/_embed_bundle_${EB_SYMBOL}.c")
			if(EXISTS "${_candidate}")
				set(_prebuilt "${_candidate}")
			endif()
		endif()
		if(_prebuilt)
			set_source_files_properties("${_prebuilt}" PROPERTIES GENERATED TRUE)
			if(_prebuilt_is_obj)
				set_source_files_properties("${_prebuilt}"
					PROPERTIES EXTERNAL_OBJECT TRUE)
			endif()
			target_sources(${TARGET} PRIVATE "${_prebuilt}")
			add_custom_target(${TARGET}_embed_${EB_SYMBOL}
				DEPENDS "${_prebuilt}")
			add_dependencies(${TARGET} ${TARGET}_embed_${EB_SYMBOL})
			return()
		endif()
	endif()

	if(NOT JCE_BIN2OBJ_EXECUTABLE)
		message(FATAL_ERROR
			"jce_target_embed_bundle: no prebuilt bundle source was found "
			"for ${EB_SYMBOL}, and JCE_BIN2OBJ_EXECUTABLE is not set. "
			"Build through the JCE editor, or provide a host wrapper "
			"explicitly for manual CMake builds.")
	endif()

	if(MSVC)
		set(_ext ".obj")
	else()
		set(_ext ".S")
	endif()
	set(_out "${CMAKE_CURRENT_BINARY_DIR}/_embed_bundle_${EB_SYMBOL}${_ext}")
	_jce_target_embed_binary(${TARGET} "${EB_BUNDLE}" "${EB_SYMBOL}" "${_out}")

	add_custom_target(${TARGET}_embed_${EB_SYMBOL} DEPENDS "${_out}")
	add_dependencies(${TARGET} ${TARGET}_embed_${EB_SYMBOL})
endfunction()


# ------------------------------------------------------------------ #
# jce_add_pak(<target>                                                #
#     RESOURCE_DIRS  <dir> [<dir>...]   # raw asset dirs to cook+pack #
#     [PAK_FILE      <path>]                                          #
#     [SYMBOL_PREFIX <symbol>]          # default: assets_pak_data    #
#     [EXCLUDE_SEGMENTS <seg> [...]]                                  #
#     [NO_ENGINE_RESOURCES]             # don't prepend SDK engine res#
#     [STRIP_DEBUG_PATHS]                # omit virtual-path table      #
#     [NO_COOK]                         # pack raw, skip cooking      #
#     [COOK_LEVEL <0-22>]               # per-asset zstd (default 0)  #
#     [MAX_TEXTURE_SIZE <N>]            # default 2048                #
#     [COOK_PLATFORM <p>])              # jce_cook --platform         #
#                                                                     #
# Turnkey raw-asset → cooked → PAK → embed for SDK consumers that do  #
# NOT go through the packaged editor.  Resolution order:             #
#                                                                     #
#   1. Editor prebuilt assets present (JCE_PROJECT_PREBUILT_ASSETS_*) #
#      → delegate to jce_target_embed_pak() unchanged (already cooked)#
#   2. JCE_COOK_EXECUTABLE available and not NO_COOK                  #
#      → jce_cook each RESOURCE_DIR (+ engine resources) into one     #
#        merged <target>_cooked tree, then pack+embed that tree.      #
#   3. Otherwise → pack the raw dirs (jce_target_embed_pak) + warn.   #
#                                                                     #
# The cook step mirrors the in-tree pipeline (root CMakeLists cook →  #
# pack → embed) so standalone builds match first-party output.       #
# ------------------------------------------------------------------ #

function(jce_add_pak TARGET)
	if(NOT TARGET ${TARGET})
		message(FATAL_ERROR "jce_add_pak: '${TARGET}' is not a target.")
	endif()

	set(_opts  NO_ENGINE_RESOURCES NO_COOK STRIP_DEBUG_PATHS)
	set(_one   PAK_FILE SYMBOL_PREFIX COOK_LEVEL MAX_TEXTURE_SIZE COOK_PLATFORM)
	set(_multi RESOURCE_DIRS EXCLUDE_SEGMENTS EXTRA_COOK_ARGS EXTRA_DEPENDS)
	cmake_parse_arguments(AP "${_opts}" "${_one}" "${_multi}" ${ARGN})

	# ---- 1. Editor path: prebuilt assets already cooked + packed. --- #
	if((DEFINED JCE_PROJECT_PREBUILT_ASSETS_PAK AND EXISTS "${JCE_PROJECT_PREBUILT_ASSETS_PAK}") OR
	   (DEFINED JCE_PROJECT_PREBUILT_ASSETS_OBJ AND EXISTS "${JCE_PROJECT_PREBUILT_ASSETS_OBJ}") OR
	   (DEFINED JCE_PROJECT_PREBUILT_ASSETS_ASM AND EXISTS "${JCE_PROJECT_PREBUILT_ASSETS_ASM}") OR
	   (DEFINED JCE_PROJECT_PREBUILT_ASSETS_C   AND EXISTS "${JCE_PROJECT_PREBUILT_ASSETS_C}"))
		jce_target_embed_pak(${TARGET} ${ARGN})
		return()
	endif()

	if(NOT AP_RESOURCE_DIRS)
		message(FATAL_ERROR "jce_add_pak: RESOURCE_DIRS is required.")
	endif()


	# ---- 3. No cooker (or NO_COOK): pack raw, warn. ----------------- #
	if(AP_NO_COOK OR NOT JCE_COOK_EXECUTABLE)
		if(NOT AP_NO_COOK AND NOT JCE_COOK_EXECUTABLE)
			message(WARNING
				"jce_add_pak: JCE_COOK_EXECUTABLE not found; packing RAW "
				"assets (textures/audio will NOT be pre-decoded).  Install "
				"the SDK with JCE_ENABLE_SDK_INSTALL=ON to ship jce_cook.")
		endif()
		set(_raw_embed_args RESOURCE_DIRS ${AP_RESOURCE_DIRS})
		if(AP_PAK_FILE)
			list(APPEND _raw_embed_args PAK_FILE "${AP_PAK_FILE}")
		endif()
		if(AP_SYMBOL_PREFIX)
			list(APPEND _raw_embed_args SYMBOL_PREFIX "${AP_SYMBOL_PREFIX}")
		endif()
		if(AP_EXCLUDE_SEGMENTS)
			list(APPEND _raw_embed_args EXCLUDE_SEGMENTS ${AP_EXCLUDE_SEGMENTS})
		endif()
		if(AP_NO_ENGINE_RESOURCES)
			list(APPEND _raw_embed_args NO_ENGINE_RESOURCES)
		endif()
		if(AP_STRIP_DEBUG_PATHS)
			list(APPEND _raw_embed_args STRIP_DEBUG_PATHS)
		endif()
		if(_runtime_boot_file)
			list(APPEND _raw_embed_args EXTRA_DEPENDS "${_runtime_boot_file}")
		endif()
		if(AP_EXTRA_DEPENDS)
			list(APPEND _raw_embed_args EXTRA_DEPENDS ${AP_EXTRA_DEPENDS})
		endif()
		jce_target_embed_pak(${TARGET} ${_raw_embed_args})
		return()
	endif()

	# ---- 2. Cook path: jce_cook each dir into one merged tree. ------ #
	if(NOT DEFINED AP_COOK_LEVEL)
		set(AP_COOK_LEVEL 0)
	endif()
	if(NOT DEFINED AP_MAX_TEXTURE_SIZE)
		set(AP_MAX_TEXTURE_SIZE 2048)
	endif()
	set(_cook_platform_args "")
	if(DEFINED AP_COOK_PLATFORM)
		set(_cook_platform_args --platform "${AP_COOK_PLATFORM}")
	endif()

	# Resolve resource dirs to absolute; prepend optional SDK engine resources
	# and the RML UI tree unless opted out, so they are
	# cooked into the same tree (matches the in-tree pipeline).
	set(_src_dirs "")
	if(NOT AP_NO_ENGINE_RESOURCES)
		if(DEFINED JCE_ENGINE_RESOURCES_DIR AND IS_DIRECTORY "${JCE_ENGINE_RESOURCES_DIR}")
			list(APPEND _src_dirs "${JCE_ENGINE_RESOURCES_DIR}")
		endif()
		if(DEFINED JCE_ENGINE_UI_DIR AND IS_DIRECTORY "${JCE_ENGINE_UI_DIR}")
			list(APPEND _src_dirs "${JCE_ENGINE_UI_DIR}")
		endif()
	endif()
	foreach(_d IN LISTS AP_RESOURCE_DIRS)
		if(NOT IS_ABSOLUTE "${_d}")
			set(_d "${CMAKE_CURRENT_SOURCE_DIR}/${_d}")
		endif()
		list(APPEND _src_dirs "${_d}")
	endforeach()

	# A removed root has no subsequent --batch to sweep its catalog. Keep
	# the merged tree and its catalogs scoped to the ordered root list.
	# The authored pipeline is staged outside the per-root catalogs and
	# likewise changes ownership when its optional source appears/disappears.
	set(_rp_asset "${CMAKE_CURRENT_SOURCE_DIR}/Settings/RenderPipeline.rp.json")
	file(GLOB _rp_source CONFIGURE_DEPENDS "${_rp_asset}")
	string(SHA256 _root_hash "${_src_dirs}|${_rp_source}")
	string(SUBSTRING "${_root_hash}" 0 16 _root_hash)
	set(_cook_owner "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${TARGET}_cook_${_root_hash}")
	set(_cooked_dir "${_cook_owner}/${TARGET}_cooked")
	set(_cook_stamp "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_cook.stamp")

	# Track raw inputs so the cook re-runs when assets change.
	set(_cook_inputs "")
	foreach(_d IN LISTS _src_dirs)
		file(GLOB_RECURSE _files CONFIGURE_DEPENDS "${_d}/*")
		list(APPEND _cook_inputs ${_files})
	endforeach()
	if(AP_EXTRA_DEPENDS)
		list(APPEND _cook_inputs ${AP_EXTRA_DEPENDS})
	endif()

	# One jce_cook --batch per source dir, all merged into _cooked_dir.
	#
	# Each batch gets its OWN incremental catalog (--catalog) kept in the build
	# dir, NOT the default <out>/.jce_cook_catalog.  jce_cook runs a per-run
	# stale-GC that deletes any output file whose source wasn't seen in THIS
	# batch; with a single shared catalog in the merged output dir, the 2nd…Nth
	# batch would delete the 1st batch's files (their sources live in a different
	# source dir), so a multi-dir merged cook kept only the LAST batch's output
	# (e.g. dropping every scenes/chunks/*.scene.json fragment).  A per-dir
	# catalog scopes the GC to that dir's own outputs, so the merge is additive.
	# No `rm -rf ${_cooked_dir}`: jce_cook's incremental catalog only hits when
	# the previous output is still on disk (tools/jce_cook.c:294-296), so wiping
	# the tree first made the cache structurally dead -- every consumer build
	# re-decoded and re-block-compressed every texture.  Deleting stale output is
	# already the per-dir stale-GC's job, as the paragraph above describes.
	set(_cook_cmds
		COMMAND "${CMAKE_COMMAND}" -E make_directory "${_cooked_dir}")
	set(_cook_idx 0)
	foreach(_d IN LISTS _src_dirs)
		set(_cook_catalog
			"${_cook_owner}/catalog_${_cook_idx}.bin")
		list(APPEND _cook_cmds
			COMMAND "${JCE_COOK_EXECUTABLE}"
				--batch "${_d}" "${_cooked_dir}"
				--catalog "${_cook_catalog}"
				--preserve-names
				--level "${AP_COOK_LEVEL}"
				--max-texture-size "${AP_MAX_TEXTURE_SIZE}"
				${_cook_platform_args}
				${AP_EXTRA_COOK_ARGS})
		math(EXPR _cook_idx "${_cook_idx}+1")
	endforeach()

	# The runtime boot key belongs to the generated project contract, not an
	# incremental raw-asset copy retained in the merged cook cache.
	_jce_prepare_runtime_boot_manifest(${TARGET}
		"${CMAKE_CURRENT_SOURCE_DIR}/jce_project.json"
		_current_boot_dir _current_boot_file)
	if(_current_boot_file)
		if(EXISTS "${_cooked_dir}/jce/runtime_boot.json")
			message(STATUS "jce_add_pak: replacing cached reserved runtime boot contract")
		endif()
		list(APPEND _cook_cmds COMMAND "${CMAKE_COMMAND}" -E rm -f
			"${_cooked_dir}/jce/runtime_boot.json")
		list(APPEND _cook_inputs "${_current_boot_file}")
	endif()

	# Settings S2: stage the authored render-pipeline asset into the cooked
	# tree (PAK key settings/render_pipeline.rp.json) so shipped single-exe
	# games get their authored quality settings — the runtime re-resolves it
	# after bundle mount (jce_render_pipeline_apply_boot_mounted).
	if(_rp_source)
		list(APPEND _cook_cmds
			COMMAND "${CMAKE_COMMAND}" -E make_directory
				"${_cooked_dir}/settings"
			COMMAND "${CMAKE_COMMAND}" -E copy_if_different
				"${_rp_asset}" "${_cooked_dir}/settings/render_pipeline.rp.json")
		list(APPEND _cook_inputs "${_rp_asset}")
	endif()

	set(_cook_members "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${TARGET}_cook_inputs.sha256")
	_jce_asset_membership("${_cook_members}" "${_cook_owner}" ${_cook_inputs})
	list(APPEND _cook_inputs "${_cook_members}")
	add_custom_command(
		OUTPUT  "${_cook_stamp}"
		${_cook_cmds}
		COMMAND "${CMAKE_COMMAND}" -E touch "${_cook_stamp}"
		DEPENDS "${JCE_COOK_EXECUTABLE}" ${_cook_inputs}
		COMMENT "Cooking assets for ${TARGET} → ${_cooked_dir}"
		VERBATIM)
	add_custom_target(${TARGET}_cook DEPENDS "${_cook_stamp}")

	# Pack + embed the cooked tree.  NO_ENGINE_RESOURCES: the engine dirs
	# were already cooked into _cooked_dir above (don't double-add raw).
	# EXTRA_DEPENDS carries the cook stamp into the pak command's DEPENDS:
	# add_dependencies() below only ORDERS the two targets — without a real
	# file-level edge a re-cook never dirtied the .pak and the exe shipped
	# stale assets.
	set(_embed_args RESOURCE_DIRS "${_cooked_dir}" NO_ENGINE_RESOURCES
	                EXTRA_DEPENDS "${_cook_stamp}")
	if(AP_PAK_FILE)
		list(APPEND _embed_args PAK_FILE "${AP_PAK_FILE}")
	endif()
	if(AP_SYMBOL_PREFIX)
		list(APPEND _embed_args SYMBOL_PREFIX "${AP_SYMBOL_PREFIX}")
	endif()
	if(AP_EXCLUDE_SEGMENTS)
		list(APPEND _embed_args EXCLUDE_SEGMENTS ${AP_EXCLUDE_SEGMENTS})
	endif()
	if(AP_STRIP_DEBUG_PATHS)
		list(APPEND _embed_args STRIP_DEBUG_PATHS)
	endif()
	set(_jce_owned_cooked_root "${_cooked_dir}")
	jce_target_embed_pak(${TARGET} ${_embed_args})

	# The pak command reads _cooked_dir (a directory input, not a tracked
	# file), so force cooking to finish first — mirrors the in-tree
	# PackGameAssets ← CookGameAssets dependency.
	if(TARGET ${TARGET}_pak)
		add_dependencies(${TARGET}_pak ${TARGET}_cook)
	endif()
endfunction()
