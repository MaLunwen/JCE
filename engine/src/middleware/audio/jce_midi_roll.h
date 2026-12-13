#ifndef JCE_MIDI_ROLL_H
#define JCE_MIDI_ROLL_H

#include <jce/middleware/audio/jce_audio_file.h>
#include "media/midi/jce_midi_sequence.h"

typedef struct JceMidiRollIndex JceMidiRollIndex;
JceMidiRollIndex *jce_midi_roll_create(const JceMidiSequence *sequence);
void jce_midi_roll_destroy(JceMidiRollIndex *roll);
const JceMidiRollInfo *jce_midi_roll_info(const JceMidiRollIndex *roll);
size_t jce_midi_roll_query(const JceMidiRollIndex *roll, double from, double to,
                          JceMidiRollNote *out, size_t capacity, bool *truncated);

#endif
