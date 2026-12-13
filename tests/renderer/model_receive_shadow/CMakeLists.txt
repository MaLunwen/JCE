cmake_minimum_required(VERSION 3.20)
project(JceModelReceiveShadowControls LANGUAGES C CXX)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
endif()

# The installed Core archive is fixture support, not the candidate renderer.
# The real PBR/model owners are included by the two existing source fixtures.
find_package(JCE CONFIG REQUIRED)
find_package(bgfx CONFIG REQUIRED)
find_package(SDL3 CONFIG REQUIRED)
if(NOT TARGET JCE::Core OR NOT TARGET bgfx::bgfx OR NOT TARGET sdl::sdl)
    message(FATAL_ERROR "Use existing JCE Core, bgfx and SDL3 packages; no fetch")
endif()

# Pin the three compilation inputs of the existing verified Unity checkout.
set(_unity_files unity.c unity.h unity_internals.h)
set(_unity_hashes
    ee69607f977cf2653762cb3a84da8a122a0a5bbe6c3308ca1f59e443b1890cf5
    e20bed56a8172986ff9f65933351b8b9df62996b77045ed8787d631223fe6eb3
    c4220e36bc7c66f81a0f0b026e694865f3f33e6c8b48113dedd8db1d50ce0716)
foreach(_index RANGE 0 2)
    list(GET _unity_files ${_index} _name)
    list(GET _unity_hashes ${_index} _expected)
    set(_path "${JCE_UNITY_SOURCE_DIR}/src/${_name}")
    if(NOT EXISTS "${_path}")
        message(FATAL_ERROR "Pass the existing verified JCE_UNITY_SOURCE_DIR; no fetch")
    endif()
    file(SHA256 "${_path}" _actual)
    if(NOT _actual STREQUAL _expected)
        message(FATAL_ERROR "Unverified Unity input: ${_path}")
    endif()
endforeach()

get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("${_root}/tests/cmake/JceTestMetadata.cmake")
enable_testing()
jce_register_test_directory()
add_library(model_receive_shadow_unity STATIC "${JCE_UNITY_SOURCE_DIR}/src/unity.c")
target_include_directories(model_receive_shadow_unity SYSTEM PUBLIC "${JCE_UNITY_SOURCE_DIR}/src")

function(jce_receive_shadow_test name source)
    add_executable(${name} "${_root}/${source}" ${ARGN})
    target_include_directories(${name} BEFORE PRIVATE
        "${_root}/engine/src" "${_root}/engine/src/renderer"
        "${_root}/engine/src/middleware/scene")
    target_link_libraries(${name} PRIVATE model_receive_shadow_unity JCE::Core)
    add_test(NAME ${name} COMMAND ${name})
    jce_set_test_kind(${name} unit)
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()

jce_receive_shadow_test(test_jce_sr_prim_material_memo
    tests/middleware/scene/test_jce_sr_prim_material_memo.c)
jce_receive_shadow_test(test_jce_grass_colour_binding
    tests/middleware/scene/test_jce_grass_colour_binding.c)
target_link_libraries(test_jce_grass_colour_binding PRIVATE bgfx::bgfx)
# The complete material owner and its enum must come from the same tree.
target_include_directories(test_jce_grass_colour_binding BEFORE PRIVATE "${_root}/engine/include")
target_include_directories(test_jce_grass_colour_binding SYSTEM PRIVATE
    "$<TARGET_PROPERTY:sdl::sdl,INTERFACE_INCLUDE_DIRECTORIES>")
jce_receive_shadow_test(test_jce_model_colour_submit
    tests/renderer/test_jce_model_colour_submit.c
    "${_root}/engine/src/renderer/jce_instance_upload.c")
target_include_directories(test_jce_model_colour_submit SYSTEM PRIVATE
    "$<TARGET_PROPERTY:bgfx::bgfx,INTERFACE_INCLUDE_DIRECTORIES>")
target_compile_definitions(test_jce_model_colour_submit PRIVATE
    "JCE_TEST_MODEL_COLOUR_OWNER=\"${_root}/engine/src/renderer/jce_model.c\"")

# Complete-owner fixtures discard unrelated IO/backend functions, as their
# canonical registrations do. No device, shader tree or Engine target is built.
foreach(_target IN ITEMS test_jce_grass_colour_binding test_jce_model_colour_submit)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Gy /Gw /Zc:preprocessor)
        target_link_options(${_target} PRIVATE /OPT:REF)
    else()
        target_compile_options(${_target} PRIVATE -ffunction-sections -fdata-sections)
        if(APPLE)
            target_link_options(${_target} PRIVATE -Wl,-dead_strip)
        else()
            target_link_options(${_target} PRIVATE -Wl,--gc-sections)
        endif()
        if(WIN32)
            target_compile_options(${_target} PRIVATE -flto)
            target_link_options(${_target} PRIVATE -flto)
        endif()
    endif()
endforeach()
