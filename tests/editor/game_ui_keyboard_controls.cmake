# Actual panel focus publication + complete document input owner, real ImGui CPU docking.
set(_game_ui_panel "${CMAKE_SOURCE_DIR}/editor/src/panels/jce_panel_game_view.cpp")
set(_game_ui_render "${CMAKE_SOURCE_DIR}/editor/src/scene/jce_editor_game_render.cpp")
set(_game_ui_bridge "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_game_input_bridge.cpp")
set(_game_ui_types "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_game_input_bridge.h")
set(_game_ui_layout "${CMAKE_SOURCE_DIR}/editor/src/ui/jce_editor_layout.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_game_ui_panel}" "${_game_ui_render}" "${_game_ui_bridge}" "${_game_ui_types}" "${_game_ui_layout}" "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_game_ui_diag.h")
file(READ "${_game_ui_panel}" _game_ui_panel_source)
file(READ "${_game_ui_render}" _game_ui_render_source)
file(READ "${_game_ui_bridge}" _game_ui_bridge_source)
file(READ "${_game_ui_types}" _game_ui_types_source)
file(READ "${_game_ui_layout}" _game_ui_layout_source)
function(_jce_game_ui_once source needle output)
    string(FIND "${source}" "${needle}" first)
    string(FIND "${source}" "${needle}" last REVERSE)
    if(first LESS 0 OR NOT first EQUAL last)
        message(FATAL_ERROR "Game UI keyboard control requires one actual wire: ${needle}")
    endif()
    set(${output} ${first} PARENT_SCOPE)
endfunction()
function(_jce_game_ui_extract source start_marker end_marker output)
    _jce_game_ui_once("${source}" "${start_marker}" first)
    _jce_game_ui_once("${source}" "${end_marker}" end)
    if(end LESS_EQUAL first)
        message(FATAL_ERROR "Game UI keyboard owner bounds are invalid")
    endif()
    math(EXPR length "${end}-${first}")
    string(SUBSTRING "${source}" ${first} ${length} body)
    set(${output} "${body}" PARENT_SCOPE)
endfunction()
_jce_game_ui_extract("${_game_ui_types_source}" "enum JceEditorGameInputOwner {"
    "struct JceEditorGameInputSample {" _game_ui_viewport)
_jce_game_ui_extract("${_game_ui_panel_source}" "    input_viewport.focused ="
    "    input_viewport.pointer_x =" _game_ui_focus)
_jce_game_ui_extract("${_game_ui_render_source}"
    "bool jce_editor_game_render_prepare_document_input(JceScene *scene,"
    "bool jce_editor_game_render_has_virtual_camera(void)" _game_ui_prepare)
_jce_game_ui_extract("${_game_ui_layout_source}" "            ImGuiWindowFlags mflags ="
    "            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));\n            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding" _game_ui_max_flags)
# Consume the deferred request exactly where layout owns it. The max slice
# starts after the existing border-style push and is empty in the old owner.
_jce_game_ui_once("${_game_ui_layout_source}" "        if (s_focus_game_view" _game_ui_dock_start)
string(SUBSTRING "${_game_ui_layout_source}" ${_game_ui_dock_start} -1 _game_ui_dock_tail)
string(FIND "${_game_ui_dock_tail}" "        jce_editor_panel_default_pose(lbl);" _game_ui_dock_length)
if(_game_ui_dock_length LESS 1)
    message(FATAL_ERROR "Game UI deferred dock focus boundary is missing")
endif()
string(SUBSTRING "${_game_ui_dock_tail}" 0 ${_game_ui_dock_length} _game_ui_dock_request)
set(_game_ui_max_start_marker "            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);")
_jce_game_ui_once("${_game_ui_layout_source}" "            if (ImGui::Begin(\"###viewport_maximized\", nullptr, mflags)) {" _game_ui_max_end)
string(SUBSTRING "${_game_ui_layout_source}" 0 ${_game_ui_max_end} _game_ui_max_prefix)
string(FIND "${_game_ui_max_prefix}" "${_game_ui_max_start_marker}" _game_ui_max_start REVERSE)
if(_game_ui_max_start LESS 0)
    message(FATAL_ERROR "Game UI deferred max focus boundary is missing")
