/* One run-key authority for the static-model colour batch. Receiving draws
 * retain the old uint16 LOD key; bit 16 separates receive-off draws. */
#ifndef JCE_SR_MODEL_RECEIVE_H
#define JCE_SR_MODEL_RECEIVE_H

#include <stdbool.h>
#include <stdint.h>

static inline uint32_t jce_sr_model_receive_key(uint16_t lod, bool disabled)
{
    return (uint32_t)lod | (disabled ? UINT32_C(1) << 16 : 0u);
}

#endif
