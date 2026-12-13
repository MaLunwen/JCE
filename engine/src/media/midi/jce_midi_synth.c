/* Procedural instruments and channel/voice state. Produces unclipped, wide
 * stereo samples. The synth consumes messages and has no file or transport. */
#include "jce_midi_synth.h"
#include "jce_midi_format.h"
#include "jce_midi_timbres.h"
#include "jce_midi_acoustic.h"
#include "jce_midi_piano.h"
#include "os/core/jce_memory.h"

#include <math.h>
#include <string.h>

#define VOICES 64u
#define STEAL_FADE 96u
#define WAVE_SIZE 512u
#define BANDS 4u
#define PIANO_BANDS 5u
#define PIANO_REGISTERS 6u
#define PIANO_STAGES 3u
#define MOD_RAMP 1024u

enum { GM_STATIC, PIANO, BOWED };

typedef struct {
    uint16_t bend, from[2], level[2];
    uint32_t slew, mod_slew;
    uint16_t mod_from, mod_depth; /* controller depth, in 1/256 steps */
    uint8_t program, volume, expression, pan, sustain;
} Channel;

typedef struct {
    uint32_t phase, step, age, release, release_length, sequence;
    uint32_t attack, decay, tail;
    uint32_t second_phase, second_step, amplitude_rate, brightness_rate, vibrato_scale;
    uint8_t channel, key, velocity, program, sustain, drum, tone, register_mix;
    const int16_t *wave, *body, *upper_wave, *upper_body;
    const int16_t *hard_wave, *upper_hard;
    uint16_t hammer_mix;
    bool active, held;
} Voice;

struct JceMidiSynth {
    uint32_t serial;
    Channel channels[16];
    Voice voices[VOICES], tails[VOICES];
    int16_t (*banks)[WAVE_SIZE];
    uint16_t slots[128];
    int16_t sine[WAVE_SIZE];
    double steps[128];
};

static unsigned channel_gain(const Channel *c, unsigned side, uint32_t frame)
{
    if (frame >= c->slew) return c->level[side];
    return (unsigned)((int)c->level[side] +
           ((int)c->from[side] - (int)c->level[side]) * (int)(c->slew - frame) / (int)STEAL_FADE);
}

static unsigned mod_depth_at(const Channel *c, uint32_t frame)
{
    if (frame >= c->mod_slew) return c->mod_depth;
    return (unsigned)((int)c->mod_depth +
        ((int)c->mod_from - (int)c->mod_depth) * (int)(c->mod_slew - frame) / (int)MOD_RAMP);
}

static void set_mod_depth(Channel *c, uint8_t value, bool immediate)
{
    if (c->mod_depth == (unsigned)value * 256u) return;
    c->mod_from = (uint16_t)mod_depth_at(c, 0);
    c->mod_depth = (uint16_t)(value * 256u);
    c->mod_slew = immediate ? 0 : MOD_RAMP;
}

static void update_channel_gain(Channel *c, bool immediate)
{
    unsigned total = 32767u * c->volume * c->expression / (127u * 127u);
    unsigned left = total * (127u - c->pan) / 127u, right = total * c->pan / 127u;
    if (c->level[0] == left && c->level[1] == right) return;
    c->from[0] = (uint16_t)channel_gain(c, 0, 0);
    c->from[1] = (uint16_t)channel_gain(c, 1, 0);
    c->level[0] = (uint16_t)left;
    c->level[1] = (uint16_t)right;
    c->slew = immediate ? 0 : STEAL_FADE;
}

void jce_midi_synth_reset(JceMidiSynth *m)
{
    memset(m->voices, 0, sizeof(m->voices));
    memset(m->tails, 0, sizeof(m->tails));
    memset(m->channels, 0, sizeof(m->channels));
    for (unsigned i = 0; i < 16; ++i) {
        m->channels[i].volume = 100;
        m->channels[i].expression = 127;
        m->channels[i].pan = 64;
        m->channels[i].bend = 8192;
        update_channel_gain(&m->channels[i], true);
    }
    m->serial = 0;
}

