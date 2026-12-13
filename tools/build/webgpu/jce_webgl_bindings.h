#ifndef JCE_WEBGL_BINDINGS_H
#define JCE_WEBGL_BINDINGS_H

#include <stdint.h>

// WebGL 2 captures the index binding, attribute pointers and divisors in the
// VAO. The index offset and draw count are arguments to drawElements instead.
struct JceWebGlVertexKey {
    uint32_t program, vertex, layout, start, index, instance, stride;

    bool operator==(const JceWebGlVertexKey& other) const {
        return program == other.program && vertex == other.vertex &&
               layout == other.layout && start == other.start &&
               index == other.index && instance == other.instance &&
               stride == other.stride;
    }

    uint32_t bucket() const {
        uint32_t h = program;
        h = h * 16777619u ^ vertex;
        h = h * 16777619u ^ layout;
        h = h * 16777619u ^ start;
        h = h * 16777619u ^ index;
        h = h * 16777619u ^ instance;
        h = h * 16777619u ^ stride;
        return (h * 2654435769u) >> 26;
    }
};

struct JceWebGlBindings {
    struct Entry {
        JceWebGlVertexKey key;
        uint32_t id;
        uint32_t last;
        uint32_t offset; // mutable instance pointer, updated on a hit
    };
    Entry sets[64][4]{};
    uint32_t clock = 0;
    uint32_t samplers[32]{};
    uint32_t known = 0;

    // Emscripten grows its object-name table even when GL names are deleted.
    // Rotate only probationary slots. At capacity, use the ordinary path until
    // a referenced resource retires. Never churn VAOs on transient offsets.
    Entry* acquire(const JceWebGlVertexKey& key) {
        auto& set = sets[key.bucket()];
        Entry* victim = nullptr;
        ++clock;
        for (auto& slot : set) {
            if (slot.key == key) {
                slot.last = clock;
                return &slot;
            }
            if (!slot.id && (!victim || !slot.key.program ||
                (victim->key.program && clock - slot.last > clock - victim->last))) {
                victim = &slot;
            }
        }
        if (victim) *victim = {key, 0, clock, 0};
        return nullptr;
    }

    template<class Match, class Release>
    void retire(Match match, Release release) {
        for (auto& set : sets) {
            for (auto& slot : set) {
                if (slot.key.program && match(slot.key)) {
                    if (slot.id) release(slot.id);
                    slot = {};
                }
            }
        }
    }

    bool bindSampler(uint32_t stage, uint32_t id) {
        if (stage >= 32) return true;
        const uint32_t bit = 1u << stage;
        if ((known & bit) && samplers[stage] == id) return false;
        known |= bit;
        samplers[stage] = id;
        return true;
    }
};

#endif
