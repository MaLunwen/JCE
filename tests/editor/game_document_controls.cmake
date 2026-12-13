# Complete Game document load/reset blocks, real SDK Archive/PAK/VFS/host IO.
set(_game_doc_owner "${CMAKE_SOURCE_DIR}/editor/src/scene/jce_editor_game_render.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_game_doc_owner}")
file(READ "${_game_doc_owner}" _game_doc_source)
function(_game_doc_extract start_marker end_marker output)
    string(FIND "${_game_doc_source}" "${start_marker}" first)
    string(FIND "${_game_doc_source}" "${start_marker}" last REVERSE)
    string(FIND "${_game_doc_source}" "${end_marker}" end)
    string(FIND "${_game_doc_source}" "${end_marker}" end_last REVERSE)
    if(first LESS 0 OR end LESS_EQUAL first OR NOT first EQUAL last OR NOT end EQUAL end_last)
        message(FATAL_ERROR "Game document actual owner boundary is not unique: ${start_marker}")
    endif()
    math(EXPR length "${end}-${first}")
    string(SUBSTRING "${_game_doc_source}" ${first} ${length} body)
    set(${output} "${body}" PARENT_SCOPE)
endfunction()
_game_doc_extract("        const std::string next_root =" "\n    }\n\n    /* Game view always uses" _game_doc_body)
_game_doc_extract("void jce_editor_game_render_release_document_context(void)" "bool jce_editor_game_render_apply_cursor(void)" _game_doc_reset)
set(_game_doc_render_source "${_game_doc_source}")
set(_game_doc_serial_owner "${CMAKE_SOURCE_DIR}/editor/src/io/jce_editor_scene_serial.cpp")
set(_game_doc_state_owner "${CMAKE_SOURCE_DIR}/editor/src/core/jce_editor_state.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_game_doc_serial_owner}" "${_game_doc_state_owner}")
file(READ "${_game_doc_serial_owner}" _game_doc_source)
_game_doc_extract("void close_active_bundle_mount()\n{" "bool apply_scene_bytes(" _game_doc_mount)
_game_doc_extract("bool jce_state_close_bundle_preview(void)" "bool jce_state_load_scene_from_jbundle(" _game_doc_close)
file(READ "${_game_doc_state_owner}" _game_doc_source)
_game_doc_extract("void clear_scene_entities(void)" "/* When true, jce_state_add_component()" _game_doc_clear)
set(_game_doc_source "${_game_doc_render_source}")
set(_game_doc_dir "${CMAKE_CURRENT_BINARY_DIR}/game-document")
foreach(_game_doc_variant IN ITEMS current old_skip_isolated old_global_vfs missing_fs_identity
        missing_scene_epoch missing_checked missing_play_reset missing_content_source
        missing_host_source missing_host_complete missing_bundle_retire late_bundle_retire missing_scene_retire missing_null_detach)
    set(_game_doc_selected "${_game_doc_body}")
    set(_game_doc_selected_reset "${_game_doc_reset}")
    set(_game_doc_selected_mount "${_game_doc_mount}")
    set(_game_doc_selected_clear "${_game_doc_clear}")
    if(_game_doc_variant STREQUAL "old_skip_isolated")
        string(REPLACE "(isolated || !g.rml_assets_root.empty())" "!g.rml_assets_root.empty()"
            _game_doc_selected "${_game_doc_selected}")
    elseif(_game_doc_variant STREQUAL "old_global_vfs")
        string(REPLACE "jce_fs_read_pak_bounded(" "jce_test_game_doc_unbounded("
            _game_doc_selected "${_game_doc_selected}")
    elseif(_game_doc_variant STREQUAL "missing_fs_identity")
        string(REPLACE "g.rml_fs_identity != next_fs_identity || " ""
            _game_doc_selected "${_game_doc_selected}")
    elseif(_game_doc_variant STREQUAL "missing_scene_epoch")
        string(REPLACE " || g.rml_content_epoch != next_epoch" ""
            _game_doc_selected "${_game_doc_selected}")
    elseif(_game_doc_variant STREQUAL "missing_checked")
        string(REPLACE "            g.rml_checked = true;" "            g.rml_checked = false;"
            _game_doc_selected "${_game_doc_selected}")
    elseif(_game_doc_variant STREQUAL "missing_play_reset")
        string(REPLACE "        jce_editor_game_render_release_document_context();\n" ""
            _game_doc_selected_reset "${_game_doc_selected_reset}")
    elseif(_game_doc_variant STREQUAL "missing_content_source")
        string(REPLACE "jce_rml_scene_overlay_open_with_fs(" "jce_test_game_doc_legacy_source("
            _game_doc_selected "${_game_doc_selected}")
    elseif(_game_doc_variant STREQUAL "missing_host_source")
        string(REPLACE "jce_rml_scene_overlay_open_with_host_root(" "jce_test_game_doc_legacy_host("
            _game_doc_selected "${_game_doc_selected}")
    elseif(_game_doc_variant STREQUAL "missing_host_complete")
        string(REPLACE "complete = ndoc == doc_total && nmap == map_total;" "complete = true;"
            _game_doc_selected "${_game_doc_selected}")
    elseif(_game_doc_variant STREQUAL "missing_bundle_retire")
        string(REPLACE "    jce_editor_game_render_release_document_context();\n" ""
            _game_doc_selected_mount "${_game_doc_selected_mount}")
    elseif(_game_doc_variant STREQUAL "late_bundle_retire")
        string(REPLACE "    jce_editor_game_render_release_document_context();\n" ""
            _game_doc_selected_mount "${_game_doc_selected_mount}")
        string(REPLACE "    if (g_bm.cat) {" "    jce_editor_game_render_release_document_context();\n    if (g_bm.cat) {"
            _game_doc_selected_mount "${_game_doc_selected_mount}")
    elseif(_game_doc_variant STREQUAL "missing_scene_retire")
        string(REPLACE "    jce_editor_game_render_release_document_context();\n" ""
            _game_doc_selected_clear "${_game_doc_selected_clear}")
    elseif(_game_doc_variant STREQUAL "missing_null_detach")
        string(REPLACE "g.play_runtime != rt || !rt" "g.play_runtime != rt"
            _game_doc_selected_reset "${_game_doc_selected_reset}")
    endif()
    if(NOT _game_doc_variant STREQUAL "current" AND _game_doc_selected STREQUAL _game_doc_body
            AND _game_doc_selected_reset STREQUAL _game_doc_reset AND
            _game_doc_selected_mount STREQUAL _game_doc_mount AND _game_doc_selected_clear STREQUAL _game_doc_clear)
        message(FATAL_ERROR "Game document negative control did not mutate its actual owner: ${_game_doc_variant}")
    endif()
    jce_test_write_if_changed("${_game_doc_dir}/${_game_doc_variant}.inc.h" "${_game_doc_selected}")
    jce_test_write_if_changed("${_game_doc_dir}/${_game_doc_variant}_reset.inc.h" "${_game_doc_selected_reset}")
    jce_test_write_if_changed("${_game_doc_dir}/${_game_doc_variant}_lifecycle.inc.h"
        "${_game_doc_selected_mount}\n${_game_doc_close}\n${_game_doc_selected_clear}")
    set(_game_doc_target test_jce_editor_game_document)
    set(_game_doc_kind integration)
    if(NOT _game_doc_variant STREQUAL "current")
        string(APPEND _game_doc_target "_${_game_doc_variant}")
        set(_game_doc_kind contract)
    endif()
    jce_add_cxx_test(${_game_doc_target} KIND ${_game_doc_kind}
        SOURCES "${CMAKE_SOURCE_DIR}/tests/editor/test_jce_editor_game_document.cpp"
        LINK jce_core jce_resource jce_platform)
    target_compile_features(${_game_doc_target} PRIVATE cxx_std_20)
    target_compile_definitions(${_game_doc_target} PRIVATE
        JCE_GAME_DOCUMENT_OWNER="${_game_doc_dir}/${_game_doc_variant}.inc.h"
        JCE_GAME_DOCUMENT_RESET_OWNER="${_game_doc_dir}/${_game_doc_variant}_reset.inc.h"
        JCE_GAME_DOCUMENT_LIFECYCLE_OWNER="${_game_doc_dir}/${_game_doc_variant}_lifecycle.inc.h")
    set_tests_properties(${_game_doc_target} PROPERTIES RUN_SERIAL TRUE)
    if(_game_doc_kind STREQUAL "contract")
        set_tests_properties(${_game_doc_target} PROPERTIES WILL_FAIL TRUE)
    endif()
endforeach()
foreach(_game_doc_var IN ITEMS owner source body reset dir variant selected selected_reset reset_wire target kind
        render_source serial_owner state_owner mount close clear selected_mount selected_clear)
    unset(_game_doc_${_game_doc_var})
endforeach()
unset(_game_doc_var)
