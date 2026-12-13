#include "unity.h"
#include <jce/os/core/jce_filesystem.h>
#include "media/midi/jce_midi.h"
#include "media/midi/jce_miniaudio_midi_backend.h"
#include "middleware/audio/jce_midi_roll.h"
#include <jce/os/core/jce_thread.h>
#include <jce/os/core/jce_async.h>
#include <string.h>

/* Format 1: tempo 500000 -> 250000 us at tick 96. Track 2 uses running
 * status and velocity zero for note-off. A silence of 48 ticks precedes A4.
 * End at tick 192 = .75 s. */
static const uint8_t song[] = {
    'M','T','h','d',0,0,0,6,0,1,0,2,0,96,
    'M','T','r','k',0,0,0,18,
    0,255,81,3,7,161,32, 96,255,81,3,3,208,144, 96,255,47,0,
    'M','T','r','k',0,0,0,18,
    0,192,40, 0,176,10,0, 48,144,69,127, 96,69,0, 48,255,47,0
};

static const char *fixture_path = "_ut_jce_midi.midi";
static bool fixture_created;
static JceAudioFile *roll_file;
void setUp(void) {}
void tearDown(void)
{
    jce_audio_file_close(roll_file);
    roll_file = NULL;
    if (fixture_created) jce_fs_host_remove_file(fixture_path);
    fixture_created = false;
}

static void test_merge_tempo_pan_note_off_and_seek(void)
{
    JceMidi *m = jce_midi_open(song, sizeof(song));
    int16_t buf[512 * 2], replay[512 * 2];
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(24000u, jce_midi_length(m));
    TEST_ASSERT_EQUAL_UINT32(512, jce_midi_read(m, buf, 512));
    for (unsigned i = 0; i < 1024; ++i) TEST_ASSERT_EQUAL_INT(0, buf[i]);
    jce_midi_seek(m, 13200); /* Inspect A4 after its bowed attack. */
    TEST_ASSERT_EQUAL_UINT32(512, jce_midi_read(m, buf, 512));
    int peak = 0;
    for (unsigned i = 0; i < 512; ++i) {
        if (buf[2*i] > peak) peak = buf[2*i];
        TEST_ASSERT_EQUAL_INT(0, buf[2*i+1]);
    }
    TEST_ASSERT_GREATER_THAN_INT(3000, peak);
    /* A bowed-string patch has upper partials, so count fundamental periods
     * by waveform recurrence rather than raw zero crossings. 32 kHz / 440 Hz. */
    unsigned best_lag = 0;
    int64_t best_error = INT64_MAX;
    for (unsigned lag = 65; lag <= 80; ++lag) {
        int64_t error = 0;
        for (unsigned i = 256; i < 420; ++i) {
            int32_t delta = (int32_t)buf[2*i] - buf[2*(i+lag)];
            error += (int64_t)delta * delta;
        }
        if (error < best_error) { best_lag = lag; best_error = error; }
    }
    TEST_ASSERT_INT_WITHIN(1, 73, (int)best_lag);
    jce_midi_seek(m, 13200); /* Inspect A4 after its bowed attack. */
    TEST_ASSERT_EQUAL_UINT32(275, jce_midi_read(m, replay, 275));
    TEST_ASSERT_EQUAL_UINT32(237, jce_midi_read(m, replay + 550, 237));
    TEST_ASSERT_EQUAL_INT16_ARRAY(buf, replay, 1024);
    /* The note-off at frame 20000 overlaps the end-of-track fade. */
    jce_midi_seek(m, 23999);
    TEST_ASSERT_EQUAL_UINT32(1, jce_midi_read(m, buf, 512));
    TEST_ASSERT_INT_WITHIN(8, 0, buf[0]);
    jce_midi_seek(m, UINT32_MAX);
    TEST_ASSERT_EQUAL_UINT32(0, jce_midi_read(m, buf, 512));
    jce_midi_close(m);
}

