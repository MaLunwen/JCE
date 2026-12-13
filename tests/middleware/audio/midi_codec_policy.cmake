# The engine executable exercises the same decoder configuration as editor
# playback. Compile the small MIDI core once with the opposite feature flag
# to compare its PCM on the same machine and math library.
if(JCE_BUILD_VARIANT STREQUAL "dist" AND TARGET jce_hevc_image)
    message(FATAL_ERROR "Dist unexpectedly contains the HEVC still-image decoder")
endif()
if(JCE_PATENTED_CODECS_ENABLED AND NOT TARGET jce_hevc_image)
    message(FATAL_ERROR "Enabled codec policy is missing the HEVC still-image decoder")
elseif(NOT JCE_PATENTED_CODECS_ENABLED AND TARGET jce_hevc_image)
    message(FATAL_ERROR "Disabled codec policy unexpectedly contains the HEVC still-image decoder")
endif()
# Explicit MIDI verification builds both fixture programs and lets CTest
# determine whether the configured host toolchain produces runnable binaries.
if(CMAKE_CROSSCOMPILING AND NOT JCE_TEST_SUITE STREQUAL "midi")
    return()
endif()

add_executable(jce_midi_engine_pcm EXCLUDE_FROM_ALL midi_policy_pcm.c)
target_link_libraries(jce_midi_engine_pcm PRIVATE jce_audio jce_core miniaudio::miniaudio)
target_include_directories(jce_midi_engine_pcm PRIVATE "${CMAKE_SOURCE_DIR}/engine/src")
target_compile_definitions(jce_midi_engine_pcm PRIVATE
    JCE_MIDI_TEST_ENGINE=1 JCE_MIDI_TEST_FLAG=$<BOOL:${JCE_PATENTED_CODECS_ENABLED}>)

add_executable(jce_midi_reference_pcm EXCLUDE_FROM_ALL midi_policy_pcm.c)
jce_target_midi_synth(jce_midi_reference_pcm)
target_link_libraries(jce_midi_reference_pcm PRIVATE jce_core)
if(NOT WIN32)
    target_link_libraries(jce_midi_reference_pcm PRIVATE m)
endif()
target_compile_definitions(jce_midi_reference_pcm PRIVATE
    JCE_MIDI_TEST_ENGINE=0 JCE_MIDI_TEST_FLAG=$<NOT:$<BOOL:${JCE_PATENTED_CODECS_ENABLED}>>
    $<$<NOT:$<BOOL:${JCE_PATENTED_CODECS_ENABLED}>>:JCE_ENABLE_PATENTED_CODECS=1>)

foreach(_target IN ITEMS jce_midi_engine_pcm jce_midi_reference_pcm)
    jce_configure_test_link_pool(${_target})
endforeach()
jce_test_build_dependencies(jce_midi_engine_pcm jce_midi_reference_pcm)
add_test(NAME test_jce_midi_codec_independence COMMAND "${CMAKE_COMMAND}"
    "-DENGINE=$<TARGET_FILE:jce_midi_engine_pcm>"
    "-DREFERENCE=$<TARGET_FILE:jce_midi_reference_pcm>"
    -P "${CMAKE_CURRENT_LIST_DIR}/compare_midi_pcm.cmake")
set_tests_properties(test_jce_midi_codec_independence PROPERTIES
    TIMEOUT 60 ENVIRONMENT "${JCE_TEST_ENVIRONMENT}")
jce_set_test_kind(test_jce_midi_codec_independence contract)
set_property(GLOBAL APPEND PROPERTY JCE_TESTS_WITH_ENV test_jce_midi_codec_independence)