static int bowed_patch(unsigned program)
{
    if (program >= 40u && program <= 44u) return (int)program - 40;
    if (program == 48u || program == 49u) return (int)program - 43;
    return -1;
}

/* Each table is one periodic sum of partials safe at that bank's upper
 * pitch. The existing patches use four bands; pianos carry a fifth for
 * audible upper harmonics in bass and midrange notes. */
static void build_wave_bank(const JceMidiSynth *m, int16_t bank[][WAVE_SIZE],
                            unsigned bands, const uint8_t *harmonics,
                            const uint8_t *weights, unsigned partials)
{
    for (unsigned band = 0; band < bands; ++band) {
        unsigned count = 0;
        int sum_weights = 0;
        while (count < partials && harmonics[count] <= (1u << band))
            sum_weights += weights[count++];
        for (unsigned j = 0; j < WAVE_SIZE; ++j) {
            int sum = 0;
            for (unsigned h = 0; h < count; ++h)
                sum += weights[h] * m->sine[(j * harmonics[h]) % WAVE_SIZE];
            bank[band][j] = (int16_t)(sum / sum_weights);
        }
    }
}

static bool prepare_bank(JceMidiSynth *m, const bool used[128])
{
    static const uint8_t gm_harmonics[] = {1, 2, 3, 4, 5, 6, 8};
    static const uint8_t piano_harmonics[] = {1, 2, 3, 4, 5, 6, 7, 8,
                                               9, 10, 11, 12, 13, 14, 15, 16};
    unsigned count = 0;
    for (unsigned p = 0; p < 128; ++p) {
        if (!used[p]) continue;
        m->slots[p] = (uint16_t)count;
        if (p < 4u) count += PIANO_REGISTERS * PIANO_STAGES * PIANO_BANDS;
        else count += bowed_patch(p) >= 0 ? 8u * BANDS : BANDS;
    }
    m->banks = JCE_CALLOC(count, sizeof(*m->banks));
    if (!m->banks) return false;
    for (unsigned p = 0; p < 128; ++p) {
        if (!used[p]) continue;
        unsigned slot = m->slots[p];
        int patch = bowed_patch(p);
        if (p < 4u) {
            for (unsigned r = 0; r < PIANO_REGISTERS; ++r)
                for (unsigned stage = 0; stage < PIANO_STAGES; ++stage) {
                    build_wave_bank(m, m->banks + slot, PIANO_BANDS, piano_harmonics,
                                    piano_partials[p][r][stage], 16u);
                    slot += PIANO_BANDS;
                }
        } else if (patch >= 0) {
            for (unsigned r = 0; r < 4; ++r)
                for (unsigned stage = 0; stage < 2; ++stage) {
                    build_wave_bank(m, m->banks + slot, BANDS, gm_harmonics,
                                    bowed_partials[patch][r][stage], 7u);
                    slot += BANDS;
                }
        } else {
            build_wave_bank(m, m->banks + slot, BANDS, gm_harmonics, gm_partials[p], 7u);
        }
    }
    return true;
}

JceMidiSynth *jce_midi_synth_create(const bool programs[128])
{
    JceMidiSynth *m = JCE_CALLOC(1u, sizeof(*m));
    if (!m) return NULL;
    for (unsigned i = 0; i < WAVE_SIZE; ++i)
        m->sine[i] = (int16_t)(32767.0 * sin(6.283185307179586 * i / WAVE_SIZE));
    for (unsigned i = 0; i < 128; ++i)
        m->steps[i] = (4294967296.0 * 440.0 / JCE_MIDI_RATE) *
                      pow(2.0, ((double)i - 69.0) / 12.0);
    if (!prepare_bank(m, programs)) {
        jce_midi_synth_destroy(m);
        return NULL;
    }
    jce_midi_synth_reset(m);
    return m;
}

