/*
 * jce_h264_resync.h - private, portable AVCC random-access detection.
 *
 * A decoder which has lost its SPS/PPS (dsNoParamSets) cannot safely decode
 * prediction pictures without the reference-picture chain. Re-seed at an IDR
 * instead of repeatedly submitting each damaged inter picture.
 *
 * No dependency on OpenH264, renderer, or platform SDK. C99.
 */
#ifndef JCE_H264_RESYNC_H
#define JCE_H264_RESYNC_H

#include <stdbool.h>
#include <stdint.h>

/* Accept only fully well-formed AVCC access units. An IDR NAL (type 5)
 * may follow AUD/SEI/SPS/PPS within the same sample. */
static inline bool jce_h264_avcc_sample_contains_idr(const void *sample,
                                                       uint32_t bytes,
                                                       uint8_t nal_length_size)
{
    const uint8_t *src = (const uint8_t *)sample;
    uint32_t pos = 0u;
    bool has_idr = false;
    if (!src || bytes == 0u ||
        (nal_length_size != 1u && nal_length_size != 2u && nal_length_size != 4u))
        return false;
    while (pos < bytes) {
        uint32_t n = 0u;
        if (bytes - pos < (uint32_t)nal_length_size) return false;
        for (uint8_t i = 0u; i < nal_length_size; ++i)
            n = (n << 8) | src[pos + i];
        pos += nal_length_size;
        if (n == 0u || n > bytes - pos) return false;
        if ((src[pos] & 0x1fu) == 5u) has_idr = true;
        pos += n;
    }
    return has_idr;
}

#endif /* JCE_H264_RESYNC_H */