static void test_smpte_and_running_status_reset(void)
{
    /* Format 0, SMPTE -25, 40 ticks/frame; tempo events do not affect SMPTE. */
    uint8_t smpte[] = {
        'M','T','h','d',0,0,0,6,0,0,0,1,231,40, 'M','T','r','k',0,0,0,20,
        0,144,60,100, 0,255,81,3,0,0,1, 135,104,128,60,0, 0,255,47,0
    };
    JceMidi *m = jce_midi_open(smpte, sizeof(smpte));
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(JCE_MIDI_RATE, jce_midi_length(m));
    jce_midi_close(m);
    smpte[35] = 60; /* no valid running status after the meta event */
    TEST_ASSERT_NULL(jce_midi_open(smpte, sizeof(smpte)));
}

static void test_reject_truncation_bad_vlq_format_and_rate(void)
{
    uint8_t copy[sizeof(song)];
    for (size_t i = 0; i < sizeof(song); ++i) TEST_ASSERT_NULL(jce_midi_open(song, i));
    memcpy(copy, song, sizeof(copy));
    copy[9] = 2;
    TEST_ASSERT_NULL(jce_midi_open(copy, sizeof(copy)));
    copy[9] = 1; copy[13] = 0;
    TEST_ASSERT_NULL(jce_midi_open(copy, sizeof(copy)));
    memcpy(copy, song, sizeof(copy));
    memset(copy + 22, 0x80, 4);
    TEST_ASSERT_NULL(jce_midi_open(copy, sizeof(copy)));
}

static void test_sustain_then_all_sound_off(void)
{
    static const uint8_t pedal[] = {
        'M','T','h','d',0,0,0,6,0,0,0,1,0,100, 'M','T','r','k',0,0,0,24,
        0,144,60,100, 0,176,64,127, 10,128,60,0, 10,176,120,0,
        10,176,64,0, 10,255,47,0
    };
    int16_t buf[256];
    JceMidi *m = jce_midi_open(pedal, sizeof(pedal));
    TEST_ASSERT_NOT_NULL(m);
    jce_midi_seek(m, 2600);
    jce_midi_read(m, buf, 128);
    int peak = 0;
    for (unsigned i = 0; i < 256; ++i)
        if (buf[i] > peak) peak = buf[i];
    TEST_ASSERT_GREATER_THAN_INT(1000, peak);
    jce_midi_seek(m, 3200);
    jce_midi_read(m, buf, 128);
    for (unsigned i = 0; i < 256; ++i) TEST_ASSERT_EQUAL_INT(0, buf[i]);
    jce_midi_close(m);
}

static void test_channel_pressure_sysex_and_pitch_wheel(void)
{
    /* SysEx and its F7 continuation are SMF length-delimited. Pressure
     * messages use both channel-message widths. The high pitch wheel value
     * raises A4 by two semitones for the second half of this clip. */
    static const uint8_t bend_song[] = {
        'M','T','h','d',0,0,0,6,0,0,0,1,0,100,
        'M','T','r','k',0,0,0,32,
        0,240,2,1,2, 0,247,1,247, 0,0xa3,69,80, 0,0xd3,50,
        0,0x93,69,100, 50,0xe3,127,127, 50,0x83,69,0, 0,255,47,0
    };
    JceMidi *m = jce_midi_open(bend_song, sizeof(bend_song));
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(16000, jce_midi_length(m));
    for (unsigned half = 0; half < 2; ++half) {
        int16_t samples[512 * 2];
        jce_midi_seek(m, 2000 + 8000 * half);
        TEST_ASSERT_EQUAL_UINT32(512, jce_midi_read(m, samples, 512));
        /* A bright piano can cross zero more than once per fundamental
         * period. Compare waveform recurrence at 440 and ~494 Hz. */
        unsigned best_period = 0;
        int64_t least_error = INT64_MAX;
        for (unsigned period = 58; period <= 79; ++period) {
            int64_t error = 0;
            for (unsigned i = 0; i < 400; ++i) {
                int delta = samples[2 * i] - samples[2 * (i + period)];
                error += (int64_t)delta * delta;
            }
            if (error < least_error) { best_period = period; least_error = error; }
        }
        TEST_ASSERT_INT_WITHIN(1, half ? 65 : 73, (int)best_period);
    }
    jce_midi_close(m);
}

