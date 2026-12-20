// SPDX-License-Identifier: MIT
#include "candidates.h"
#include <string.h>

static void remove_at(sta_candidates_t *set, unsigned i)
{
    --set->count;
    memmove(set->list + i, set->list + i + 1, (set->count - i) * sizeof(set->list[0]));
}

static bool precedes(const sta_candidate_t *ap, int8_t rssi, uint8_t rank)
{
    return ap->rank != rank ? ap->rank > rank : ap->rssi >= rssi;
}

void sta_rank_offer(sta_candidates_t *set, const uint8_t bssid[6], uint8_t channel,
                    int8_t rssi, uint8_t rank)
{
    if (set->confirming) {
        return;
    }
    for (unsigned i = 0; i < set->count; ++i) {
        if (!memcmp(set->list[i].bssid, bssid, 6)) {
            if (precedes(&set->list[i], rssi, rank)) {
                return;
            }
            remove_at(set, i);
            break;
        }
    }
    // Preserve discovery order for ties, including the preferred channel.
    unsigned pos = 0;
    while (pos < set->count && precedes(&set->list[pos], rssi, rank)) {
        ++pos;
    }
    if (pos == STA_MAX_CANDIDATES) {
        return;
    }
    if (set->count < STA_MAX_CANDIDATES) {
        ++set->count;
    }
    memmove(set->list + pos + 1, set->list + pos, (set->count - pos - 1) * sizeof(set->list[0]));
    set->list[pos] = (sta_candidate_t){.channel = channel, .rssi = rssi, .rank = rank};
    memcpy(set->list[pos].bssid, bssid, 6);
}

uint8_t sta_next_candidate(sta_candidates_t *set)
{
    if (set->confirming && set->count) {
        remove_at(set, 0);
    }
    set->confirming = set->count != 0;
    return set->count ? set->list[0].channel : 0;
}
