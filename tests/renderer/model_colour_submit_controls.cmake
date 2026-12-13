# Execute the complete actual model owner, including its four colour producers.
set(_model_submit_owner "${CMAKE_SOURCE_DIR}/engine/src/renderer/jce_model.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_model_submit_owner}")
file(READ "${_model_submit_owner}" _model_submit_current)
set(_model_submit_direct "jce_enc_submit_implicit(view_id, bgfx_prog, 0, BGFX_DISCARD_ALL);")
set(_model_submit_direct_raw "bgfx_submit(view_id, bgfx_prog, 0, BGFX_DISCARD_ALL);")
set(_model_submit_indirect "jce_enc_submit_indirect_implicit(view_id, bgfx_prog, ind, indirect_el, 1, 0,\n                                             BGFX_DISCARD_ALL);")
set(_model_submit_indirect_raw "bgfx_submit_indirect(view_id, bgfx_prog, ind, indirect_el, 1, 0,\n                                 BGFX_DISCARD_ALL);")
set(_model_submit_old_raw "${_model_submit_current}")

# Basic mesh instancing uses the same helper spelling. Select only the complete
# model producer bodies exercised by this fixture before making each mutation.
function(_jce_mutate_model_submit BEGIN END WIRE REPLACEMENT)
    string(FIND "${_model_submit_old_raw}" "${BEGIN}" _begin)
    string(FIND "${_model_submit_old_raw}" "${END}" _end)
    if(_begin LESS 0 OR _end LESS_EQUAL _begin)
        message(FATAL_ERROR "Model colour submit producer boundaries changed: ${BEGIN}")
    endif()
    math(EXPR _length "${_end} - ${_begin}")
    string(SUBSTRING "${_model_submit_old_raw}" ${_begin} ${_length} _body)
    string(FIND "${_body}" "${WIRE}" _first)
    string(FIND "${_body}" "${WIRE}" _last REVERSE)
    if(_first LESS 0 OR NOT _first EQUAL _last)
        message(FATAL_ERROR "Expected one actual colour submit wire in ${BEGIN}")
    endif()
    string(REPLACE "${WIRE}" "${REPLACEMENT}" _body "${_body}")
    string(SUBSTRING "${_model_submit_old_raw}" 0 ${_begin} _prefix)
    string(SUBSTRING "${_model_submit_old_raw}" ${_end} -1 _suffix)
    set(_model_submit_old_raw "${_prefix}${_body}${_suffix}" PARENT_SCOPE)
endfunction()

_jce_mutate_model_submit("static void model_draw_program(" "void jce_model_draw_program("
    "${_model_submit_direct}" "${_model_submit_direct_raw}")
_jce_mutate_model_submit("void jce_model_draw_instanced_tinted(" "void jce_model_draw_foliage_lod_indirect("
    "${_model_submit_direct}" "${_model_submit_direct_raw}")
_jce_mutate_model_submit("void jce_model_draw_instanced_from_buffer(" "uint32_t jce_model_gpu_index_count("
    "${_model_submit_direct}" "${_model_submit_direct_raw}")
_jce_mutate_model_submit("void jce_model_draw_indirect_from_buffer(" "void jce_model_draw_shadow_instanced_from_buffer("
    "${_model_submit_indirect}" "${_model_submit_indirect_raw}")
set(_model_submit_dir "${CMAKE_CURRENT_BINARY_DIR}/model-colour-submit")
file(MAKE_DIRECTORY "${_model_submit_dir}")
foreach(_model_submit_variant IN ITEMS current old_raw_model)
    set(_model_submit_target test_jce_model_colour_submit)
    set(_model_submit_kind unit)
    set(_model_submit_include "${_model_submit_owner}")
    if(_model_submit_variant STREQUAL "old_raw_model")
        string(APPEND _model_submit_target "_old_raw_model")
        set(_model_submit_kind contract)
        set(_model_submit_include "${_model_submit_dir}/old_raw_model.inc.c")
        jce_test_write_if_changed("${_model_submit_include}" "${_model_submit_old_raw}")
    endif()
    jce_add_unit_test(${_model_submit_target} KIND ${_model_submit_kind}
        SOURCES test_jce_model_colour_submit.c
            "${CMAKE_SOURCE_DIR}/engine/src/renderer/jce_instance_upload.c"
        LINK jce_core
        INCLUDES "${CMAKE_SOURCE_DIR}/engine/src" "${CMAKE_SOURCE_DIR}/engine/src/renderer"
            "$<TARGET_PROPERTY:bgfx::bgfx,INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(${_model_submit_target} PRIVATE
        "JCE_TEST_MODEL_COLOUR_OWNER=\"${_model_submit_include}\"")
    if(MSVC)
        target_compile_options(${_model_submit_target} PRIVATE /Zc:preprocessor)
    endif()
    if(_model_submit_variant STREQUAL "old_raw_model")
        set_tests_properties(${_model_submit_target} PROPERTIES WILL_FAIL TRUE)
    endif()
endforeach()
foreach(_model_submit_variable IN ITEMS owner current direct direct_raw indirect indirect_raw old_raw dir variant target kind include)
    unset(_model_submit_${_model_submit_variable})
endforeach()
unset(_model_submit_variable)