static void test_miniaudio_backend_reads_matching_pcm(void)
{
    ma_decoding_backend_vtable *backends[] = {(ma_decoding_backend_vtable *)&g_jce_ma_midi_backend_vtable};
    ma_decoder_config config = ma_decoder_config_init(ma_format_s16, 0, 0);
    ma_decoder decoder;
    ma_uint64 length = 0, read = 0;
    int16_t expected[512], actual[512];
    config.ppCustomBackendVTables = backends;
    config.customBackendCount = 1;
    TEST_ASSERT_EQUAL_INT(MA_SUCCESS, ma_decoder_init_memory(song, sizeof(song), &config, &decoder));
    TEST_ASSERT_EQUAL_UINT32(JCE_MIDI_RATE, decoder.outputSampleRate);
    TEST_ASSERT_EQUAL_UINT32(JCE_MIDI_CHANNELS, decoder.outputChannels);
    TEST_ASSERT_EQUAL_INT(MA_SUCCESS, ma_decoder_get_length_in_pcm_frames(&decoder, &length));
    TEST_ASSERT_EQUAL_UINT32(24000, (uint32_t)length);
    TEST_ASSERT_EQUAL_INT(MA_SUCCESS, ma_decoder_seek_to_pcm_frame(&decoder, 9000));
    TEST_ASSERT_EQUAL_INT(MA_SUCCESS, ma_decoder_read_pcm_frames(&decoder, actual, 256, &read));
    TEST_ASSERT_EQUAL_UINT32(256, (uint32_t)read);
    JceMidi *m = jce_midi_open(song, sizeof(song));
    TEST_ASSERT_NOT_NULL(m);
    jce_midi_seek(m, 9000);
    jce_midi_read(m, expected, 256);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, actual, 512);
    jce_midi_close(m);
    ma_decoder_uninit(&decoder);
}

static void test_file_transport_matches_memory(void)
{
    ma_decoding_backend_vtable *backends[] = {(ma_decoding_backend_vtable *)&g_jce_ma_midi_backend_vtable};
    ma_decoder_config config = ma_decoder_config_init(ma_format_s16, 0, 0);
    ma_decoder decoder;
    ma_uint64 read = 0;
    int16_t from_file[256], from_memory[256];
    config.ppCustomBackendVTables = backends;
    config.customBackendCount = 1;
    fixture_created = jce_fs_host_write_new(fixture_path, song, sizeof(song));
    TEST_ASSERT_TRUE(fixture_created);
    TEST_ASSERT_EQUAL_INT(MA_SUCCESS, ma_decoder_init_file(fixture_path, &config, &decoder));
    TEST_ASSERT_EQUAL_INT(MA_SUCCESS, ma_decoder_seek_to_pcm_frame(&decoder, 10401));
    TEST_ASSERT_EQUAL_INT(MA_SUCCESS, ma_decoder_read_pcm_frames(&decoder, from_file, 128, &read));
    TEST_ASSERT_EQUAL_UINT32(128, (uint32_t)read);
    ma_decoder_uninit(&decoder);
    JceMidi *m = jce_midi_open(song, sizeof(song));
    TEST_ASSERT_NOT_NULL(m);
    jce_midi_seek(m, 10401);
    jce_midi_read(m, from_memory, 128);
    TEST_ASSERT_EQUAL_INT16_ARRAY(from_memory, from_file, 256);
    jce_midi_close(m);
}

