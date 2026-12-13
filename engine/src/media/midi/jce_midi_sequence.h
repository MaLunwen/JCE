#ifndef JCE_MIDI_SEQUENCE_H
#define JCE_MIDI_SEQUENCE_H

#include "jce_midi_reader.h"
#include <stdbool.h>

typedef struct {
    uint64_t time;  /* Absolute PCM frame after parsing and tempo conversion. */
    uint32_t order;
    JceMidiMessage message;
    uint8_t track;  /* Source SMF track index, preserved across the stable merge. */
} JceMidiTimedEvent;

typedef struct JceMidiSequence {
    JceMidiTimedEvent *events;
    uint32_t count, length;
    uint16_t track_count;
    bool programs[128];  /* Melodic programs referenced by this sequence. */
} JceMidiSequence;

/* Parse into an empty destination. The completed sequence owns all events and
 * no longer borrows the source buffer. On failure the destination stays empty. */
bool jce_midi_sequence_parse(JceMidiSequence *sequence, const uint8_t *data, size_t size);
void jce_midi_sequence_dispose(JceMidiSequence *sequence);

#endif
