#ifndef JCE_MIDI_READER_H
#define JCE_MIDI_READER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Private C ABI between JCE's bounded SMF chunk reader and CHOC. */
typedef enum {
    JCE_MIDI_IGNORED, JCE_MIDI_NOTE_ON, JCE_MIDI_NOTE_OFF, JCE_MIDI_CONTROL,
    JCE_MIDI_PROGRAM, JCE_MIDI_BEND, JCE_MIDI_TEMPO, JCE_MIDI_END
} JceMidiEventKind;

typedef struct {
    uint8_t kind, channel, key;
    uint32_t value;
} JceMidiMessage;

/* Status may come from SMF running status. Return data bytes consumed, or 0
 * for an invalid or incomplete channel message. */
size_t jce_midi_read_channel(uint8_t status, const uint8_t *data, size_t size,
                             JceMidiMessage *message);

#ifdef __cplusplus
}
#endif

#endif
