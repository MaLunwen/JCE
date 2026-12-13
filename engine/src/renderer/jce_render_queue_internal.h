#ifndef JCE_RENDER_QUEUE_INTERNAL_H
#define JCE_RENDER_QUEUE_INTERNAL_H

#include <jce/renderer/jce_render_queue.h>

typedef struct {
    float depth;
    int16_t priority;
} JceRqTransparentKey;

static inline int jce_rq_compare_transparent(JceRqTransparentKey a, JceRqTransparentKey b)
{
    if (a.priority != b.priority) return a.priority < b.priority ? -1 : 1;
    if (a.depth > b.depth) return -1;
    if (a.depth < b.depth) return 1;
    return 0;
}

typedef JceRqTransparentKey (*JceRqTransparentKeyFn)(void *user, uint32_t index);
typedef void (*JceRqTransparentDrawFn)(void *user, uint32_t index);

/* Merge a sorted external draw list with the no-batch transparent queue. */
void jce_rq_flush_interleaved(JceRenderQueue *rq, const JceRenderer *renderer,
    uint32_t external_count, JceRqTransparentKeyFn key_at,
    JceRqTransparentDrawFn draw_at, void *user);

#endif