endif()
string(LENGTH "${_game_ui_max_start_marker}" _game_ui_marker_length)
math(EXPR _game_ui_max_start "${_game_ui_max_start}+${_game_ui_marker_length}")
math(EXPR _game_ui_max_length "${_game_ui_max_end}-${_game_ui_max_start}")
string(SUBSTRING "${_game_ui_layout_source}" ${_game_ui_max_start} ${_game_ui_max_length} _game_ui_max_request)
set(_game_ui_dir "${CMAKE_CURRENT_BINARY_DIR}/game-ui-keyboard")
if(NOT Python3_EXECUTABLE)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()
execute_process(COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/tools/tests/test_rml_scene_batch.py"
    --source-root "${CMAKE_SOURCE_DIR}" --build-dir "${_game_ui_dir}/rml" --prepare-only
    RESULT_VARIABLE _game_ui_result ERROR_VARIABLE _game_ui_error OUTPUT_QUIET TIMEOUT 30)
if(NOT _game_ui_result EQUAL 0)
    message(FATAL_ERROR "Game UI keyboard overlay preparation failed: ${_game_ui_error}")
endif()
jce_test_write_if_changed("${_game_ui_dir}/viewport.inc.h" "${_game_ui_viewport}")
jce_test_write_if_changed("${_game_ui_dir}/max_flags.inc.h" "${_game_ui_max_flags}")
jce_test_write_if_changed("${_game_ui_dir}/dock_request.inc.h" "${_game_ui_dock_request}")
jce_test_write_if_changed("${_game_ui_dir}/max_request.inc.h" "${_game_ui_max_request}")
file(READ "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_gameplay_input.h" _game_ui_gameplay_source)
_jce_game_ui_extract("${_game_ui_gameplay_source}" "inline bool jce_editor_gameplay_masked"
    "struct JceEditorGameplayReplayState" _game_ui_gameplay_mask)
