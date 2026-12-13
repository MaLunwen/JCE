#include "jce_midi_reader.h"

#include <choc/audio/choc_MIDI.h>

size_t jce_midi_read_channel(uint8_t status, const uint8_t *data, size_t size,
                             JceMidiMessage *out)
{
    if (status < 0x80 || status >= 0xf0) return 0;
    choc::midi::ShortMessage message(status, 0, 0);
    const size_t width = message.length() - 1;
    if (width > size) return 0;
    for (size_t i = 0; i < width; ++i) {
        if (data[i] > 127) return 0;
        message.data[i + 1] = data[i];
    }

    *out = {};
    out->channel = message.getChannel0to15();
    if (message.isNoteOn() || message.isNoteOff()) {
        out->kind = message.isNoteOn() ? JCE_MIDI_NOTE_ON : JCE_MIDI_NOTE_OFF;
        out->key = message.getNoteNumber();
        out->value = message.getVelocity();
    } else if (message.isController()) {
        out->kind = JCE_MIDI_CONTROL;
        out->key = message.getControllerNumber();
        out->value = message.getControllerValue();
    } else if (message.isProgramChange()) {
        out->kind = JCE_MIDI_PROGRAM;
        out->value = message.getProgramChangeNumber();
    } else if (message.isPitchWheel()) {
        out->kind = JCE_MIDI_BEND;
        out->value = message.getPitchWheelValue();
    }
    /* Polyphonic and channel pressure occupy their normal place in the
     * stream. The procedural bank has no pressure-dependent articulation. */
    return width;
}
