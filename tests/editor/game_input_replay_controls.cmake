# Actual JIRC owner -> complete Editor bridge -> real Runtime/Lua pointer host.
set(_gameplay_dir "${CMAKE_CURRENT_BINARY_DIR}/gameplay-input")
if(NOT Python3_EXECUTABLE)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/editor/prepare_gameplay_input_controls.py"
    --root "${CMAKE_SOURCE_DIR}" --out "${_gameplay_dir}"
    RESULT_VARIABLE _gameplay_result ERROR_VARIABLE _gameplay_error TIMEOUT 30)
if(NOT _gameplay_result EQUAL 0)
    message(FATAL_ERROR "Actual gameplay input owner preparation failed: ${_gameplay_error}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_play.cpp"
    "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_gameplay_input.h"
    "${CMAKE_SOURCE_DIR}/editor/src/jce_editor_main.cpp"
    "${CMAKE_SOURCE_DIR}/editor/src/panels/jce_panel_game_view.cpp"
    "${CMAKE_SOURCE_DIR}/editor/src/panels/jce_panel_input_manager.cpp"
    "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor.cpp")
set(_replay_bridge "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_game_input_bridge.cpp")
file(READ "${_replay_bridge}" _replay_source)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_replay_bridge}")
set(_replay_wire "    if (!jce_input_snapshot_was_replayed(input)) {")
string(FIND "${_replay_source}" "${_replay_wire}" _replay_first)
string(FIND "${_replay_source}" "${_replay_wire}" _replay_last REVERSE)
if(_replay_first LESS 0 OR NOT _replay_first EQUAL _replay_last)
    message(FATAL_ERROR "Replay control requires the complete bridge's unique origin gate")
endif()
foreach(_replay_case IN ITEMS current old_replay_source old_gameplay_mask missing_modal_fence
        old_gameplay_numeric missing_binding_lookup old_gameplay_origin duplicate_edges)
    set(_replay_path "${_replay_bridge}")
    set(_replay_target test_jce_editor_game_input_replay)
    set(_replay_kind unit)
    set(_gameplay_variant "${_replay_case}")
    if(_replay_case STREQUAL "old_replay_source")
        set(_gameplay_variant current)
        string(REPLACE "${_replay_wire}" "    if (true) { /* old bridge ignored applied replay */" _replay_old "${_replay_source}")
        set(_replay_path "${CMAKE_CURRENT_BINARY_DIR}/game-input-mutation/old_replay_source.cpp")
        jce_test_write_if_changed("${_replay_path}" "${_replay_old}")
        set(_replay_target test_jce_editor_game_input_replay_old_source)
        set(_replay_kind contract)
    elseif(NOT _replay_case STREQUAL "current")
        string(APPEND _replay_target "_${_replay_case}")
        set(_replay_kind contract)
    endif()
    jce_add_cxx_test(${_replay_target} KIND ${_replay_kind}
        SOURCES "${CMAKE_SOURCE_DIR}/tests/editor/test_jce_editor_game_input_replay.cpp" "${_replay_path}"
        LINK JCE jce_tools_imgui INCLUDES "${CMAKE_SOURCE_DIR}/editor/src/core")
    target_compile_features(${_replay_target} PRIVATE cxx_std_20)
    target_compile_definitions(${_replay_target} PRIVATE
        JCE_GAMEPLAY_HEADER_OWNER="${_gameplay_dir}/${_gameplay_variant}_header.h"
        JCE_GAMEPLAY_BIND_TYPES_OWNER="${_gameplay_dir}/bind_types.inc.h"
        JCE_GAMEPLAY_SCANCODE_OWNER="${_gameplay_dir}/scancode.inc.h"
        JCE_GAMEPLAY_BIND_QUERY_OWNER="${_gameplay_dir}/${_gameplay_variant}_bindings.inc.h"
        JCE_GAMEPLAY_PREPARE_OWNER="${_gameplay_dir}/${_gameplay_variant}_prepare.inc.h"
        JCE_GAMEPLAY_STEP_OWNER="${_gameplay_dir}/step.inc.h"
        JCE_GAMEPLAY_PAUSED_OWNER="${_gameplay_dir}/paused.inc.h")
    # Isolate host files when positive and ordinary negative controls run together.
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${_replay_target}-files")
    set_tests_properties(${_replay_target} PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${_replay_target}-files")
    if(_replay_kind STREQUAL "contract")
        set_tests_properties(${_replay_target} PROPERTIES WILL_FAIL TRUE)
    endif()
endforeach()
jce_add_cxx_test(test_jce_editor_gameplay_input KIND unit
    SOURCES "${CMAKE_SOURCE_DIR}/tests/editor/test_jce_editor_gameplay_input.cpp" LINK jce_core)
foreach(_replay_cleanup IN ITEMS bridge source wire first last case path target kind old)
    unset(_replay_${_replay_cleanup})
endforeach()
unset(_replay_cleanup)
