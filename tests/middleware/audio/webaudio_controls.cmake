# WebAudio promise behavior can be checked on a native test host.
find_program(_jce_audio_node NAMES node nodejs)
if(_jce_audio_node)
    find_file(_jce_test_miniaudio_header miniaudio.h HINTS ${miniaudio_INCLUDE_DIRS} ${miniaudio_INCLUDE_DIRS_RELEASE} REQUIRED)
    add_test(NAME test_jce_webaudio_pending_start
        COMMAND "${_jce_audio_node}" "${CMAKE_CURRENT_LIST_DIR}/test_jce_webaudio_pending_start.cjs"
            "${CMAKE_COMMAND}" "${CMAKE_CURRENT_LIST_DIR}/../../../engine/cmake/jce_miniaudio_web.cmake" "${_jce_test_miniaudio_header}")
    jce_set_test_kind(test_jce_webaudio_pending_start contract)
endif()
