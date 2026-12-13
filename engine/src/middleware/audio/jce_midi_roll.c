/* Read-only key spans from the exact timed events consumed by playback. */
#include "jce_midi_roll.h"
#include "media/midi/jce_midi_format.h"
#include "os/core/jce_memory.h"

#define NOTES_PER_BLOCK 32u

struct JceMidiRollIndex {
    JceMidiRollInfo info;
    JceMidiRollNote *notes;  /* in stable merged onset order */
    uint32_t leaf_count;
    uint32_t *max_end;       /* segment tree over blocks of 32 notes */
};

typedef struct { uint32_t first, last; } NoteQueue;
typedef struct {
    NoteQueue held[16][128];
    uint32_t active[16];
    uint8_t program[16];
} RollBuilder;

/* While a key is held, its end_frame stores the next one-based note index.
 * Closing it consumes that link. This avoids a second note-sized array. */
static void release_key(JceMidiRollIndex *roll, RollBuilder *b, unsigned ch,
                        unsigned key, uint32_t frame)
{
    NoteQueue *q = &b->held[ch][key];
    if (!q->first) return;
    JceMidiRollNote *note = &roll->notes[q->first - 1u];
    q->first = note->end_frame;
    if (!q->first) q->last = 0;
    note->end_frame = frame;
    --b->active[ch];
}

static void release_channel(JceMidiRollIndex *roll, RollBuilder *b, unsigned ch, uint32_t frame)
{
    if (!b->active[ch]) return;
    for (unsigned key = 0; key < 128; ++key)
        while (b->held[ch][key].first) release_key(roll, b, ch, key, frame);
}

static void add_note(JceMidiRollIndex *roll, RollBuilder *b, const JceMidiTimedEvent *ev)
{
    JceMidiMessage m = ev->message;
    uint32_t index = roll->info.note_count++;
    NoteQueue *q = &b->held[m.channel][m.key];
    if (q->last) roll->notes[q->last - 1u].end_frame = index + 1u;
    else q->first = index + 1u;
    q->last = index + 1u;
    ++b->active[m.channel];
    roll->notes[index] = (JceMidiRollNote){(uint32_t)ev->time, 0u,
        m.key, (uint8_t)m.value, m.channel, ev->track, b->program[m.channel]};
    roll->info.channel_mask |= (uint16_t)(1u << m.channel);
    if (m.key < roll->info.min_key) roll->info.min_key = m.key;
    if (m.key > roll->info.max_key) roll->info.max_key = m.key;
}

/* A point at frame F ends after every held span ending at F. Represent that
 * ordering with one bit, so a query on the release boundary skips whole
 * blocks even when thousands of notes share the same release. SMF validation
 * caps times at 15 minutes, far below the unsigned arithmetic limit here. */
static uint32_t end_code(const JceMidiRollNote *note)
{
    return 2u * note->end_frame - (note->end_frame > note->start_frame ? 1u : 0u);
}

JceMidiRollIndex *jce_midi_roll_create(const JceMidiSequence *sequence)
{
    JceMidiRollIndex *roll = JCE_CALLOC(1u, sizeof(*roll));
    if (!roll) return NULL;
    roll->info.sample_rate = JCE_MIDI_RATE;
    roll->info.track_count = sequence->track_count;
    uint32_t count = 0;
    for (uint32_t i = 0; i < sequence->count; ++i)
        if (sequence->events[i].message.kind == JCE_MIDI_NOTE_ON) ++count;
    if (!count) return roll;

    roll->leaf_count = 1;
    while (roll->leaf_count * NOTES_PER_BLOCK < count) roll->leaf_count *= 2u;
    roll->max_end = JCE_CALLOC(2u * roll->leaf_count, sizeof(*roll->max_end));
    roll->notes = JCE_MALLOC((size_t)count * sizeof(*roll->notes));
    if (!roll->max_end || !roll->notes) {
        jce_midi_roll_destroy(roll);
        return NULL;
    }
    roll->info.min_key = 127;
    RollBuilder b = {0};
    for (uint32_t i = 0; i < sequence->count; ++i) {
        const JceMidiTimedEvent *ev = &sequence->events[i];
        const JceMidiMessage *m = &ev->message;
        if (m->kind == JCE_MIDI_NOTE_ON) add_note(roll, &b, ev);
        else if (m->kind == JCE_MIDI_NOTE_OFF)
            release_key(roll, &b, m->channel, m->key, (uint32_t)ev->time);
        else if (m->kind == JCE_MIDI_PROGRAM) b.program[m->channel] = (uint8_t)m->value;
        else if (m->kind == JCE_MIDI_CONTROL && (m->key == 120 || m->key == 123))
            release_channel(roll, &b, m->channel, (uint32_t)ev->time);
    }
    for (unsigned ch = 0; ch < 16; ++ch) release_channel(roll, &b, ch, sequence->length);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t *max = &roll->max_end[roll->leaf_count + i / NOTES_PER_BLOCK];
        uint32_t end = end_code(&roll->notes[i]);
        if (end > *max) *max = end;
    }
    for (uint32_t i = roll->leaf_count - 1u; i > 0; --i) {
        uint32_t left = roll->max_end[2u * i], right = roll->max_end[2u * i + 1u];
        roll->max_end[i] = left > right ? left : right;
    }
    return roll;
}

void jce_midi_roll_destroy(JceMidiRollIndex *roll)
{
    if (!roll) return;
    JCE_FREE(roll->max_end);
    JCE_FREE(roll->notes);
    JCE_FREE(roll);
}

const JceMidiRollInfo *jce_midi_roll_info(const JceMidiRollIndex *roll)
{
    return &roll->info;
}

typedef struct {
    double from, to;
    JceMidiRollNote *out;
    size_t capacity, written;
    bool truncated;
} RollQuery;

static bool ends_before(uint32_t code, double from)
{
    double end = (double)((code + 1u) / 2u) / JCE_MIDI_RATE;
    return end < from || (end == from && (code & 1u));
}

static void query_block(const JceMidiRollIndex *roll, RollQuery *q, uint32_t node,
                        uint32_t first, uint32_t width)
{
    if (q->truncated || first >= roll->info.note_count ||
        (double)roll->notes[first].start_frame / JCE_MIDI_RATE >= q->to ||
        ends_before(roll->max_end[node], q->from)) return;
    if (width > NOTES_PER_BLOCK) {
        width /= 2u;
        query_block(roll, q, node * 2u, first, width);
        query_block(roll, q, node * 2u + 1u, first + width, width);
        return;
    }
    for (uint32_t i = first; i < first + width && i < roll->info.note_count; ++i) {
        const JceMidiRollNote *n = &roll->notes[i];
        if ((double)n->start_frame / JCE_MIDI_RATE >= q->to) break;
        if (ends_before(end_code(n), q->from)) continue;
        if (q->written == q->capacity) { q->truncated = true; break; }
        q->out[q->written++] = *n;
    }
}

size_t jce_midi_roll_query(const JceMidiRollIndex *roll, double from, double to,
                           JceMidiRollNote *out, size_t capacity, bool *truncated)
{
    RollQuery q = {from, to, out, capacity, 0, false};
    if (roll && roll->info.note_count && to > from && (out || !capacity))
        query_block(roll, &q, 1, 0, roll->leaf_count * NOTES_PER_BLOCK);
    if (truncated) *truncated = q.truncated;
    return q.written;
}
