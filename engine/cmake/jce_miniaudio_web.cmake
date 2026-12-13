# miniaudio 0.11.25 uses a fire-and-forget resume at device start. A browser
# can hold that promise until user activation and reject it when we close the
# device. Adapt only that call in the generated implementation header.
file(READ "${SOURCE}" source_text)
set(original [=[        device.webaudio.resume();]=])
set(replacement [=[        var context = device.webaudio;
        context.resume().catch(function(error) {
            if (context.state !== 'closed' || error.name !== 'InvalidStateError') {
                console.error('Failed to start audio context', error);
            }
        });]=])
string(FIND "${source_text}" "${original}" first)
string(FIND "${source_text}" "${original}" last REVERSE)
if(first LESS 0 OR NOT first EQUAL last)
    message(FATAL_ERROR "Unexpected miniaudio WebAudio start implementation")
endif()
string(REPLACE "${original}" "${replacement}" generated "${source_text}")
get_filename_component(output_dir "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${output_dir}")
file(WRITE "${OUTPUT}" "${generated}")
