# Complete owner controls. Only external service declarations are ported.
get_filename_component(_perf_overlay_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(_perf_overlay_owner "${_perf_overlay_root}/engine/src/application/jce_engine_perf_overlay.h")
set(_perf_overlay_fixture "${CMAKE_CURRENT_LIST_DIR}/test_jce_engine_perf_overlay.c")
set(_perf_overlay_dir "${CMAKE_CURRENT_BINARY_DIR}/perf-overlay")
set(_perf_overlay_ports "${_perf_overlay_dir}/ports")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_perf_overlay_owner}")
foreach(_perf_overlay_header IN ITEMS
    jce/jce_version.h jce/os/core/jce_timer.h jce/renderer/jce_primitives.h
    jce/renderer/jce_renderer.h jce/renderer/jce_text.h jce/os/platform/jce_window.h
    emscripten.h emscripten/heap.h)
    jce_test_write_if_changed("${_perf_overlay_ports}/${_perf_overlay_header}"
        "/* Typed fixture declarations are in tests/application/perf_overlay/ports.h. */\n")
endforeach()

file(READ "${_perf_overlay_owner}" _perf_overlay_source)
set(_perf_overlay_policy "    float scale=fminf(width,height)/1200.0f;")
string(FIND "${_perf_overlay_source}" "${_perf_overlay_policy}" _perf_overlay_offset)
string(FIND "${_perf_overlay_source}" "${_perf_overlay_policy}" _perf_overlay_last REVERSE)
if(_perf_overlay_offset LESS 0 OR NOT _perf_overlay_offset EQUAL _perf_overlay_last)
    message(FATAL_ERROR "F3 overlay control requires one actual proportional scale owner")
endif()
foreach(_perf_overlay_mutation IN ITEMS old_scale fixed_cap)
    if(_perf_overlay_mutation STREQUAL "old_scale")
        set(_perf_overlay_old "    float scale=fminf(fmaxf(0.62f, fminf(width, height) / 720.0f),\n                 fminf(width / 368.0f, 0.8f * height / 252.0f));")
    else()
        set(_perf_overlay_old "    float scale=fminf(fminf(0.90f, fmaxf(0.62f, fminf(width, height) / 720.0f)),\n                 fminf(width / 368.0f, 0.8f * height / 252.0f));")
    endif()
    string(REPLACE "${_perf_overlay_policy}" "${_perf_overlay_old}"
        _perf_overlay_mutant "${_perf_overlay_source}")
    jce_test_write_if_changed(
        "${_perf_overlay_dir}/jce_engine_perf_overlay_${_perf_overlay_mutation}.h"
        "${_perf_overlay_mutant}")
endforeach()

foreach(_perf_overlay_variant IN ITEMS native old_scale fixed_cap web web_old_scale web_fixed_cap)
    if(_perf_overlay_variant STREQUAL "native")
        set(_perf_overlay_target test_jce_engine_perf_overlay)
    else()
        set(_perf_overlay_target "test_jce_engine_perf_overlay_${_perf_overlay_variant}")
    endif()
    set(_perf_overlay_kind unit)
    if(_perf_overlay_variant MATCHES "(old_scale|fixed_cap)$")
        set(_perf_overlay_kind contract)
    endif()
    jce_add_unit_test(${_perf_overlay_target}
        KIND ${_perf_overlay_kind}
        SOURCES "${_perf_overlay_fixture}"
        INCLUDES "${_perf_overlay_ports}" "${_perf_overlay_root}/engine/src")
    if(MSVC)
        target_compile_options(${_perf_overlay_target} PRIVATE /Zc:preprocessor)
    else()
        target_link_libraries(${_perf_overlay_target} PRIVATE m)
    endif()
    if(_perf_overlay_variant MATCHES "^web")
        target_compile_definitions(${_perf_overlay_target} PRIVATE JCE_PLATFORM_WEB=1)
    else()
        target_compile_definitions(${_perf_overlay_target} PRIVATE JCE_PLATFORM_WEB=0)
    endif()
    if(_perf_overlay_kind STREQUAL "contract")
        string(REGEX REPLACE "^web_" "" _perf_overlay_mutation "${_perf_overlay_variant}")
        set(_perf_overlay_old_path
            "${_perf_overlay_dir}/jce_engine_perf_overlay_${_perf_overlay_mutation}.h")
        target_compile_definitions(${_perf_overlay_target} PRIVATE
            JCE_TEST_PERF_OVERLAY_OWNER="${_perf_overlay_old_path}")
        set_tests_properties(${_perf_overlay_target} PROPERTIES WILL_FAIL TRUE)
    endif()
    list(APPEND _perf_overlay_targets ${_perf_overlay_target})
endforeach()
add_custom_target(jce_f3_overlay_checks DEPENDS ${_perf_overlay_targets})

# Node is an optional CPU test host for the actual embedded JavaScript bodies.
# It is not an Engine runtime dependency and does not certify browser pixels.
find_program(_perf_overlay_node NAMES node nodejs)
if(_perf_overlay_node)
    foreach(_perf_overlay_variant IN ITEMS normal double_dpr)
        set(_perf_overlay_target test_jce_engine_perf_overlay_web_adapter)
        set(_perf_overlay_kind unit)
        set(_perf_overlay_js_args "")
        if(_perf_overlay_variant STREQUAL "double_dpr")
            set(_perf_overlay_target test_jce_engine_perf_overlay_web_adapter_double_dpr)
            set(_perf_overlay_kind contract)
            list(APPEND _perf_overlay_js_args --double-dpr)
        endif()
        add_test(NAME ${_perf_overlay_target} COMMAND "${_perf_overlay_node}"
            "${CMAKE_CURRENT_LIST_DIR}/perf_overlay/test_web_adapter.cjs"
            "${_perf_overlay_owner}" ${_perf_overlay_js_args})
        jce_set_test_kind("${_perf_overlay_target}" "${_perf_overlay_kind}")
        set_tests_properties(${_perf_overlay_target} PROPERTIES
            TIMEOUT 30 ENVIRONMENT "${JCE_TEST_ENVIRONMENT}")
        set_property(GLOBAL APPEND PROPERTY JCE_TESTS_WITH_ENV "${_perf_overlay_target}")
        # The JS negative control validates its specific expected assertions;
        # ordinary setup/extraction errors must remain failures.
    endforeach()
else()
    jce_test_suite_skipped("f3-overlay-web-adapter"
        "Node.js unavailable: embedded JavaScript CPU controls are not registered")
endif()
unset(_perf_overlay_root)
unset(_perf_overlay_owner)
unset(_perf_overlay_fixture)
unset(_perf_overlay_dir)
unset(_perf_overlay_ports)
unset(_perf_overlay_header)
unset(_perf_overlay_source)
unset(_perf_overlay_policy)
unset(_perf_overlay_old)
unset(_perf_overlay_offset)
unset(_perf_overlay_last)
unset(_perf_overlay_mutant)
unset(_perf_overlay_mutation)
unset(_perf_overlay_old_path)
unset(_perf_overlay_variant)
unset(_perf_overlay_target)
unset(_perf_overlay_kind)
unset(_perf_overlay_targets)
unset(_perf_overlay_js_args)