void jce_midi_synth_destroy(JceMidiSynth *m)
{
    if (m) {
        JCE_FREE(m->banks);
        JCE_FREE(m);
    }
}

enum { KICK = 1, SNARE, TOM, HAT, CYMBAL, METAL, HAND };

static void setup_drum(Voice *v)
{
    unsigned key = v->key, hz, length;
    if (key == 35 || key == 36) {
        v->drum = KICK; hz = key == 35 ? 49 : 58; length = 290;
    } else if (key == 38 || key == 39 || key == 40) {
        v->drum = SNARE; hz = key == 40 ? 222 : 181; length = key == 39 ? 115 : 170;
    } else if (key == 42 || key == 44 || key == 46) {
        v->drum = HAT; hz = 0; length = key == 46 ? 335 : (key == 42 ? 70 : 90);
    } else if (key == 41 || key == 43 || key == 45 || key == 47 || key == 48 || key == 50) {
        v->drum = TOM; hz = 75 + (key - 41) * 11; length = 280;
    } else if (key >= 49 && key <= 59 && key != 53 && key != 54 && key != 56 && key != 58) {
        v->drum = CYMBAL; hz = 460 + (key - 49) * 57; length = 680;
    } else if (key == 53 || key == 56 || key == 80 || key == 81) {
        v->drum = METAL; hz = 460 + key * 7; length = key == 80 ? 85 : 310;
    } else {
        v->drum = HAND; hz = 170 + key * 5; length = 60 + key % 9 * 12;
    }
    v->attack = JCE_MIDI_RATE / 1000u;
    v->decay = length * (JCE_MIDI_RATE / 1000u);
    v->sustain = 0;
    v->step = (uint32_t)((UINT64_C(1) << 32) * hz / JCE_MIDI_RATE);
    v->release_length = STEAL_FADE;
}

/* Q20 reciprocal time. Half-life curves can be evaluated at any note age,
 * including a backwards seek; there is no recursive filter state to warm up. */
static uint32_t half_life_rate(unsigned ms)
{
    return (1u << 20) / (ms * (JCE_MIDI_RATE / 1000u));
}

static unsigned decaying_level(uint32_t age, uint32_t rate)
{
    if (age >= (1u << 21)) return 0;
    uint32_t t = age * rate;
    unsigned halves = t >> 20;
    return halves >= 9 ? 0 : (256u - ((t >> 13) & 127u)) >> halves;
}

