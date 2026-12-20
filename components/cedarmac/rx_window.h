// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

// Slots are addressed by the low bits of the 12-bit sequence number.
#if defined(CONFIG_CEDARMAC_RX_BA_32)
enum { RX_WINDOW = 32 };
#elif defined(CONFIG_CEDARMAC_RX_BA_16)
enum { RX_WINDOW = 16 };
#else
enum { RX_WINDOW = 8 };
#endif

// On a busy channel the AP can retry a missing MPDU more than 30 ms
// after its successors arrived. Advancing early also commits their CCMP
// packet numbers, so a late retry can no longer be delivered.
enum { RX_GAP_MS = 100 };

typedef struct {
    uint8_t mcs, interfaces;
    int8_t rssi;
    bool ht, wide, short_gi, aggregate;
    uint8_t legacy_rate;
} rx_phy_t;

typedef struct {
    const uint8_t *bytes;
    uint32_t epoch;
    uint16_t len;
    uint8_t stripped;
    rx_phy_t phy;
} rx_mpdu_t;

typedef bool (*rx_release_t)(void *ctx, const rx_mpdu_t *frame, int64_t now);

typedef struct {
    uint16_t head;
    uint8_t size, queued;
    struct {
        rx_mpdu_t frame;
        int64_t time;
    } slots[RX_WINDOW];
    rx_release_t release;
    void *ctx;
    unsigned delayed, duplicate, skipped, no_memory;
    // The remainder of skipped comes from the far edge of a full window.
    unsigned skipped_bar, skipped_timeout;
} rx_window_t;

// Start only on a zeroed or cleared window. A zero size denotes no session.
void rx_window_start(rx_window_t *w, uint16_t start, unsigned size, rx_release_t release, void *ctx);
void rx_window_clear(rx_window_t *w);
// MPDUs must have passed integrity checks first. The caller always retains
// ownership of the input. Only out-of-order frames need to be copied.
bool rx_window_push(rx_window_t *w, uint16_t seq, const rx_mpdu_t *frame, int64_t now);
void rx_window_bar(rx_window_t *w, uint16_t start, int64_t now);
void rx_window_poll(rx_window_t *w, int64_t now);
