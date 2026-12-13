# Actual material extraction, pool and upload bodies; typed image/backend ports.
if(NOT DEFINED JCE_GLTF_ADDRESS_ROOT)
    set(JCE_GLTF_ADDRESS_ROOT "${CMAKE_SOURCE_DIR}")
    set(JCE_GLTF_ADDRESS_CORE jce_core)
endif()
include("${JCE_GLTF_ADDRESS_ROOT}/tests/cmake/JceGeneratedFixture.cmake")
set(_gsa_root "${JCE_GLTF_ADDRESS_ROOT}")
set(_gsa_dir "${CMAKE_CURRENT_BINARY_DIR}/gltf-sampler-address")
file(MAKE_DIRECTORY "${_gsa_dir}")
set(_gsa_loader "${_gsa_root}/engine/src/renderer/jce_gltf_loader.c")
set(_gsa_texture "${_gsa_root}/engine/src/renderer/jce_texture.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_gsa_loader}" "${_gsa_texture}"
    "${_gsa_root}/engine/src/renderer/jce_texture_sampler_mode.h")
file(READ "${_gsa_loader}" _gsa_l)
file(READ "${_gsa_texture}" _gsa_t)
function(_jce_gsa_slice source begin end output)
    string(FIND "${source}" "${begin}" _start)
    string(FIND "${source}" "${begin}" _last REVERSE)
    string(FIND "${source}" "${end}" _stop)
    string(FIND "${source}" "${end}" _stop_last REVERSE)
    if(_start LESS 0 OR NOT _start EQUAL _last OR _stop LESS_EQUAL _start OR NOT _stop EQUAL _stop_last)
        message(FATAL_ERROR "glTF address controls require unique actual owner boundaries: ${output}")
    endif()
    math(EXPR _length "${_stop} - ${_start}")
    string(SUBSTRING "${source}" ${_start} ${_length} _body)
    set(${output} "${_body}" PARENT_SCOPE)
endfunction()
_jce_gsa_slice("${_gsa_l}" "/* Material factors + borrowed model-pool slots; zero means absent. */"
    "/* One imported morph-weight track:" _gsa_material_type)
_jce_gsa_slice("${_gsa_l}" "/* Resolve a texture URI relative to the model's directory in PAK. */"
    "/* Find joint index in a skin's joints array" _gsa_decode)
_jce_gsa_slice("${_gsa_l}" "/* JCE_toon_atlas reuses the emissive sampler"
    "/* Extract mesh primitives" _gsa_materials)
_jce_gsa_slice("${_gsa_t}" "struct JceTextureCpu {"
    "static JceTexture texture_from_cooked_request(const JceAssetTexInfo *info,\n    const void *pixels,size_t pixel_bytes,int sampler_mode,JceTextureRequestIdentity identity);" _gsa_cpu_type)
_jce_gsa_slice("${_gsa_t}" "static uint8_t full_mip_count(uint32_t w, uint32_t h)"
    "/* O(1) bgfx-handle-idx" _gsa_mips)
_jce_gsa_slice("${_gsa_t}" "static uint64_t sampler_flags(int mode)"
    "/* Does this format have an sRGB view" _gsa_flags)
_jce_gsa_slice("${_gsa_t}" "JceTexture jce_texture_upload_cpu(JceTextureCpu *c)"
    "JceTexture jce_texture_load_ex(" _gsa_upload)
jce_test_write_if_changed("${_gsa_dir}/types.inc.h" "${_gsa_cpu_type}${_gsa_material_type}")
jce_test_write_if_changed("${_gsa_dir}/flags.inc.h" "${_gsa_mips}${_gsa_flags}")
jce_test_write_if_changed("${_gsa_dir}/upload.inc.h" "${_gsa_upload}")
foreach(_variant IN ITEMS current old_fixed_wrap)
    set(_decode "${_gsa_decode}")
    set(_target test_jce_gltf_sampler_address)
    set(_kind unit)
    if(_variant STREQUAL old_fixed_wrap)
        set(_needle "jce_model_texture_pool_acquire(pool, key, mode, decode_gltf_texture_cpu, &ctx)")
        string(FIND "${_decode}" "${_needle}" _at)
        string(FIND "${_decode}" "${_needle}" _last REVERSE)
        if(_at LESS 0 OR NOT _at EQUAL _last)
            message(FATAL_ERROR "Old WRAP control requires exactly one actual loader wire")
        endif()
        string(REPLACE "${_needle}"
            "jce_model_texture_pool_acquire(pool, key, JCE_TEX_WRAP | (srgb ? JCE_TEX_SRGB : 0), decode_gltf_texture_cpu, &ctx)"
            _decode "${_decode}")
        string(APPEND _target _old_fixed_wrap)
        set(_kind contract)
    endif()
    jce_test_write_if_changed("${_gsa_dir}/${_variant}.inc.h" "${_decode}${_gsa_materials}")
    jce_add_unit_test(${_target} KIND ${_kind}
        SOURCES "${_gsa_root}/tests/renderer/test_jce_gltf_sampler_address.c"
            "${_gsa_root}/engine/src/renderer/jce_model_texture_pool.c"
        LINK ${JCE_GLTF_ADDRESS_CORE} sdl::sdl cgltf::cgltf
        INCLUDES "${_gsa_root}/engine/include" "${_gsa_root}/engine/src"
            "${_gsa_root}/engine/src/renderer")
    target_include_directories(${_target} SYSTEM PRIVATE "$<TARGET_PROPERTY:bgfx::bgfx,INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(${_target} PRIVATE
        JCE_TEST_GLTF_ADDRESS_TYPES="${_gsa_dir}/types.inc.h"
        JCE_TEST_GLTF_ADDRESS_FLAGS="${_gsa_dir}/flags.inc.h"
        JCE_TEST_GLTF_ADDRESS_UPLOAD="${_gsa_dir}/upload.inc.h"
        JCE_TEST_GLTF_ADDRESS_MATERIALS="${_gsa_dir}/${_variant}.inc.h")
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /we4013)
    else()
        target_compile_options(${_target} PRIVATE -Werror=implicit-function-declaration)
    endif()
    set_tests_properties(${_target} PROPERTIES TIMEOUT 30)
    set_property(TEST ${_target} APPEND PROPERTY LABELS gltf sampler cpu-ports)
    if(_variant STREQUAL old_fixed_wrap)
        set_tests_properties(${_target} PROPERTIES WILL_FAIL TRUE)
    endif()
endforeach()