jce_test_write_if_changed("${_game_ui_dir}/gameplay_mask.inc.h" "${_game_ui_gameplay_mask}")
foreach(_game_ui_variant IN ITEMS current old_pointer_gate missing_host_focus broad_dock_focus missing_visibility missing_diag_budget old_deferred_focus old_replay_gate missing_replay_owner missing_replay_origin)
    set(_game_ui_focus_body "${_game_ui_focus}")
    set(_game_ui_prepare_body "${_game_ui_prepare}")
    set(_game_ui_diag_owner "core/jce_editor_game_ui_diag.h")
    set(_game_ui_dock_body "${_game_ui_dock_request}")
    set(_game_ui_max_body "${_game_ui_max_request}")
    if(_game_ui_variant STREQUAL "old_pointer_gate")
        set(_game_ui_needle "(viewport.keyboard_focused || replay_keyboard) ? input : nullptr")
        _jce_game_ui_once("${_game_ui_prepare_body}" "${_game_ui_needle}" _game_ui_position)
        string(REPLACE "${_game_ui_needle}" "(viewport.focused || replay_keyboard) ? input : nullptr"
            _game_ui_prepare_body "${_game_ui_prepare_body}")
    elseif(_game_ui_variant STREQUAL "missing_host_focus")
        set(_game_ui_needle "input_viewport.keyboard_focused = !pointer_io.AppFocusLost &&")
        _jce_game_ui_once("${_game_ui_focus_body}" "${_game_ui_needle}" _game_ui_position)
        string(REPLACE "${_game_ui_needle}" "input_viewport.keyboard_focused ="
            _game_ui_focus_body "${_game_ui_focus_body}")
    elseif(_game_ui_variant STREQUAL "broad_dock_focus")
        set(_game_ui_needle "ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)")
        _jce_game_ui_once("${_game_ui_focus_body}" "${_game_ui_needle}" _game_ui_position)
        string(REPLACE "${_game_ui_needle}"
            "ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_DockHierarchy)"
            _game_ui_focus_body "${_game_ui_focus_body}")
    elseif(_game_ui_variant STREQUAL "old_deferred_focus")
        set(_game_ui_needle "s_focus_game_view && frame_maximized != JCE_PANEL_GAME_VIEW")
        _jce_game_ui_once("${_game_ui_dock_body}" "${_game_ui_needle}" _game_ui_position)
        string(REPLACE "${_game_ui_needle}" "s_focus_game_view" _game_ui_dock_body "${_game_ui_dock_body}")
        set(_game_ui_max_body "")
    elseif(_game_ui_variant STREQUAL "missing_diag_budget")
        file(READ "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_game_ui_diag.h" _game_ui_diag_source)
        string(REPLACE "state.rows >= 64" "false" _game_ui_diag_source "${_game_ui_diag_source}")
        set(_game_ui_diag_owner "${_game_ui_dir}/missing_diag_budget.h")
        jce_test_write_if_changed("${_game_ui_diag_owner}" "${_game_ui_diag_source}")
    elseif(_game_ui_variant STREQUAL "missing_visibility")
        set(_game_ui_needle "viewport.visible &&\n        (viewport.keyboard_focused || replay_keyboard) ? input : nullptr")
        _jce_game_ui_once("${_game_ui_prepare_body}" "${_game_ui_needle}" _game_ui_position)
        string(REPLACE "${_game_ui_needle}" "(viewport.keyboard_focused || replay_keyboard) ? input : nullptr"
            _game_ui_prepare_body "${_game_ui_prepare_body}")
    elseif(_game_ui_variant STREQUAL "old_replay_gate")
        set(_game_ui_needle "viewport.keyboard_focused || replay_keyboard")
        _jce_game_ui_once("${_game_ui_prepare_body}" "${_game_ui_needle}" _game_ui_position)
        string(REPLACE "${_game_ui_needle}" "viewport.keyboard_focused"
            _game_ui_prepare_body "${_game_ui_prepare_body}")
    elseif(_game_ui_variant STREQUAL "missing_replay_owner")
        set(_game_ui_needle "g.play_runtime && input &&")
        _jce_game_ui_once("${_game_ui_prepare_body}" "${_game_ui_needle}" _game_ui_position)
        string(REPLACE "${_game_ui_needle}" "input &&"
            _game_ui_prepare_body "${_game_ui_prepare_body}")
    elseif(_game_ui_variant STREQUAL "missing_replay_origin")
        set(_game_ui_needle "jce_input_snapshot_was_replayed(input)")
        _jce_game_ui_once("${_game_ui_prepare_body}" "${_game_ui_needle}" _game_ui_position)
        string(REPLACE "${_game_ui_needle}" "true /* request alone is not replay evidence */"
            _game_ui_prepare_body "${_game_ui_prepare_body}")
    endif()
    jce_test_write_if_changed("${_game_ui_dir}/${_game_ui_variant}_dock_request.inc.h" "${_game_ui_dock_body}")
    jce_test_write_if_changed("${_game_ui_dir}/${_game_ui_variant}_max_request.inc.h" "${_game_ui_max_body}")
    jce_test_write_if_changed("${_game_ui_dir}/${_game_ui_variant}_focus.inc.h" "${_game_ui_focus_body}")
    jce_test_write_if_changed("${_game_ui_dir}/${_game_ui_variant}_prepare.inc.h" "${_game_ui_prepare_body}")
    set(_game_ui_target "test_jce_editor_game_ui_keyboard")
    set(_game_ui_kind integration)
    if(NOT _game_ui_variant STREQUAL "current")
        string(APPEND _game_ui_target "_${_game_ui_variant}")
        set(_game_ui_kind contract)
    endif()
    jce_add_cxx_test(${_game_ui_target} KIND ${_game_ui_kind}
        SOURCES "${CMAKE_SOURCE_DIR}/tests/editor/test_jce_editor_game_ui_keyboard.cpp"
        LINK jce_tools_imgui
        INCLUDES "${_game_ui_dir}/rml/current/ports" "${CMAKE_SOURCE_DIR}/tests/application")
    target_compile_features(${_game_ui_target} PRIVATE cxx_std_20)
    target_compile_definitions(${_game_ui_target} PRIVATE
        JCE_GAME_UI_VIEWPORT_OWNER="${_game_ui_dir}/viewport.inc.h"
        JCE_GAME_UI_MAX_FLAGS_OWNER="${_game_ui_dir}/max_flags.inc.h"
        JCE_GAME_UI_DOCK_REQUEST_OWNER="${_game_ui_dir}/${_game_ui_variant}_dock_request.inc.h"
        JCE_GAME_UI_MAX_REQUEST_OWNER="${_game_ui_dir}/${_game_ui_variant}_max_request.inc.h"
        JCE_GAME_UI_DIAG_OWNER="${_game_ui_diag_owner}"
        JCE_GAME_UI_FOCUS_OWNER="${_game_ui_dir}/${_game_ui_variant}_focus.inc.h"
        JCE_GAME_UI_PREPARE_OWNER="${_game_ui_dir}/${_game_ui_variant}_prepare.inc.h")
    target_compile_definitions(${_game_ui_target} PRIVATE
        JCE_GAMEPLAY_MASK_OWNER="${_game_ui_dir}/gameplay_mask.inc.h")
    if(_game_ui_kind STREQUAL "contract")
        set_tests_properties(${_game_ui_target} PROPERTIES WILL_FAIL TRUE)
    endif()
