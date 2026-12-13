#ifndef JCE_MINIAUDIO_MIDI_BACKEND_H
#define JCE_MINIAUDIO_MIDI_BACKEND_H

#include <miniaudio.h>

/* miniaudio 0.11 takes a mutable vtable pointer. This table is initialized
 * once and is never changed; each open receives a private synth/transport. */
struct JceMidiSequence;
const struct JceMidiSequence *jce_ma_midi_sequence(const ma_decoder *decoder);

extern const ma_decoding_backend_vtable g_jce_ma_midi_backend_vtable;

#endif