static void set_pitch(const JceMidiSynth *m, Voice *v)
{
    if (v->drum) return;
    double bend = ((double)m->channels[v->channel].bend - 8192.0) / 8192.0;
    v->step = (uint32_t)(m->steps[v->key] * pow(2.0, bend / 6.0));
    unsigned band = v->tone == PIANO ? PIANO_BANDS - 1u : BANDS - 1u;
    /* Leave space for the pitch modulation of the bowed patches. The extra
     * piano string shares the selected band and is detuned slightly. */
    uint32_t limit = v->tone == BOWED ? UINT32_C(0x76000000) :
                     v->tone == PIANO ? UINT32_C(0x7f800000) : UINT32_C(0x80000000);
    while (band && v->step >= (limit >> band)) --band;
    unsigned slot = m->slots[v->program] + band;
    v->wave = m->banks[slot];
    if (v->tone == PIANO) {
        unsigned key = v->key < 33u ? 33u : (v->key > 93u ? 93u : v->key);
        unsigned reg = (key - 33u) / 12u;
        unsigned next = reg + 1u < PIANO_REGISTERS ? reg + 1u : reg;
        unsigned stride = PIANO_STAGES * PIANO_BANDS;
        v->register_mix = (uint8_t)(((key - 33u) % 12u) * 256u / 12u);
        v->wave = m->banks[slot + reg * stride];
        v->hard_wave = m->banks[slot + reg * stride + PIANO_BANDS];
        v->body = m->banks[slot + reg * stride + 2u * PIANO_BANDS];
        v->upper_wave = m->banks[slot + next * stride];
        v->upper_hard = m->banks[slot + next * stride + PIANO_BANDS];
        v->upper_body = m->banks[slot + next * stride + 2u * PIANO_BANDS];

        unsigned ms = ((256u - v->register_mix) * piano_half_ms[v->program][reg] +
                       v->register_mix * piano_half_ms[v->program][next]) / 256u;
        v->amplitude_rate = half_life_rate(ms);
        /* After four amplitude halvings the remaining string energy rings
         * down more slowly. Preserve the quiet tail while the damper is up. */
        v->decay = 4u * ms * (JCE_MIDI_RATE / 1000u);
        /* Width in parts per 10000; reduce beating in the bass register. */
        unsigned width = v->program == 3 ? 32u : 6u + v->key / 12u;
        v->second_step = v->step + (v->step / 10000u) * width;
    } else if (v->tone == BOWED) {
        /* Phase displacement at 5.25 Hz: about +/-20 cents naturally, +/-54 at full wheel. */
        v->vibrato_scale = (uint32_t)(v->step * (30.5 / 32768.0));

        unsigned key = v->key < 45u ? 45u : (v->key > 81u ? 81u : v->key);
        unsigned reg = (key - 45u) / 12u;
        unsigned next = reg < 3u ? reg + 1u : reg;
        v->register_mix = (uint8_t)(((key - 45u) % 12u) * 256u / 12u);
        v->wave = m->banks[slot + (2u * reg) * BANDS];
        v->body = m->banks[slot + (2u * reg + 1u) * BANDS];
        v->upper_wave = m->banks[slot + (2u * next) * BANDS];
        v->upper_body = m->banks[slot + (2u * next + 1u) * BANDS];
    }
}

static unsigned steal_priority(const Voice *v)
{
    return v->release ? 0 : (!v->held ? 1 : 2);
}

static void note_on(JceMidiSynth *m, unsigned ch, uint8_t key, uint8_t velocity)
{
    unsigned slot = 0;
    for (unsigned i = 0; i < VOICES; ++i) {
        const Voice *other = &m->voices[i], *current = &m->voices[slot];
        if (!other->active) { slot = i; break; }
        if (steal_priority(other) < steal_priority(current) ||
            (steal_priority(other) == steal_priority(current) && other->sequence < current->sequence))
            slot = i;
    }
    Voice *v = &m->voices[slot];
    if (v->active && v->age) {
        m->tails[slot] = *v;
        m->tails[slot].tail = STEAL_FADE;
    }
    memset(v, 0, sizeof(*v));
    v->sequence = m->serial++;
    v->channel = (uint8_t)ch;
    v->key = key;
    v->velocity = velocity;
    v->active = v->held = true;
    v->program = m->channels[ch].program;
    if (ch == 9) {
        setup_drum(v);
        if (key == 42 || key == 44) {
            for (unsigned i = 0; i < VOICES; ++i) {
                Voice *open = &m->voices[i];
                if (open->active && open->channel == 9 && open->key == 46 && !open->release)
                    open->release = open->release_length;
            }
        }
    } else {
        MidiEnvelope env = gm_envelopes[v->program / 8u];
        if (v->program == 45 || v->program == 46) env = (MidiEnvelope){3, 680, 12, 75};
        if (v->program < 4u) {
            unsigned piano_key = key < 21u ? 21u : key > 108u ? 108u : key;
            unsigned distance = 108u - piano_key;
            v->tone = PIANO;
            v->hammer_mix = velocity <= 40u ? 0u :
                (velocity >= 112u ? 256u : (uint16_t)((velocity - 40u) * 256u / 72u));
            v->brightness_rate = half_life_rate(95u + distance);
            env.attack_ms = v->program == 2u ? 3u : 7u;
            env.release_ms = (uint16_t)(v->program == 2u ? 225u : 125u + distance);
        } else if (bowed_patch(v->program) >= 0) {
            /* Full-amplitude rise, in ms; solo, tremolo and section entries
             * keep distinct bow attacks. Short notes have an audible onset. */
            static const uint16_t rise[] = {140, 180, 155, 220, 140, 220, 440};
            v->tone = BOWED;
            env.attack_ms = rise[bowed_patch(v->program)];
            env.sustain = 255;
            env.release_ms = v->program >= 48u ? 225u : 145u;
        }
        v->attack = env.attack_ms * (JCE_MIDI_RATE / 1000u);
        v->decay = env.decay_ms * (JCE_MIDI_RATE / 1000u);
        v->sustain = env.sustain;
        v->release_length = env.release_ms * (JCE_MIDI_RATE / 1000u);
        set_pitch(m, v);
    }
}

