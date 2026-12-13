#ifndef JCE_MIDI_H
#define JCE_MIDI_H

#include "jce_midi_format.h"

#include <stddef.h>
#include <stdint.h>

/* Private Standard MIDI File player. Each decoder owns its transport and
 * synth state. The input can be released as soon as open returns. */
typedef struct JceMidi JceMidi;
JceMidi *jce_midi_open(const uint8_t *data, size_t size);
void jce_midi_close(JceMidi *midi);
struct JceMidiSequence;
const struct JceMidiSequence *jce_midi_sequence(const JceMidi *midi);
uint32_t jce_midi_length(const JceMidi *midi);
uint32_t jce_midi_cursor(const JceMidi *midi);
uint32_t jce_midi_read(JceMidi *midi, int16_t *out, uint32_t frames);
void jce_midi_seek(JceMidi *midi, uint32_t frame);

#endif
