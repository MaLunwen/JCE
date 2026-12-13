/* Provenance of the applied render-pipeline shadow overrides. */
#ifndef JCE_RENDER_PIPELINE_INTERNAL_H
#define JCE_RENDER_PIPELINE_INTERNAL_H

#include <stdint.h>

enum {
    JCE_RP_FORCED_SHADOW_RESOLUTION = 1u << 0,
    JCE_RP_FORCED_SHADOW_CASCADES   = 1u << 1,
    JCE_RP_FORCED_SHADOW_FILTER     = 1u << 2,
};

uint8_t jce_render_pipeline_forced_shadow_knobs(void);

#endif /* JCE_RENDER_PIPELINE_INTERNAL_H */
