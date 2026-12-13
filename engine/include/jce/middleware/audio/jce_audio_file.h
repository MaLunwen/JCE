#ifndef JCE_AUDIO_FILE_H
#define JCE_AUDIO_FILE_H
#include <jce/os/core/jce_defs.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
JCE_EXTERN_C_BEGIN

typedef struct JceAudioFile JceAudioFile;
#define JCE_AUDIO_FILE_WAVEFORM_BINS 2048u

/* Host-file audio with bounded worker PCM buffering. Supports the native
 * audio decoders, raw ADTS AAC and MP4 embedded audio when enabled. Ogg Opus
 * currently supports mono/stereo mapping family 0; chained links are rejected. Never
 * retains a full encoded file or full-clip PCM. Owner-thread lifecycle/seek;
 * pull may run on the audio device. Stop the voice before closing this file. */
JCE_API JceAudioFile *jce_audio_file_open(const char *path);
JCE_API void jce_audio_file_close(JceAudioFile *file);
JCE_API bool jce_audio_file_format(const JceAudioFile *file,
                                  uint32_t *channels, uint32_t *samplerate,
                                  double *duration);
JCE_API uint32_t jce_audio_file_pull(JceAudioFile *file, int16_t *out,
                                    uint32_t frames);
JCE_API void jce_audio_file_seek(JceAudioFile *file, double seconds);
JCE_API double jce_audio_file_time(const JceAudioFile *file);
JCE_API bool jce_audio_file_eof(const JceAudioFile *file);
/* Copies fixed, progressively generated peak bins. No PCM is exposed. */
JCE_API bool jce_audio_file_waveform(JceAudioFile *file, uint8_t *peaks,
                                    size_t capacity, float *progress);

/* Piano-roll queries are owner-thread operations. The file builds its index
 * once, on demand, from the playback decoder's immutable MIDI timeline. */
typedef enum {
    JCE_MIDI_ROLL_NOT_MIDI,
    JCE_MIDI_ROLL_READY,
    JCE_MIDI_ROLL_UNAVAILABLE
} JceMidiRollStatus;

typedef struct {
    uint32_t note_count, sample_rate;
    uint16_t track_count, channel_mask;
    uint8_t min_key, max_key; /* 0, 0 for an empty score */
} JceMidiRollInfo;

typedef struct {
    uint32_t start_frame, end_frame;
    uint8_t key, velocity, channel, track, program;
} JceMidiRollNote;

/* Channel and source track are zero-based. Channel 9 is General MIDI drums.
 * The span is the written key hold, excluding pedal and synthesis tails.
 * Repeated notes on a channel/key release in first-in, first-out order.
 * Empty MIDI scores return READY with note_count zero. */
JCE_API JceMidiRollStatus jce_audio_file_midi_roll(JceAudioFile *file,
                                                   JceMidiRollInfo *out);
/* Copy notes intersecting [from_seconds, to_seconds), in stable onset order.
 * Simultaneous on/off is a point event at onset. truncated reports further
 * matches beyond capacity. Time uses the same origin as jce_audio_file_time. */
JCE_API size_t jce_audio_file_midi_notes(JceAudioFile *file, double from_seconds,
                                         double to_seconds, JceMidiRollNote *out,
                                         size_t capacity, bool *truncated);

JCE_EXTERN_C_END
#endif
