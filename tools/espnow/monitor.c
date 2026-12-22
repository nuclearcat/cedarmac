// SPDX-License-Identifier: MIT
#include "monitor.h"
#include <string.h>

size_t monitor_encode(const monitor_t *link, uint8_t out[MONITOR_TX], uint32_t random,
                      const uint8_t *data, size_t len)
{
    // Radiotap RATE (units of 500 kb/s) and DATA_RETRIES. mac80211
    // supplies the sequence number, the radio supplies the FCS.
    static const uint8_t rt[] = {0, 0, 10, 0, 4, 0, 2, 0, 2, 3};
    _Static_assert(sizeof(rt) + NOW_FRAME == MONITOR_TX, "radiotap size");
    memcpy(out, rt, sizeof(rt));
    size_t n = now_encode(out + sizeof(rt), NOW_FRAME, link->local, link->peer,
                          now_oui, random, data, len);
    return n ? n + sizeof(rt) : 0;
}

// Radiotap's optional Flags byte follows all present words and the
// naturally aligned TSFT (if present). Offsets are relative to byte zero.
static size_t radiotap(const uint8_t *p, size_t len, bool *fcs)
{
    if (len < 8 || p[0] != 0) {
        return 0;
    }
    size_t end = p[2] | (p[3] << 8);
    if (end < 8 || end > len) {
        return 0;
    }
    size_t pos = 8;
    while (p[pos - 1] & 0x80) {
        pos += 4;
        if (pos > end) {
            return 0;
        }
    }
    if (p[4] & 1) {
        pos = ((pos + 7) & ~(size_t)7) + 8;
    }
    bool flags = p[4] & 2;
    if (pos > end || (flags && (pos == end || (p[pos] & 0x40)))) {
        return 0;
    }
    *fcs = flags && (p[pos] & 0x10);
    return end;
}

bool monitor_receive(monitor_t *link, const uint8_t *packet, size_t len, now_message_t *msg)
{
    bool fcs;
    size_t skip = radiotap(packet, len, &fcs);
    if (!skip || (fcs && len - skip < 4)) {
        return false;
    }
    len -= skip + (fcs ? 4 : 0);
    const uint8_t *f = packet + skip;
    if (!now_header(f, len) || (f[1] & 0x40) ||
        memcmp(f + 4, link->local, 6) || memcmp(f + 10, link->peer, 6) ||
        !now_decode(f + NOW_HEADER, len - NOW_HEADER, now_oui, msg)) {
        return false;
    }
    for (unsigned i = 0; i < link->used; ++i) {
        if (link->recent[i] == msg->random) {
            return false;
        }
    }
    link->recent[link->next++] = msg->random;
    if (link->next > link->used) {
        link->used = link->next;
    }
    if (link->next == sizeof(link->recent) / sizeof(link->recent[0])) {
        link->next = 0;
    }
    return true;
}
