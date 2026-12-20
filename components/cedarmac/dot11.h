// SPDX-License-Identifier: MIT
#pragma once

#include <string.h>
#include "station.h"

// Three-address management and data headers on an infrastructure link.
// All frame access uses bytes, including when the input has no word alignment.
enum {
    HEADER = 24, QOS_HEADER = 26, RA = 4, TA = 10, ADDR3 = 16, SEQUENCE = 22,
    FC_ASSOC_REQ = 0x00, FC_ASSOC_RESP = 0x10, FC_REASSOC_REQ = 0x20, FC_REASSOC_RESP = 0x30,
    FC_PROBE_REQ = 0x40, FC_PROBE_RESP = 0x50,
    FC_BEACON = 0x80, FC_DISASSOC = 0xa0,
    FC_AUTH = 0xb0, FC_DEAUTH = 0xc0, FC_ACTION = 0xd0, FC_BAR = 0x84,
    FC_DATA = 0x08, FC_NULL = 0x48, FC_QOS_DATA = 0x88, FC_QOS_NULL = 0xc8,
    TO_DS = 1, FROM_DS = 2, MORE_FRAG = 4, RETRY = 8, POWER_MGMT = 16,
    MORE_DATA = 32, PROTECTED = 64, ORDER = 128,
};

static inline uint16_t le16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static inline void put16(uint8_t *p, uint16_t value)
{
    p[0] = value;
    p[1] = value >> 8;
}

static inline bool same(const uint8_t *a, const uint8_t *b)
{
    return !memcmp(a, b, 6);
}

static inline bool is_broadcast(const uint8_t *a)
{
    return same(a, (const uint8_t[6]){255, 255, 255, 255, 255, 255});
}

// Write a management or data header. Returns the address of its body.
uint8_t *dot11_start(const station_t *sta, uint8_t *out, uint8_t type, uint8_t flags,
                     const uint8_t address3[6]);
size_t dot11_end(uint8_t *out, uint8_t *end);
bool dot11_submit_action(station_t *sta, const uint8_t *frame, size_t len);
bool dot11_eapol(void *ctx, const uint8_t *payload, size_t len);
typedef struct {
    const uint8_t *dest, *src, *llc;
    size_t len;
} dot11_msdu_t;

// Copy a validated MSDU into an independently owned Ethernet packet.
sta_ethernet_t dot11_ethernet(const dot11_msdu_t *m);
// Validate all addresses and subframes before delivering any. The sink
// must have no side effects when commit is false. An AP pins the source.
typedef bool (*dot11_msdu_sink_t)(void *ctx, const dot11_msdu_t *m, bool commit);
bool dot11_amsdu(const uint8_t *source, const uint8_t *body, size_t len,
                 dot11_msdu_sink_t sink, void *ctx);

#ifdef CONFIG_CEDARMAC_FRAGMENT
bool dot11_fragment(fragment_rx_t **slot, const uint8_t *f, const dot11_msdu_t *part,
                    uint32_t epoch, int64_t now, dot11_msdu_sink_t sink, void *ctx);
#endif

// Length excludes FCS. A STA_CONNECTED result means the caller can open
// the controlled port. The station task owns that state transition.
sta_event_t dot11_data(station_t *sta, const uint8_t *frame, size_t len, int64_t now,
                       size_t stripped);
