/* Coordinate the sequence and synthesizer, then deliver deterministic stereo
 * PCM with fixed-block lookahead. Decoder state belongs to one transport. */
#include "jce_midi.h"
#include "jce_midi_sequence.h"
#include "jce_midi_synth.h"
#include "os/core/jce_memory.h"

#include <stdlib.h>
#include <string.h>

#define END_FADE_FRAMES 96u
#define HEADROOM 28672
#define BLOCK 256u
#define GAIN_ONE 65536u
#define RELEASE_BLOCKS 8u

struct JceMidi {
    JceMidiSequence sequence;
    JceMidiSynth *synth;
    uint32_t next, cursor, render_frame;
    /* Fixed-grid lookahead has no dependency on the caller's callback size. */
    JceMidiMixFrame raw[2][BLOCK];
    int16_t pcm[BLOCK * JCE_MIDI_CHANNELS];
    uint32_t past[RELEASE_BLOCKS], queued, queued_gain, available, offset;
    unsigned bank;
};

static void clear_lookahead(JceMidi *m)
{
    m->queued = m->available = m->offset = 0;
    m->bank = 0;
    for (unsigned i = 0; i < RELEASE_BLOCKS; ++i) m->past[i] = GAIN_ONE;
}

JceMidi *jce_midi_open(const uint8_t *data, size_t size)
{
    JceMidiSequence sequence = {0};
    if (!jce_midi_sequence_parse(&sequence, data, size)) return NULL;
    JceMidi *m = JCE_CALLOC(1u, sizeof(*m));
    if (!m) {
        jce_midi_sequence_dispose(&sequence);
        return NULL;
    }
    m->sequence = sequence;
    m->synth = jce_midi_synth_create(sequence.programs);
    if (!m->synth) {
        jce_midi_close(m);
        return NULL;
    }
    clear_lookahead(m);
    return m;
}

void jce_midi_close(JceMidi *m)
{
    if (m) {
        jce_midi_synth_destroy(m->synth);
        jce_midi_sequence_dispose(&m->sequence);
        JCE_FREE(m);
    }
}

const JceMidiSequence *jce_midi_sequence(const JceMidi *m) { return &m->sequence; }
uint32_t jce_midi_length(const JceMidi *m) { return m->sequence.length; }
uint32_t jce_midi_cursor(const JceMidi *m) { return m->cursor; }

static uint32_t render_events(JceMidi *m, JceMidiMixFrame *out, uint32_t frames)
{
    uint32_t start = m->render_frame;
    if (frames > m->sequence.length - start) frames = m->sequence.length - start;
    uint32_t end = start + frames;
    while (m->render_frame < end) {
        while (m->next < m->sequence.count && m->sequence.events[m->next].time == m->render_frame)
            jce_midi_synth_dispatch(m->synth, &m->sequence.events[m->next++].message, m->render_frame == 0);
        uint32_t limit = end;
        if (m->next < m->sequence.count && m->sequence.events[m->next].time < limit)
            limit = (uint32_t)m->sequence.events[m->next].time;
        uint32_t n = limit - m->render_frame;
        jce_midi_synth_mix(m->synth, out, n);
        m->render_frame += n;
        if (out) out += n;
    }
    return frames;
}

static uint32_t peak_gain(const JceMidiMixFrame *raw, uint32_t frames)
{
    int32_t peak = HEADROOM;
    for (uint32_t i = 0; i < frames; ++i) {
        int left = abs(raw[i].left), right = abs(raw[i].right);
        if (left > peak) peak = left;
        if (right > peak) peak = right;
    }
    return (uint32_t)HEADROOM * GAIN_ONE / (uint32_t)peak;
}

static uint32_t boundary_gain(uint32_t current, const uint32_t past[RELEASE_BLOCKS])
{
    for (unsigned i = 0; i < RELEASE_BLOCKS; ++i) {
        uint32_t recovery = past[i] + (GAIN_ONE - past[i]) * i / RELEASE_BLOCKS;
        if (recovery < current) current = recovery;
    }
    return current;
}

/* Limit from actual stereo peaks, never from a guess about correlated notes.
 * Both boundary gains are <= the current block's ceiling. Interpolating
 * between them keeps its entire waveform in range and leaves stereo intact.
 * A peak is anticipated by <=8 ms and its influence expires within 64 ms. */
static void prepare_pcm(JceMidi *m)
{
    JceMidiMixFrame *current = m->raw[m->bank];
    if (!m->queued) {
        m->queued = render_events(m, current, BLOCK);
        m->queued_gain = peak_gain(current, m->queued);
    }
    m->offset = 0;
    m->available = m->queued;
    if (!m->available) return;
    uint32_t first = boundary_gain(m->queued_gain, m->past);
    memmove(m->past + 1, m->past, (RELEASE_BLOCKS - 1u) * sizeof(m->past[0]));
    m->past[0] = m->queued_gain;
    m->bank ^= 1u;
    m->queued = render_events(m, m->raw[m->bank], BLOCK);
    m->queued_gain = peak_gain(m->raw[m->bank], m->queued);
    uint32_t last = boundary_gain(m->queued_gain, m->past);
    for (uint32_t j = 0; j < m->available; ++j) {
        int gain = (int)first + ((int)last - (int)first) * (int)j / (int)m->available;
        uint32_t remaining = m->sequence.length - (m->cursor + j + 1u);
        if (remaining < END_FADE_FRAMES) gain = gain * (int)remaining / (int)END_FADE_FRAMES;
        m->pcm[2*j] = (int16_t)((int64_t)current[j].left * gain / GAIN_ONE);
        m->pcm[2*j+1] = (int16_t)((int64_t)current[j].right * gain / GAIN_ONE);
    }
}

static void consume(JceMidi *m, int16_t *out, uint32_t frames)
{
    while (frames) {
        if (m->offset == m->available) prepare_pcm(m);
        uint32_t n = m->available - m->offset;
        if (n > frames) n = frames;
        if (out) {
            memcpy(out, m->pcm + m->offset * 2u, n * 2u * sizeof(*out));
            out += n * 2u;
        }
        m->cursor += n;
        m->offset += n;
        frames -= n;
    }
}

void jce_midi_seek(JceMidi *m, uint32_t frame)
{
    if (frame > m->sequence.length) frame = m->sequence.length;
    if (frame == m->cursor) return;
    /* Distant seeks advance events analytically, then replay only the history
     * that can still affect the limiter at the destination. */
    if (frame > m->cursor && frame - m->cursor <= (RELEASE_BLOCKS + 1u) * BLOCK) {
        consume(m, NULL, frame - m->cursor);
        return;
    }
    uint32_t block = frame / BLOCK;
    uint32_t start = block > RELEASE_BLOCKS ? (block - RELEASE_BLOCKS) * BLOCK : 0;
    if (start < m->render_frame) {
        m->render_frame = m->next = 0;
        jce_midi_synth_reset(m->synth);
    }
    render_events(m, NULL, start - m->render_frame);
    clear_lookahead(m);
    m->cursor = start;
    consume(m, NULL, frame - start);
}

uint32_t jce_midi_read(JceMidi *m, int16_t *out, uint32_t frames)
{
    if (frames > m->sequence.length - m->cursor) frames = m->sequence.length - m->cursor;
    if (out) consume(m, out, frames);
    else jce_midi_seek(m, m->cursor + frames);
    return frames;
}
