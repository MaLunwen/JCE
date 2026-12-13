#ifndef JCE_MIDI_FORMAT_H
#define JCE_MIDI_FORMAT_H

/* Change when a revision alters PCM for an unchanged score and preset.
 * Compact scores keep their existing Bundle cache identity. */
#define JCE_MIDI_PCM_REVISION 4u
#define JCE_MIDI_RATE 32000u
#define JCE_MIDI_CHANNELS 2u
#define JCE_MIDI_MAX_BYTES (16u * 1024u * 1024u)

#endif
