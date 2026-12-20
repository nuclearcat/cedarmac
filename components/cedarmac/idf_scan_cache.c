// SPDX-License-Identifier: MIT
#include "idf_scan.h"
#include "dot11.h"
#include <stdlib.h>
#include <string.h>

enum { SLOTS = CONFIG_CEDARMAC_SCAN_CACHE_ENTRIES };
_Static_assert(SLOTS > 0 && SLOTS <= (int)IDF_SCAN_LIMIT, "invalid scan cache size");

static const wifi_ap_record_t *ranked(const idf_scan_t *scan, const uint8_t *peer)
{
    for (unsigned i = 0; i < scan->count && i < SLOTS; ++i) {
        if (!memcmp(scan->list[i].bssid, peer, 6)) {
            return &scan->list[i];
        }
    }
    return NULL;
}

static void drop(idf_seen_t **slot)
{
    free(*slot);
    *slot = NULL;
}

// Called after ranking the public record. An AP below the cut can move
// into the retained set on a stronger sample. Identify it by address,
// since the public records are sorted and may later be consumed.
void idf_scan_remember(idf_scan_t *scan, const wifi_ap_record_t *r, const uint8_t *f,
                       size_t n, int64_t now)
{
    const wifi_ap_record_t *shown = ranked(scan, r->bssid);
    idf_seen_t **slot = NULL;
    for (unsigned i = 0; i < SLOTS; ++i) {
        idf_seen_t **entry = &scan->recent[i];
        if (*entry && !memcmp((*entry)->frame + TA, r->bssid, 6)) {
            slot = entry;
            break;
        }
    }
    if (!shown) {
        if (slot) {
            drop(slot);
        }
        return;
    }
    if (!slot) {
        // An entry can be displaced even if other slots are empty,
        // for example when one of the top results has no visible name.
        for (unsigned i = 0; i < SLOTS; ++i) {
            idf_seen_t **entry = &scan->recent[i];
            if (*entry && !ranked(scan, (*entry)->frame + TA)) {
                drop(entry);
            }
            if (!*entry) {
                slot = entry;
            }
        }
    }
    if (!slot) {
        return;
    }
    // A weaker conflicting announcement must not leave the old frame
    // usable just because the public list retains the strongest sample.
    if (shown->primary != r->primary || shown->authmode != r->authmode ||
        shown->pairwise_cipher != r->pairwise_cipher || shown->group_cipher != r->group_cipher ||
        (r->ssid[0] && memcmp(shown->ssid, r->ssid, sizeof(r->ssid)))) {
        drop(slot);
        return;
    }
    if (!r->ssid[0]) {
        return; // A hidden beacon cannot refresh the age of a named response.
    }
    if (n < HEADER + 12 || n > IDF_SCAN_FRAME_MAX || (f[SEQUENCE] & 15)) {
        drop(slot);
        return;
    }
    if (!*slot || (*slot)->length < n) {
        drop(slot);
        *slot = malloc(sizeof(**slot) + n);
        if (!*slot) {
            return; // An ordinary scan remains useful under memory pressure.
        }
    }
    idf_seen_t *saved = *slot;
    saved->received_us = now;
    saved->channel = r->primary;
    saved->rssi = r->rssi;
    saved->length = n;
    saved->directed = scan->plan.ssid[0] != 0;
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    saved->directed |= idf_scan_probe_bit(&scan->plan, r->ssid) > 1;
#endif
    memcpy(saved->frame, f, n);
}

const idf_seen_t *idf_scan_find(const idf_scan_t *scan, const uint8_t bssid[6],
                                unsigned max_age_ms, int64_t now)
{
    for (unsigned i = 0; i < SLOTS; ++i) {
        const idf_seen_t *entry = scan->recent[i];
        if (entry && !memcmp(entry->frame + TA, bssid, 6) && now >= entry->received_us &&
            now - entry->received_us <= max_age_ms * 1000LL) {
            return entry;
        }
    }
    return NULL;
}

void idf_scan_expire(idf_scan_t *scan, int64_t now)
{
    for (unsigned i = 0; i < SLOTS; ++i) {
        idf_seen_t *entry = scan->recent[i];
        if (entry && now - entry->received_us > IDF_SCAN_MAX_AGE_MS * 1000LL) {
            drop(&scan->recent[i]);
        }
    }
}

void idf_scan_forget(idf_scan_t *scan)
{
    for (unsigned i = 0; i < SLOTS; ++i) {
        drop(&scan->recent[i]);
    }
}
