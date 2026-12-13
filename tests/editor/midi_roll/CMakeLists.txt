jce_add_cxx_test(test_jce_midi_roll_viewer STANDALONE KIND integration
    SOURCES test_jce_midi_roll_viewer.cpp
            "${CMAKE_SOURCE_DIR}/editor/src/viewers/jce_fv_audio.cpp"
            "${CMAKE_SOURCE_DIR}/editor/src/viewers/jce_fv_midi_roll.cpp"
    INCLUDES "${CMAKE_SOURCE_DIR}/editor/src/viewers"
    LINK jce_tools_imgui)
