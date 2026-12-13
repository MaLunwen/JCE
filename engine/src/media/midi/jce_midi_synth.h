#ifndef JCE_MIDI_SYNTH_H
#define JCE_MIDI_SYNTH_H

#include "jce_midi_reader.h"
#include <stdbool.h>

typedef struct JceMidiSynth JceMidiSynth;
typedef struct { int32_t left, right; } JceMidiMixFrame;

JceMidiSynth *jce_midi_synth_create(const bool programs[128]);
void jce_midi_synth_destroy(JceMidiSynth *synth);
void jce_midi_synth_reset(JceMidiSynth *synth);
void jce_midi_synth_dispatch(JceMidiSynth *synth, const JceMidiMessage *message, bool initial_frame);
/* Null output advances voices and envelopes without synthesizing samples. */
void jce_midi_synth_mix(JceMidiSynth *synth, JceMidiMixFrame *out, uint32_t frames);

#endif
