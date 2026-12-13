# JCE OpenH264 2.6.0 compatibility: spare one picture for AVC B-frame reorder.
#
# The pinned, SHA-verified upstream vendor tree is READ-ONLY.  This configure-
# time adapter generates ONE build-tree translation unit from the pinned
# decoder.cpp, replacing its picture-buffer capacity calculation.  No source
# under JCE_OPENH264_SOURCE_DIR is modified, and no new codec is introduced.
#
# Reproduced with the original 215 access units of QQ899.mp4 (High@L4, 7
# references): upstream refs+2 -> packet 91 dsOutOfMemory/PrefetchPic and 59
# later dsNoParamSets; refs+3 -> 215/215 decoded, zero decoder errors.
# That is a prefix CPU witness, NOT a full-video, GUI or pixel-parity proof.

set(_jce_oh_orig "${OH_ROOT}/codec/decoder/core/src/decoder.cpp")
list(FIND OH_DEC_CORE_SRCS "${_jce_oh_orig}" _jce_oh_index)
if(_jce_oh_index LESS 0 OR NOT EXISTS "${_jce_oh_orig}")
    message(FATAL_ERROR "JCE OpenH264 port: pinned decoder.cpp not found in decoder-core sources")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_jce_oh_orig}")
file(READ "${_jce_oh_orig}" _jce_oh_src)
set(_jce_oh_old "iNumRefFrames = pCtx->pSps->iNumRefFrames + 2;")
set(_jce_oh_new "iNumRefFrames = pCtx->pSps->iNumRefFrames + 3;")
string(FIND "${_jce_oh_src}" "${_jce_oh_old}" _jce_oh_first)
string(FIND "${_jce_oh_src}" "${_jce_oh_old}" _jce_oh_last REVERSE)
if(_jce_oh_first LESS 0 OR NOT _jce_oh_first EQUAL _jce_oh_last)
    message(FATAL_ERROR
        "JCE OpenH264 port: pinned decoder.cpp capacity anchor changed/ambiguous; refusing unsafe adaptation")
endif()
string(REPLACE "${_jce_oh_old}" "${_jce_oh_new}" _jce_oh_patched "${_jce_oh_src}")
string(FIND "${_jce_oh_patched}" "${_jce_oh_old}" _jce_oh_old_remains)
if(NOT _jce_oh_old_remains EQUAL -1 OR "${_jce_oh_src}" STREQUAL "${_jce_oh_patched}")
    message(FATAL_ERROR "JCE OpenH264 port: decoder.cpp adaptation did not apply exactly once")
endif()
set(_jce_oh_build_src "${CMAKE_CURRENT_BINARY_DIR}/jce_compat/decoder.cpp")
get_filename_component(_jce_oh_build_dir "${_jce_oh_build_src}" DIRECTORY)
file(MAKE_DIRECTORY "${_jce_oh_build_dir}")
set(_jce_oh_existing "")
if(EXISTS "${_jce_oh_build_src}")
    file(READ "${_jce_oh_build_src}" _jce_oh_existing)
endif()
if(NOT EXISTS "${_jce_oh_build_src}" OR NOT "${_jce_oh_existing}" STREQUAL "${_jce_oh_patched}")
    file(WRITE "${_jce_oh_build_src}" "${_jce_oh_patched}")
endif()
list(REMOVE_ITEM OH_DEC_CORE_SRCS "${_jce_oh_orig}")
list(APPEND OH_DEC_CORE_SRCS "${_jce_oh_build_src}")
message(STATUS "JCE: OpenH264 pinned decoder picture pool: refs+3 (generated TU; upstream intact)")
unset(_jce_oh_src)
unset(_jce_oh_patched)
unset(_jce_oh_existing)
