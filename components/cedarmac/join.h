// SPDX-License-Identifier: MIT
#pragma once

#include "station.h"

// Pointers borrow data from the beacon or probe response until the caller returns.
typedef struct {
    const uint8_t *peer, *name;
    personal_ies_t security;
    uint16_t rates, basic, interval;
    bool privacy, primary_known, radio_measurement, neighbors, btm;
#ifdef CONFIG_CEDARMAC_MBO
    mbo_offer_t mbo;
#endif
    ht_link_t ht;
    sta_tim_t tim;
} join_offer_t;

typedef struct {
    uint16_t status, aid;
    const uint8_t *ies;
    size_t ies_len;
    ht_link_t ht;
} join_reply_t;

// Parse complete management frames excluding FCS. Neither function changes
// the station or the supplicant. Use the result only after a true return.
bool join_offer(const station_t *s, const uint8_t *f, size_t len, join_offer_t *out);
// Read a beacon or directed response without applying a join profile.
// The name includes the element ID and length like the security elements.
bool join_announcement(const station_t *s, const uint8_t *f, size_t len, join_offer_t *out);
// An alternative AP must reveal the full SSID, including on a hidden network.
bool join_alternative(const station_t *s, const uint8_t *f, size_t len,
                      uint8_t channel, join_offer_t *out);
unsigned join_rank(const station_t *s, const join_offer_t *ap);
static inline bool join_compatible(const station_t *s, const join_offer_t *ap)
{
    return join_rank(s, ap) != 0;
}
bool join_probe(const station_t *s, uint8_t channel);
bool join_probe_name(const station_t *s, uint8_t channel, const uint8_t *name, size_t len);
bool join_reply(const station_t *s, const uint8_t *f, size_t len, join_reply_t *out);