static void note_off(JceMidiSynth *m, unsigned ch, uint8_t key)
{
    Voice *oldest = NULL;
    for (unsigned i = 0; i < VOICES; ++i) {
        Voice *v = &m->voices[i];
        if (v->active && v->held && v->key == key && v->channel == ch &&
            (!oldest || v->sequence < oldest->sequence)) oldest = v;
    }
    if (oldest) {
        oldest->held = false;
        if (!oldest->drum && !m->channels[ch].sustain) oldest->release = oldest->release_length;
    }
}

static void control(JceMidiSynth *m, unsigned ch, uint8_t key, uint8_t value, bool initial_frame)
{
    Channel *c = &m->channels[ch];
    switch (key) {
    case 1: set_mod_depth(c, value, initial_frame); return;
    case 7: c->volume = value; update_channel_gain(c, initial_frame); return;
    case 10: c->pan = value; update_channel_gain(c, initial_frame); return;
    case 11: c->expression = value; update_channel_gain(c, initial_frame); return;
    case 64: c->sustain = value >= 64; break;
    case 120: case 123: break;
    case 121:
        set_mod_depth(c, 0, initial_frame);
        c->sustain = 0;
        c->expression = 127;
        update_channel_gain(c, initial_frame);
        c->bend = 8192;
        break;
    default: return;
    }
    for (unsigned i = 0; i < VOICES; ++i) {
        if (key == 120 && m->tails[i].channel == ch) m->tails[i].active = false;
        Voice *v = &m->voices[i];
        if (!v->active || v->channel != ch) continue;
        if (key == 120) v->active = false;
        if (key == 121) set_pitch(m, v);
        if (key == 123) v->held = false;
        if (!v->drum && !v->held && !c->sustain && !v->release) v->release = v->release_length;
    }
}

void jce_midi_synth_dispatch(JceMidiSynth *m, const JceMidiMessage *message, bool initial_frame)
{
    unsigned ch = message->channel;
    switch (message->kind) {
    case JCE_MIDI_NOTE_OFF: note_off(m, ch, message->key); break;
    case JCE_MIDI_NOTE_ON: note_on(m, ch, message->key, (uint8_t)message->value); break;
    case JCE_MIDI_CONTROL: control(m, ch, message->key, (uint8_t)message->value, initial_frame); break;
    case JCE_MIDI_PROGRAM: m->channels[ch].program = (uint8_t)message->value; break;
    case JCE_MIDI_BEND:
        m->channels[ch].bend = (uint16_t)message->value;
        for (unsigned i = 0; i < VOICES; ++i) {
            Voice *v = &m->voices[i];
            if (v->active && v->channel == ch) set_pitch(m, v);
        }
        break;
    }
}

static int noise_at(uint32_t age, uint8_t key)
{
    uint32_t x = age * UINT32_C(747796405) + key;
    x = ((x >> ((x >> 28) + 4u)) ^ x) * UINT32_C(277803737);
    return (int)((x ^ (x >> 22)) >> 16) - 32768;
}