endforeach()
add_test(NAME test_jce_editor_game_ui_keyboard_diagnostic_enabled
    COMMAND test_jce_editor_game_ui_keyboard --no-colors "--test-case=*diagnostic*")
set_tests_properties(test_jce_editor_game_ui_keyboard_diagnostic_enabled PROPERTIES
    ENVIRONMENT "JCE_EDITOR_GAME_UI_DIAG=1" TIMEOUT 20 LABELS "domain:editor;cpu")
# Host focus-loss retirement exercises the complete existing input bridge.
set(_game_ui_needle "        bridge->viewport.keyboard_focused = false;\n")
_jce_game_ui_once("${_game_ui_bridge_source}" "${_game_ui_needle}" _game_ui_position)
string(REPLACE "${_game_ui_needle}" "" _game_ui_old_bridge "${_game_ui_bridge_source}")
jce_test_write_if_changed("${_game_ui_dir}/old_keyboard_focus.cpp" "${_game_ui_old_bridge}")
jce_add_cxx_test(test_jce_editor_game_input_bridge_old_keyboard_focus KIND contract
    SOURCES "${CMAKE_SOURCE_DIR}/tests/editor/test_jce_editor_game_input_bridge.cpp"
            "${_game_ui_dir}/old_keyboard_focus.cpp"
    LINK jce_core jce_platform)
set_tests_properties(test_jce_editor_game_input_bridge_old_keyboard_focus PROPERTIES WILL_FAIL TRUE)
foreach(_game_ui_var IN ITEMS panel render bridge types panel_source render_source bridge_source types_source
        viewport focus prepare dir result error variant focus_body prepare_body needle position target kind old_bridge
        layout layout_source max_flags dock_start dock_tail dock_length dock_request max_start_marker max_end
        max_prefix max_start marker_length max_length max_request dock_body max_body diag_owner diag_source)
    unset(_game_ui_${_game_ui_var})
endforeach()
unset(_game_ui_var)
