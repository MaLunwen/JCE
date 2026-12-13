cmake_minimum_required(VERSION 3.20)
project(JcePublicUiContentControls LANGUAGES C CXX)
# Explicit cached inputs only. This fixture does not run Conan or fetch sources.
get_filename_component(JCE_REPOSITORY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
if(NOT JCE_SDK_DIR OR NOT EXISTS "${JCE_SDK_DIR}/lib/cmake/JCE/JCEConfig.cmake")
    message(FATAL_ERROR "Pass an existing matching -DJCE_SDK_DIR")
endif()
if(NOT JCE_UNITY_SOURCE_DIR OR NOT EXISTS "${JCE_UNITY_SOURCE_DIR}/src/unity.c")
    message(FATAL_ERROR "Pass the existing immutable -DJCE_UNITY_SOURCE_DIR; no fetch is performed")
endif()
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
find_package(JCE CONFIG REQUIRED PATHS "${JCE_SDK_DIR}/lib/cmake/JCE" NO_DEFAULT_PATH)
find_package(SDL3 CONFIG REQUIRED)
find_package(SDL3_image CONFIG REQUIRED)
find_package(bgfx CONFIG REQUIRED)
find_package(RmlUi CONFIG REQUIRED)
include(CTest)
function(jce_test_write_if_changed path content)
    if(EXISTS "${path}")
        file(READ "${path}" previous)
        if(previous STREQUAL content)
            return()
        endif()
    endif()
    get_filename_component(parent "${path}" DIRECTORY)
    file(MAKE_DIRECTORY "${parent}")
    file(WRITE "${path}" "${content}")
endfunction()
add_library(ui_controls_unity STATIC "${JCE_UNITY_SOURCE_DIR}/src/unity.c")
target_include_directories(ui_controls_unity SYSTEM PUBLIC "${JCE_UNITY_SOURCE_DIR}/src")
set(_ui_root "${JCE_REPOSITORY_ROOT}/engine/src/middleware/ui")
# Compile the current path owner once: the cached SDK predates this additive API.
add_library(ui_controls_path STATIC "${JCE_REPOSITORY_ROOT}/engine/src/os/core/jce_path.c")
target_include_directories(ui_controls_path BEFORE PRIVATE
    "${JCE_REPOSITORY_ROOT}/engine/include" "${JCE_REPOSITORY_ROOT}/engine/src")
target_link_libraries(ui_controls_path PUBLIC JCE::Core)

function(add_ui_control name source)
    add_executable(${name} "${JCE_REPOSITORY_ROOT}/tests/middleware/ui/${source}" ${ARGN})
    target_include_directories(${name} BEFORE PRIVATE
        "${JCE_REPOSITORY_ROOT}/engine/include" "${JCE_REPOSITORY_ROOT}/engine/src"
        "${JCE_REPOSITORY_ROOT}/engine/src/renderer/internal" "${_ui_root}")
    target_link_libraries(${name} PRIVATE ui_controls_unity ui_controls_path JCE::Core
        SDL3::SDL3 SDL3_image::SDL3_image bgfx::bgfx)
    target_compile_definitions(${name} PRIVATE
        JCE_UI_CONTENT_TEST_ROOT="${CMAKE_CURRENT_BINARY_DIR}/${name}-files")
    if(MSVC)
        target_compile_options(${name} PRIVATE /Zc:preprocessor /wd4244 /wd4267)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 20 RUN_SERIAL TRUE LABELS "domain:engine;ui;cpu")
endfunction()
add_ui_control(test_jce_ui_content test_jce_ui_content.c)
add_ui_control(test_jce_ui_host_path ../../os/core/test_jce_path.c)
add_ui_control(test_jce_ui_image_bounded test_jce_ui_image_bounded.c)
# Compile the actual C facade and Rml bridge against current public headers. No
# renderer/context is created; this target is syntax/bridge coverage only.
add_library(test_jce_ui_bridge_headers OBJECT
    "${_ui_root}/jce_ui.c" "${_ui_root}/jce_ui_content.c" "${_ui_root}/jce_ui_rmlui.cpp"
    "${JCE_REPOSITORY_ROOT}/tests/middleware/ui/test_jce_ui_content_headers.cpp")
