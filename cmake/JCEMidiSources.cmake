# Runtime audio and host cookers keep their own compile context. This module
# owns the shared instrument and Standard MIDI File sources in every variant.
include_guard(GLOBAL)

function(jce_target_midi_synth target)
    set(_src "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../engine/src")
    set(_midi "${_src}/media/midi")
    target_sources(${target} PRIVATE
        "${_midi}/jce_midi.c"
        "${_midi}/jce_midi_sequence.c"
        "${_midi}/jce_midi_synth.c"
        "${_midi}/jce_midi_reader.cpp")
    target_include_directories(${target} PRIVATE "${_src}")
    target_link_libraries(${target} PRIVATE choc::choc)
endfunction()

function(jce_target_midi_backend target)
    jce_target_midi_synth(${target})
    target_sources(${target} PRIVATE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../engine/src/media/midi/jce_miniaudio_midi_backend.c")
endfunction()
