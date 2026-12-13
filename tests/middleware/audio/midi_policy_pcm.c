/* Compare the real engine's configured streaming decoder with its portable
 * sequencer and synth compiled under the opposite codec feature setting. */
#include "media/midi/jce_midi.h"
#include <stdio.h>

#if (defined(JCE_ENABLE_PATENTED_CODECS) && JCE_ENABLE_PATENTED_CODECS) != JCE_MIDI_TEST_FLAG
#error "MIDI policy probe received a different feature flag from the target configuration"
#endif

#if JCE_MIDI_TEST_ENGINE
#include "middleware/audio/jce_audio_decode.h"
#endif

/* A sustained violin, a second note, and a kick on channel ten. */
static const uint8_t score[] = {
    'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0,96,
    'M','T','r','k', 0,0,0,31,
    0,0xc0,40, 0,0x90,60,96, 0,0x99,36,80, 24,0x90,67,88,
    48,0x80,60,0, 0,0x89,36,0, 24,0x80,67,0, 0,255,47,0
};

int main(int argc, char **argv)
{
    int16_t samples[256 * JCE_MIDI_CHANNELS];
    unsigned frames_written = 0;
    int audible = 0, ok = 1;
    if (argc != 2)
        return 1;
    FILE *output = fopen(argv[1], "wb");
    if (!output)
        return 1;

#if JCE_MIDI_TEST_ENGINE
    ma_decoder decoder;
    ma_decoder_config config = jce_audio_decoder_config(ma_format_s16);
    if (ma_decoder_init_memory(score, sizeof(score), &config, &decoder) != MA_SUCCESS) {
        fclose(output);
        return 1;
    }
    if (decoder.outputChannels != JCE_MIDI_CHANNELS || decoder.outputSampleRate != JCE_MIDI_RATE)
        ok = 0;
#else
    JceMidi *decoder = jce_midi_open(score, sizeof(score));
    if (!decoder) {
        fclose(output);
        return 1;
    }
#endif
    while (ok) {
#if JCE_MIDI_TEST_ENGINE
        ma_uint64 frames = 0;
        ma_result result = ma_decoder_read_pcm_frames(&decoder, samples, 256, &frames);
        if (result != MA_SUCCESS && result != MA_AT_END) {
            ok = 0;
            break;
        }
#else
        uint32_t frames = jce_midi_read(decoder, samples, 256);
#endif
        if (!frames)
            break;
        if (frames > 256 || frames_written > 4u * JCE_MIDI_RATE) {
            ok = 0;
            break;
        }
        size_t count = (size_t)frames * JCE_MIDI_CHANNELS;
        for (size_t i = 0; i < count; ++i)
            if (samples[i])
                audible = 1;
        if (fwrite(samples, sizeof(*samples), count, output) != count)
            ok = 0;
        frames_written += (unsigned)frames;
    }
#if JCE_MIDI_TEST_ENGINE
    ma_decoder_uninit(&decoder);
#else
    jce_midi_close(decoder);
#endif
    return fclose(output) == 0 && ok && audible && frames_written >= JCE_MIDI_RATE / 2u ? 0 : 1;
}