target_include_directories(test_jce_ui_bridge_headers BEFORE PRIVATE
    "${JCE_REPOSITORY_ROOT}/engine/include" "${JCE_REPOSITORY_ROOT}/engine/src" "${_ui_root}")
target_link_libraries(test_jce_ui_bridge_headers PRIVATE JCE::Core SDL3::SDL3 RmlUi::RmlUi bgfx::bgfx)
# Existing real Rml fixture with the Noop backend: no physical GPU or window.
if(NOT JCE_DOCTEST_SOURCE_DIR OR NOT EXISTS "${JCE_DOCTEST_SOURCE_DIR}/doctest/doctest.h")
    message(FATAL_ERROR "Pass the existing immutable -DJCE_DOCTEST_SOURCE_DIR; no fetch is performed")
endif()
add_executable(test_jce_ui_host_rml_noop
    "${JCE_REPOSITORY_ROOT}/tests/middleware/ui/test_jce_rml_default_fonts.cpp"
    "${_ui_root}/jce_ui.c" "${_ui_root}/jce_ui_content.c" "${_ui_root}/jce_rml_font_bytes.c")
target_include_directories(test_jce_ui_host_rml_noop BEFORE PRIVATE
    "${JCE_REPOSITORY_ROOT}/engine/include" "${JCE_REPOSITORY_ROOT}/engine/src" "${_ui_root}"
    "${JCE_DOCTEST_SOURCE_DIR}/doctest")
target_link_libraries(test_jce_ui_host_rml_noop PRIVATE ui_controls_path JCE::Core
    SDL3::SDL3 RmlUi::RmlUi bgfx::bgfx)
target_compile_definitions(test_jce_ui_host_rml_noop PRIVATE
    jce_host_default_font=jce_test_rml_host_default_font
    JCE_RML_TEST_STOCK_FONT="${JCE_REPOSITORY_ROOT}/engine/ui/fonts/Aileron-Regular.ttf"
    JCE_RML_TEST_STOCK_UI="${JCE_REPOSITORY_ROOT}/engine/ui"
    JCE_RML_TEST_OUTPUT_BASE="${CMAKE_CURRENT_BINARY_DIR}/test_jce_ui_host_rml_noop-fixtures")
add_test(NAME test_jce_ui_host_rml_noop COMMAND test_jce_ui_host_rml_noop --no-colors=true)
set_tests_properties(test_jce_ui_host_rml_noop PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
    LABELS "domain:engine;ui;cpu;noop")
# The same real Rml/Noop cases must fail if host source binding is omitted.
file(READ "${_ui_root}/jce_ui_rmlui.cpp" _host_backend)
set(_host_backend_wire "(host_root && !jce_ui_content_init_host_root(&b->content, host_root))")
string(FIND "${_host_backend}" "${_host_backend_wire}" _host_backend_first)
string(FIND "${_host_backend}" "${_host_backend_wire}" _host_backend_last REVERSE)
if(_host_backend_first LESS 0 OR NOT _host_backend_first EQUAL _host_backend_last)
    message(FATAL_ERROR "UI Noop host-source control requires one actual initialization wire")
endif()
string(REPLACE "${_host_backend_wire}" "false" _host_backend_old "${_host_backend}")
set(_host_backend_mutant "${CMAKE_CURRENT_BINARY_DIR}/jce_ui_rmlui_missing_host_source.cpp")
jce_test_write_if_changed("${_host_backend_mutant}" "${_host_backend_old}")
add_executable(test_jce_ui_host_rml_noop_missing_source
    "${JCE_REPOSITORY_ROOT}/tests/middleware/ui/test_jce_rml_default_fonts.cpp"
    "${_ui_root}/jce_ui.c" "${_ui_root}/jce_ui_content.c" "${_ui_root}/jce_rml_font_bytes.c")