static int wave_at(const int16_t *wave, uint32_t phase)
{
    unsigned index = phase >> 23, fraction = (phase >> 15) & 255u;
    return wave[index] + (wave[(index + 1u) % WAVE_SIZE] - wave[index]) * (int)fraction / 256;
}

/* Interpolate band-limited spectra in register and in note age. The sine
 * table remains the only oscillator source; no PCM sample is accessed. */
static int spectral_sample(const Voice *v, uint32_t phase, unsigned onset)
{
    int initial = wave_at(v->wave, phase), held = wave_at(v->body, phase);
    if (v->register_mix) {
        initial += (wave_at(v->upper_wave, phase) - initial) * v->register_mix / 256;
        held += (wave_at(v->upper_body, phase) - held) * v->register_mix / 256;
    }
    return held + (initial - held) * (int)onset / 256;
}

static int piano_wave(const int16_t *low, const int16_t *upper, uint32_t phase, unsigned mix)
{
    int value = wave_at(low, phase);
    if (mix) value += (wave_at(upper, phase) - value) * (int)mix / 256;
    return value;
}

static int piano_sample(const Voice *v, uint32_t phase, uint32_t age, uint32_t offset)
{
    int onset = (int)decaying_level(age, v->brightness_rate);
    unsigned r = v->register_mix;
    int body = piano_wave(v->body, v->upper_body, phase, r);
    int struck = body;
    if (onset) {
        int soft = piano_wave(v->wave, v->upper_wave, phase, r);
        int hard = piano_wave(v->hard_wave, v->upper_hard, phase, r);
        int hammer = soft + (hard - soft) * (int)v->hammer_mix / 256;
        struck += (hammer - body) * onset / 256;
    }
    /* A lightly mistuned unison string shares the held spectrum, including
     * the weak fundamental of a bass piano string. */
    int second = piano_wave(v->body, v->upper_body,
                            v->second_phase + offset * v->second_step, r);
    unsigned mix = v->program == 3u ? 52u : 21u;
    return struck + (second - struck) * (int)mix / 256;
}

static int bowed_sample(const JceMidiSynth *m, const Voice *v, const Channel *c,
                        uint32_t phase, uint32_t age, uint32_t offset)
{
    /* Fade vibrato in after the bow speaks. Derive the LFO from note age so
     * advancing without an output buffer gives identical subsequent PCM. */
    unsigned fade = age < 1024u ? 0 : (age < 5120u ? (age - 1024u) / 16u : 256u);
    unsigned depth = (12288u + mod_depth_at(c, offset) * 5u / 8u) * fade / 256u;
    uint32_t lfo_step = (uint32_t)((UINT64_C(1) << 32) * 21u / (4u * JCE_MIDI_RATE));
    int lfo = wave_at(m->sine, age * lfo_step);
    int amount = lfo * (int)depth / 32768;
    phase += (uint32_t)amount * v->vibrato_scale;

    /* The bow first excites the body, then the upper partials speak. */
    unsigned onset = age < 14400u ? 256u - age * 256u / 14400u : 0;
    int tone = spectral_sample(v, phase, onset);
    int soften = (127 - v->velocity) / 4;
    tone += (wave_at(m->sine, phase) - tone) * soften / 256;
    if (v->program == 44u) { /* Repeated bow strokes on the GM tremolo patch. */
        int pulse = 236 + (int)m->sine[(age * (2u * lfo_step)) >> 23] / 1639;
        tone = tone * pulse / 256;
    }
    return tone;
}

