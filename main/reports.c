// SPDX-License-Identifier: MIT
#include "reports.h"
#include "ie.h"
#include <string.h>

enum { FIXED_LEN = 13, CANDIDATE_PREFERENCE = 3 };

static bool supported(const cedarmac_neighbor_t *n)
{
    if ((n->bssid[0] & 1) || !memcmp(n->bssid, (uint8_t[6]){0}, 6)) {
        return false;
    }
    switch (n->operating_class) {
    case 81: return n->channel >= 1 && n->channel <= 13;
    case 83: return n->channel >= 1 && n->channel <= 9;
    case 84: return n->channel >= 5 && n->channel <= 13;
    default: return false;
    }
}

static bool contains(const neighbor_list_t *list, const uint8_t bssid[6])
{
    for (unsigned i = 0; i < list->count; ++i) {
        if (!memcmp(list->entries[i].bssid, bssid, 6)) {
            return true;
        }
    }
    return false;
}

bool neighbors_set(neighbor_list_t *out, const cedarmac_neighbor_t *entries,
                   size_t count, const uint8_t own[6])
{
    if (count > CEDARMAC_MAX_NEIGHBORS || (count && !entries)) {
        return false;
    }
    neighbor_list_t list = {0};
    for (size_t i = 0; i < count; ++i) {
        const cedarmac_neighbor_t *n = &entries[i];
        if (!supported(n) || !memcmp(n->bssid, own, 6) || contains(&list, n->bssid)) {
            return false;
        }
        list.entries[list.count++] = *n;
    }
    *out = list;
    return true;
}

bool neighbors_read(neighbor_list_t *out, const uint8_t *data, size_t len)
{
    out->count = 0;
    ie_reader_t reader = {data, len};
    const uint8_t *ie;
    while ((ie = ie_next(&reader))) {
        if (ie[0] != NEIGHBOR_IE) {
            continue;
        }
        if (ie[1] < FIXED_LEN) {
            return false;
        }
        cedarmac_neighbor_t n = {.operating_class = ie[12], .channel = ie[13], .phy_type = ie[14]};
        memcpy(n.bssid, ie + 2, 6);
        for (unsigned i = 0; i < 4; ++i) {
            n.bssid_info |= (uint32_t)ie[8 + i] << (8 * i);
        }
        ie_reader_t tail = {ie + 2 + FIXED_LEN, ie[1] - FIXED_LEN};
        const uint8_t *field;
        while ((field = ie_next(&tail))) {
            if (field[0] == CANDIDATE_PREFERENCE) {
                if (n.has_preference || field[1] != 1) {
                    return false;
                }
                n.has_preference = true;
                n.preference = field[2];
            }
        }
        if (tail.left) {
            return false;
        }
        if (out->count < CEDARMAC_MAX_NEIGHBORS && supported(&n) && !contains(out, n.bssid)) {
            out->entries[out->count++] = n;
        }
    }
    return !reader.left;
}

size_t neighbors_write(const neighbor_list_t *neighbors, uint8_t *out)
{
    uint8_t *p = out;
    for (unsigned i = 0; i < neighbors->count; ++i) {
        const cedarmac_neighbor_t *n = &neighbors->entries[i];
        *p++ = NEIGHBOR_IE;
        *p++ = FIXED_LEN + (n->has_preference ? 3 : 0);
        memcpy(p, n->bssid, 6);
        p += 6;
        for (unsigned j = 0; j < 4; ++j) {
            *p++ = n->bssid_info >> (8 * j);
        }
        *p++ = n->operating_class;
        *p++ = n->channel;
        *p++ = n->phy_type;
        if (n->has_preference) {
            *p++ = CANDIDATE_PREFERENCE;
            *p++ = 1;
            *p++ = n->preference;
        }
    }
    return p - out;
}