target_include_directories(test_jce_ui_host_rml_noop_missing_source BEFORE PRIVATE
    $<TARGET_PROPERTY:test_jce_ui_host_rml_noop,INCLUDE_DIRECTORIES>)
target_compile_definitions(test_jce_ui_host_rml_noop_missing_source PRIVATE
    $<TARGET_PROPERTY:test_jce_ui_host_rml_noop,COMPILE_DEFINITIONS>
    JCE_RML_OWNER_SOURCE="${_host_backend_mutant}")
target_link_libraries(test_jce_ui_host_rml_noop_missing_source PRIVATE ui_controls_path JCE::Core
    SDL3::SDL3 RmlUi::RmlUi bgfx::bgfx)
add_test(NAME test_jce_ui_host_rml_noop_missing_source
    COMMAND test_jce_ui_host_rml_noop_missing_source --no-colors=true --test-case=*host*)
set_tests_properties(test_jce_ui_host_rml_noop_missing_source PROPERTIES
    TIMEOUT 40 RUN_SERIAL TRUE WILL_FAIL TRUE LABELS "domain:engine;ui;cpu;noop")
# Ordinary old-normalizer control retains all new path assertions.
file(READ "${JCE_REPOSITORY_ROOT}/engine/src/os/core/jce_path.c" _host_path_owner)
set(_host_path_wire "return s_path_normalize(out, out_size, path, root);")
string(REPLACE "${_host_path_wire}" "return jce_path_normalize(out, out_size, path);"
    _host_path_old "${_host_path_owner}")
if(_host_path_old STREQUAL _host_path_owner)
    message(FATAL_ERROR "Native-root control did not change the actual protected-root wire")