static void test_dense_unison_has_headroom_and_exact_seeking(void)
{
    enum { VOICE_COUNT = 70, FRAMES = 12000 };
    static int16_t pcm[FRAMES * 2];
    uint8_t smf[22 + VOICE_COUNT * 4 + 16] = {
        'M','T','h','d',0,0,0,6,0,0,0,1,1,244,
        'M','T','r','k',0,0,0,0
    };
    size_t pos = 22;
    for (unsigned i = 0; i < VOICE_COUNT; ++i) {
        /* Offset the last notes: actually steal sounding voices in the limit test. */
        smf[pos++] = i < 64 ? 0 : 3; smf[pos++] = 0x90;
        smf[pos++] = 61; smf[pos++] = 127;
    }
    const uint8_t ending[] = {80, 0xb0, 10, 0, 100, 0xe0, 127, 127,
                              100, 0xb0, 11, 60, 110, 0xff, 47, 0};
    memcpy(smf + pos, ending, sizeof(ending));
    pos += sizeof(ending);
    smf[20] = (uint8_t)((pos - 22) >> 8); smf[21] = (uint8_t)(pos - 22);
    JceMidi *m = jce_midi_open(smf, pos);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(FRAMES, jce_midi_read(m, pcm, FRAMES));
    int peak = 0;
    for (unsigned i = 0; i < FRAMES * 2; ++i) {
        int x = pcm[i];
        if (x < 0) x = -x;
        if (x > peak) peak = x;
    }
    TEST_ASSERT_GREATER_THAN_INT(20000, peak);
    TEST_ASSERT_LESS_OR_EQUAL_INT(28672, peak);
    const uint32_t positions[] = {0, 1172, 9153, 511, 960, 7941, 6209, 6460};
    for (unsigned i = 0; i < sizeof(positions) / sizeof(positions[0]); ++i) {
        int16_t block[706];
        jce_midi_seek(m, positions[i]);
        TEST_ASSERT_EQUAL_UINT32(positions[i], jce_midi_cursor(m));
        TEST_ASSERT_EQUAL_UINT32(37, jce_midi_read(m, block, 37));
        TEST_ASSERT_EQUAL_UINT32(316, jce_midi_read(m, block + 74, 316));
        TEST_ASSERT_EQUAL_INT16_ARRAY(pcm + 2 * positions[i], block, 706);
    }
    jce_midi_close(m);
}

static void test_program_and_percussion_instrument_choices(void)
{
    uint8_t music[] = {
        'M','T','h','d',0,0,0,6,0,0,0,1,0,96,'M','T','r','k',0,0,0,11,
        0,0xc0,0,0,0x90,64,110,96,0xff,47,0
    };
    int16_t base[512], other[512];
    JceMidi *m = jce_midi_open(music, sizeof(music));
    TEST_ASSERT_NOT_NULL(m);
    jce_midi_read(m, base, 256);
    jce_midi_close(m);
    static const uint8_t programs[] = {1, 40, 73};
    for (unsigned i = 0; i < sizeof(programs); ++i) {
        music[24] = programs[i];
        m = jce_midi_open(music, sizeof(music));
        TEST_ASSERT_NOT_NULL(m);
        jce_midi_read(m, other, 256);
        TEST_ASSERT_TRUE(memcmp(other, base, sizeof(base)) != 0);
        jce_midi_close(m);
    }
    music[26] = 0x99; music[27] = 42; /* Closed hi-hat. */
    m = jce_midi_open(music, sizeof(music));
    TEST_ASSERT_NOT_NULL(m);
    jce_midi_seek(m, 4000);
    jce_midi_read(m, base, 256);
    for (unsigned i = 0; i < 512; ++i) TEST_ASSERT_EQUAL_INT(0, base[i]);
    jce_midi_close(m);
    music[27] = 46; /* Open hi-hat has a longer decay. */
    m = jce_midi_open(music, sizeof(music));
    TEST_ASSERT_NOT_NULL(m);
    jce_midi_seek(m, 4000);
    jce_midi_read(m, other, 256);
    TEST_ASSERT_TRUE(memcmp(other, base, sizeof(base)) != 0);
    jce_midi_close(m);
}

/* 160 frames/tick. Wheel at 6400, reset at 12800; pedal holds the
 * released key from frame 28160 until 110080. */
static JceMidi *expression_probe(uint8_t program, uint8_t key, uint8_t wheel)
{
    uint8_t probe[] = {
        'M','T','h','d',0,0,0,6,0,0,0,1,0,100,'M','T','r','k',0,0,0,35,
        0,0xc0,program, 0,0x90,key,96, 40,0xb0,1,wheel, 40,0xb0,121,0,
        0,0xb0,64,127, 96,0x80,key,0, 0x84,0,0xb0,64,0, 64,0xff,47,0
    };
    probe[21] = (uint8_t)(sizeof(probe) - 22);
    return jce_midi_open(probe, sizeof(probe));
}

