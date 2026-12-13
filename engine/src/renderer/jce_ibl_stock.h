/* Canonical little-endian baked stock payload, linked into the renderer. */
#ifndef JCE_IBL_STOCK_H
#define JCE_IBL_STOCK_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
extern const unsigned char jce_ibl_stock_256[];
extern const size_t jce_ibl_stock_256_size;
static uint16_t jce_ibl_stock_half(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static bool jce_ibl_stock_decode(uint32_t size, uint16_t *out, size_t bytes,
                                  const unsigned char *stock, size_t stock_bytes)
{
    if (size != 256u || !out || !stock || bytes != 256u * 256u * 8u)
        return false;
    if (stock_bytes == bytes) {
        /* Builds without a host Python interpreter embed the original bake. */
        for (size_t i = 0; i < bytes / 2; ++i)
            out[i] = jce_ibl_stock_half(stock + i * 2);
        return true;
    }
    if (stock_bytes != 4u + bytes / 2u ||
        stock[0] != 'J' || stock[1] != 'R' || stock[2] != 'G' || stock[3] != '1')
        return false;
    stock += 4;
    for (size_t i = 0; i < (size_t)size * size; ++i) {
        out[i * 4]     = jce_ibl_stock_half(stock + i * 4);
        out[i * 4 + 1] = jce_ibl_stock_half(stock + i * 4 + 2);
        out[i * 4 + 2] = 0;       /* half(0) */
        out[i * 4 + 3] = 0x3c00;  /* half(1) */
    }
    return true;
}
#endif