endif()
set(_host_path_dir "${CMAKE_CURRENT_BINARY_DIR}/old-native-root/os/core")
file(MAKE_DIRECTORY "${_host_path_dir}")
jce_test_write_if_changed("${_host_path_dir}/jce_path.c" "${_host_path_old}")
add_ui_control(test_jce_ui_host_path_old_native ../../os/core/test_jce_path.c)
target_include_directories(test_jce_ui_host_path_old_native BEFORE PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/old-native-root")
set_tests_properties(test_jce_ui_host_path_old_native PROPERTIES WILL_FAIL TRUE)
# Ordinary failing negative controls remove actual policy/predecode wires. Their
# data remain tiny, so the failure never attempts a large or adversarial decode.
file(READ "${_ui_root}/jce_ui_content.c" _content)
string(REPLACE "if (source->policy == JCE_UI_CONTENT_PAK_ONLY)"
    "if (false)" _old_content "${_content}")
string(REPLACE "if (source->policy != JCE_UI_CONTENT_VFS_COMPAT) return JCE_FS_PAK_READ_FAILED;"
    "if (false) return JCE_FS_PAK_READ_FAILED;" _old_content "${_old_content}")
if(_old_content STREQUAL _content)
    message(FATAL_ERROR "UI content negative control did not remove actual policy wire")
endif()
jce_test_write_if_changed("${CMAKE_CURRENT_BINARY_DIR}/jce_ui_content_old_fallback.c" "${_old_content}")
add_ui_control(test_jce_ui_content_old_fallback test_jce_ui_content.c)
target_compile_definitions(test_jce_ui_content_old_fallback PRIVATE
    JCE_UI_CONTENT_OWNER="${CMAKE_CURRENT_BINARY_DIR}/jce_ui_content_old_fallback.c")
set_tests_properties(test_jce_ui_content_old_fallback PROPERTIES WILL_FAIL TRUE)
# Complete actual content-owner controls omit only the selected host wire.
# Every variant consumes the same tiny real-file assertions as the positive.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_ui_root}/jce_ui_content.c")
foreach(_host_variant IN ITEMS missing_binding missing_cap missing_complete)
    if(_host_variant STREQUAL missing_binding)
        set(_host_needle "jce_path_join(host, sizeof host, source->host_root, key)")
        set(_host_replacement "jce_path_join(host, sizeof host, \"\", key)")
    elseif(_host_variant STREQUAL missing_cap)
        set(_host_needle "jce_fs_host_read_capped(host, limit, &read, &total)")
        set(_host_replacement "jce_fs_host_read_capped(host, UINT64_MAX, &read, &total)")
    else()
        set(_host_needle "if (read != total || read > limit)")
        set(_host_replacement "if (read > limit)")
    endif()
    string(FIND "${_content}" "${_host_needle}" _host_first)
    string(FIND "${_content}" "${_host_needle}" _host_last REVERSE)
    if(_host_first LESS 0 OR NOT _host_first EQUAL _host_last)
        message(FATAL_ERROR "UI host ${_host_variant} control requires one actual wire")
    endif()
    string(REPLACE "${_host_needle}" "${_host_replacement}" _host_body "${_content}")
    set(_host_path "${CMAKE_CURRENT_BINARY_DIR}/jce_ui_content_${_host_variant}.c")
    set(_host_previous "")
    if(EXISTS "${_host_path}")
        file(READ "${_host_path}" _host_previous)
    endif()
    if(NOT _host_previous STREQUAL _host_body)
        file(WRITE "${_host_path}" "${_host_body}")
    endif()
    set(_host_target "test_jce_ui_content_${_host_variant}")
    add_ui_control(${_host_target} test_jce_ui_content.c)
    target_compile_definitions(${_host_target} PRIVATE JCE_UI_CONTENT_OWNER="${_host_path}")
    set_tests_properties(${_host_target} PROPERTIES WILL_FAIL TRUE)
endforeach()
foreach(_host_variable IN ITEMS variant needle replacement first last body path previous target)
    unset(_host_${_host_variable})
endforeach()
unset(_host_variable)
file(READ "${JCE_REPOSITORY_ROOT}/engine/src/renderer/jce_image.c" _image)
string(REPLACE "(uint32_t)width > max_dimension" "false" _old_image "${_image}")
string(REPLACE "(uint32_t)height > max_dimension" "false" _old_image "${_old_image}")
string(REPLACE "(uint64_t)width * (uint64_t)height > max_pixels" "false" _old_image "${_old_image}")
if(_old_image STREQUAL _image)
    message(FATAL_ERROR "UI image negative control did not remove actual predecode limits")
endif()
jce_test_write_if_changed("${CMAKE_CURRENT_BINARY_DIR}/jce_image_old_limits.c" "${_old_image}")
add_ui_control(test_jce_ui_image_old_limits test_jce_ui_image_bounded.c)
target_compile_definitions(test_jce_ui_image_old_limits PRIVATE
    JCE_UI_IMAGE_OWNER="${CMAKE_CURRENT_BINARY_DIR}/jce_image_old_limits.c")
set_tests_properties(test_jce_ui_image_old_limits PROPERTIES WILL_FAIL TRUE)

# Reuse the exact same owned document-control source composition as the normal
# engine test catalog; only its lightweight target adapter differs here.
function(jce_add_unit_test name)
    cmake_parse_arguments(ARG "" "KIND" "SOURCES;LINK;INCLUDES" ${ARGN})
    list(POP_FRONT ARG_SOURCES first_source)
    add_ui_control(${name} "${first_source}" ${ARG_SOURCES})
endfunction()
include("${JCE_REPOSITORY_ROOT}/tests/middleware/ui/doc_source_controls.cmake")

include("${JCE_REPOSITORY_ROOT}/tests/middleware/ui/render_ownership_controls.cmake")
