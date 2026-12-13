/* SMF container validation, stable track merge and tempo-to-frame conversion. */
#include "jce_midi_sequence.h"
#include "jce_midi_format.h"
#include "os/core/jce_memory.h"

#include <stdlib.h>
#include <string.h>

#define MAX_EVENTS 262144u
#define MAX_TRACKS 256u
#define MAX_FRAMES (15u * 60u * JCE_MIDI_RATE)

typedef struct {
    JceMidiSequence sequence;
    uint32_t capacity;
    uint8_t track;
} SmfReader;

static uint32_t be16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return (be16(p) << 16) | be16(p + 2);
}

static bool vlq(const uint8_t **cursor, const uint8_t *end, uint32_t *value)
{
    uint32_t result = 0;
    for (unsigned i = 0; i < 4 && *cursor < end; ++i) {
        uint8_t b = *(*cursor)++;
        result = (result << 7) | (b & 127u);
        if (!(b & 128u)) {
            *value = result;
            return true;
        }
    }
    return false;
}

static bool add_event(SmfReader *m, uint64_t tick, JceMidiMessage message)
{
    if (m->sequence.count == m->capacity) {
        uint32_t cap = m->capacity ? m->capacity * 2u : 256u;
        JceMidiTimedEvent *events;
        if (cap > MAX_EVENTS) return false;
        events = JCE_REALLOC(m->sequence.events, cap * sizeof(*events));
        if (!events) return false;
        m->sequence.events = events;
        m->capacity = cap;
    }
    JceMidiTimedEvent *e = &m->sequence.events[m->sequence.count];
    e->time = tick;
    e->order = m->sequence.count++;
    e->message = message;
    e->track = m->track;
    if (message.kind == JCE_MIDI_PROGRAM && message.channel != 9)
        m->sequence.programs[message.value] = true;
    return true;
}

static bool parse_track(SmfReader *m, const uint8_t *p, const uint8_t *end)
{
    uint64_t tick = 0;
    uint8_t running = 0;
    while (p < end) {
        uint32_t delta, len;
        uint8_t status;
        if (!vlq(&p, end, &delta) || p == end) return false;
        tick += delta;
        status = (*p & 128u) ? *p++ : running;
        if (status == 0xffu || status == 0xf0u || status == 0xf7u) {
            uint8_t type = 0;
            running = 0;
            if (status == 0xffu) {
                if (p == end) return false;
                type = *p++;
            }
            if (!vlq(&p, end, &len) || len > (size_t)(end - p)) return false;
            if (type == 0x2fu)
                return !len && p == end && add_event(m, tick, (JceMidiMessage){ .kind = JCE_MIDI_END });
            if (type == 0x51u) {
                if (len != 3) return false;
                uint32_t tempo = ((uint32_t)*p << 16) | be16(p + 1);
                JceMidiMessage message = { .kind = JCE_MIDI_TEMPO, .value = tempo };
                if (!tempo || !add_event(m, tick, message)) return false;
            }
            p += len;
            continue;
        }
        JceMidiMessage message;
        size_t width = jce_midi_read_channel(status, p, (size_t)(end - p), &message);
        if (!width || !add_event(m, tick, message)) return false;
        p += width;
        running = status;
    }
    return false;  /* every track must end with End Of Track */
}

static int compare_events(const void *lhs, const void *rhs)
{
    const JceMidiTimedEvent *a = lhs, *b = rhs;
    if (a->time != b->time) return a->time < b->time ? -1 : 1;
    return (a->order > b->order) - (a->order < b->order);
}

static bool set_timing(SmfReader *m, unsigned division)
{
    uint64_t numerator = UINT64_C(500000) * JCE_MIDI_RATE;
    uint64_t denominator = (uint64_t)division * 1000000u;
    uint64_t remainder = 0, tick = 0, frame = 0;
    bool smpte = (division & 0x8000u) != 0;
    if (smpte) {
        unsigned fps = 256u - (division >> 8);
        if (fps != 24 && fps != 25 && fps != 29 && fps != 30) return false;
        numerator = (fps == 29 ? 1001u : 1u) * JCE_MIDI_RATE;
        denominator = (fps == 29 ? 30000u : fps) * (division & 255u);
    }
    if (!denominator) return false;
    qsort(m->sequence.events, m->sequence.count, sizeof(JceMidiTimedEvent), compare_events);
    for (uint32_t i = 0; i < m->sequence.count; ++i) {
        JceMidiTimedEvent *e = &m->sequence.events[i];
        uint64_t delta = e->time - tick;
        tick = e->time;
        if (delta > (UINT64_MAX - remainder) / numerator) return false;
        uint64_t elapsed = delta * numerator + remainder;
        if (elapsed / denominator > MAX_FRAMES - frame) return false;
        frame += elapsed / denominator;
        remainder = elapsed % denominator;
        e->time = frame;
        if (!smpte && e->message.kind == JCE_MIDI_TEMPO)
            numerator = (uint64_t)e->message.value * JCE_MIDI_RATE;
    }
    m->sequence.length = frame ? (uint32_t)frame : 1u;
    return true;
}

bool jce_midi_sequence_parse(JceMidiSequence *sequence, const uint8_t *data, size_t size)
{
    if (!data || size < 14 || size > JCE_MIDI_MAX_BYTES || memcmp(data, "MThd", 4))
        return false;
    uint32_t header = be32(data + 4);
    unsigned format = be16(data + 8), tracks = be16(data + 10);
    if (header < 6 || header > size - 8 || format > 1 || !tracks ||
        tracks > MAX_TRACKS || (!format && tracks != 1)) return false;

    SmfReader reader = {0};
    reader.sequence.programs[0] = true;
    size_t pos = 8u + header;
    unsigned seen = 0;
    while (size - pos >= 8) {
        uint32_t len = be32(data + pos + 4);
        bool track = memcmp(data + pos, "MTrk", 4) == 0;
        pos += 8u;
        if (len > size - pos) goto fail;
        if (track) {
            if (seen >= tracks) goto fail;
            reader.track = (uint8_t)seen++;
            if (!parse_track(&reader, data + pos, data + pos + len)) goto fail;
        }
        pos += len;
    }
    if (pos != size || seen != tracks || !set_timing(&reader, be16(data + 12))) goto fail;
    reader.sequence.track_count = (uint16_t)seen;
    *sequence = reader.sequence;
    return true;
fail:
    jce_midi_sequence_dispose(&reader.sequence);
    return false;
}

void jce_midi_sequence_dispose(JceMidiSequence *sequence)
{
    JCE_FREE(sequence->events);
    *sequence = (JceMidiSequence){0};
}
