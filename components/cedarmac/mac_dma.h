// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// The radio's first descriptor word has two 12-bit byte counts. Keep its
// representation independent of compiler bitfield layout and pointer width.
#define DMA_CAPACITY_MASK 0xfffu
#define DMA_MEMBER_START (1u << 29)
#define DMA_END          (1u << 30)
#define DMA_OWNED        (1u << 31)

typedef struct mac_desc {
    volatile uint32_t control;
    uint8_t *buffer;
    struct mac_desc *next;
} mac_desc_t;

#ifdef ESP_PLATFORM
_Static_assert(sizeof(mac_desc_t) == 12, "ESP32 DMA requires three 32-bit words");
#endif

static inline uint32_t dma_counts(unsigned capacity, unsigned length)
{
    return capacity | (length << 12);
}

static inline bool dma_idle(const mac_desc_t *desc)
{
    return (desc->control & (DMA_END | DMA_OWNED)) == DMA_OWNED;
}