static int sample_at(const JceMidiSynth *m, const Voice *v, uint32_t phase, uint32_t age)
{
    uint32_t index = phase >> 23;
    if (!v->drum) {
        uint32_t frac = (phase >> 15) & 255u;
        int a = v->wave[index], b = v->wave[(index + 1) % WAVE_SIZE];
        int tone = a + (b - a) * (int)frac / 256;
        /* Keep the fundamental at soft velocities; hard strikes excite upper partials. */
        return (tone * (128 + v->velocity) + m->sine[index] * (127 - v->velocity)) / 255;
    }
    int body = m->sine[index];
    int noise = noise_at(age, v->key);
    switch (v->drum) {
    case KICK: return age < 96 ? (7 * body + noise) / 8 : body;
    case SNARE: return (noise * 3 + body) / 4;
    case TOM: return (7 * body + noise) / 8;
    case HAT: return (noise - noise_at(age - 1u, v->key)) / 2;
    case CYMBAL: return (noise * 3 + m->sine[(phase * 7u) >> 23]) / 4;
    case METAL: return (body + m->sine[(phase * 3u) >> 23] + noise / 3) * 3 / 7;
    default: return (body + noise) / 2;
    }
}

static void advance_voice(JceMidiSynth *m, Voice *v, JceMidiMixFrame *mix, uint32_t count)
{
    if (!v->active) return;
    uint32_t n = count;
    if (v->release && n > v->release) n = v->release;
    if (v->tail && n > v->tail) n = v->tail;
    if (v->drum && n > v->attack + v->decay - v->age) n = v->attack + v->decay - v->age;
    if (mix) {
        const Channel *c = &m->channels[v->channel];
        unsigned gain = 8192u * v->velocity * (v->velocity + 127u) / (254u * 127u);
        if (v->tone == PIANO)
            gain = 8192u * v->velocity * (v->velocity + 32u) / (159u * 127u);
        int target_l = (int)(gain * c->level[0] / 32767u);
        int target_r = (int)(gain * c->level[1] / 32767u);
        for (uint32_t j = 0; j < n; ++j) {
            uint32_t age = v->age + j;
            unsigned env = v->sustain;
            if (age < v->attack) env = 255u * age / v->attack;
            else if (v->tone == PIANO) {
                uint32_t held = age - v->attack;
                if (held > v->decay) held = v->decay + (held - v->decay) / 2u;
                env = decaying_level(held, v->amplitude_rate);
                if (env > 255u) env = 255u;
            } else if (age < v->attack + v->decay)
                env += (255u - v->sustain) * (v->attack + v->decay - age) / v->decay;
            if (v->release) env = env * (v->release - j) / v->release_length;
            if (v->tail) env = env * (v->tail - j) / STEAL_FADE;
            int gain_l = target_l, gain_r = target_r;
            if (j < c->slew) {
                gain_l = (int)(gain * channel_gain(c, 0, j) / 32767u);
                gain_r = (int)(gain * channel_gain(c, 1, j) / 32767u);
            }
            int left = gain_l * (int)env / 255, right = gain_r * (int)env / 255;
            uint32_t phase = v->phase + v->step * j;
            int sample;
            if (v->tone == PIANO) sample = piano_sample(v, phase, age, j);
            else if (v->tone == BOWED) sample = bowed_sample(m, v, c, phase, age, j);
            else sample = sample_at(m, v, phase, age);
            mix[j].left += sample * left / 32768;
            mix[j].right += sample * right / 32768;
        }
    }
    v->age += n;
    v->phase += v->step * n;
    v->second_phase += v->second_step * n;
    if (v->release) {
        v->release -= n;
        if (!v->release) v->active = false;
    }
    if (v->tail) {
        v->tail -= n;
        if (!v->tail) v->active = false;
    }
    if (v->drum && v->age == v->attack + v->decay) v->active = false;
}

void jce_midi_synth_mix(JceMidiSynth *m, JceMidiMixFrame *mix, uint32_t count)
{
    if (mix) memset(mix, 0, count * sizeof(*mix));
    for (unsigned i = 0; i < VOICES; ++i) {
        advance_voice(m, &m->voices[i], mix, count);
        advance_voice(m, &m->tails[i], mix, count);
    }
    for (unsigned ch = 0; ch < 16; ++ch) {
        Channel *c = &m->channels[ch];
        c->slew = c->slew > count ? c->slew - count : 0;
        c->mod_slew = c->mod_slew > count ? c->mod_slew - count : 0;
    }
}