static void test_bow_wheel_reset_exact_replay_and_patch_scope(void)
{
    static const uint8_t programs[] = {40,41,42,43,44,48,49,0,45,46,47,50,73};
    int16_t wet[1024], dry[1024], replay[1024];
    for (unsigned i = 0; i < sizeof(programs); ++i) {
        JceMidi *a = expression_probe(programs[i], 63, 127);
        JceMidi *b = expression_probe(programs[i], 63, 0);
        TEST_ASSERT_NOT_NULL(a);
        TEST_ASSERT_NOT_NULL(b);
        /* Compare against the uninterrupted stream during both slew ramps. */
        for (uint32_t n = 0; n < 16384; n += 512) {
            TEST_ASSERT_EQUAL_UINT32(512, jce_midi_read(a, wet, 512));
            TEST_ASSERT_EQUAL_UINT32(512, jce_midi_read(b, dry, 512));
            if (n == 9728)
                TEST_ASSERT_EQUAL_INT(i < 7, memcmp(wet, dry, sizeof(wet)) != 0);
            if (n == 6144 || n == 6656 || n == 12800 || n == 13312) {
                jce_midi_seek(a, n);
                TEST_ASSERT_EQUAL_UINT32(111, jce_midi_read(a, replay, 111));
                TEST_ASSERT_EQUAL_UINT32(401, jce_midi_read(a, replay + 222, 401));
                TEST_ASSERT_EQUAL_INT16_ARRAY(wet, replay, 1024);
            }
            if (n == 15872) TEST_ASSERT_EQUAL_INT16_ARRAY(dry, wet, 1024);
        }
        jce_midi_close(a);
        jce_midi_close(b);
    }
}

static int64_t energy_at(JceMidi *m, uint32_t frame)
{
    int16_t samples[1024];
    int64_t energy = 0;
    jce_midi_seek(m, frame);
    if (jce_midi_read(m, samples, 512) != 512) return -1;
    for (unsigned i = 0; i < 512; ++i)
        energy += (int64_t)samples[2 * i] * samples[2 * i];
    return energy;
}

static void test_piano_register_decay_and_pedal_release(void)
{
    for (unsigned p = 0; p < 4; ++p) {
        JceMidi *low = expression_probe((uint8_t)p, 45, 0);
        JceMidi *high = expression_probe((uint8_t)p, 81, 0);
        TEST_ASSERT_NOT_NULL(low);
        TEST_ASSERT_NOT_NULL(high);
        int64_t early_low = energy_at(low, 4000), early_high = energy_at(high, 4000);
        int64_t late_low = energy_at(low, 50000), late_high = energy_at(high, 50000);
        TEST_ASSERT_TRUE(early_low > 0 && early_high > 0 && late_high >= 0);
        TEST_ASSERT_TRUE(late_low > 0 && late_low < early_low && late_high < early_high);
        TEST_ASSERT_TRUE((double)late_high / early_high < (double)late_low / early_low);
        TEST_ASSERT_TRUE(energy_at(low, 109000) > 0); /* pedal still down */
        TEST_ASSERT_EQUAL_INT64(0, energy_at(low, 119000)); /* damper has settled */
        jce_midi_close(low);
        jce_midi_close(high);
    }
}

#include "midi_roll_cases.h"
#include "midi_piano_cases.h"

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_merge_tempo_pan_note_off_and_seek);
    RUN_TEST(test_smpte_and_running_status_reset);
    RUN_TEST(test_reject_truncation_bad_vlq_format_and_rate);
    RUN_TEST(test_sustain_then_all_sound_off);
    RUN_TEST(test_channel_pressure_sysex_and_pitch_wheel);
    RUN_TEST(test_miniaudio_backend_reads_matching_pcm);
    RUN_TEST(test_file_transport_matches_memory);
    RUN_TEST(test_dense_unison_has_headroom_and_exact_seeking);
    RUN_TEST(test_program_and_percussion_instrument_choices);
    RUN_TEST(test_bow_wheel_reset_exact_replay_and_patch_scope);
    RUN_TEST(test_piano_register_decay_and_pedal_release);
    RUN_TEST(test_roll_shared_tempo_and_host_file);
    RUN_TEST(test_roll_fifo_controls_and_point_boundaries);
    RUN_TEST(test_roll_smpte_and_empty);
    RUN_TEST(test_roll_dense_window_queries);
    RUN_TEST(test_piano_strike_harmonics_and_dynamics);
    int result = UNITY_END();
    jce_async_default_shutdown(JCE_ASYNC_SHUTDOWN_DRAIN, 5000u);
    return result;
}
