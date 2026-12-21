// SPDX-License-Identifier: MIT
#include "virtual_ap.h"
#include <string.h>

bool virtual_ap_local(const uint8_t *f, size_t len, uint32_t ip, uint32_t mask, bool incoming)
{
    if (!f || len < 34 || !ip || !mask || f[12] != 8) {
        return false;
    }
    bool arp = f[13] == 6;
    if (arp) {
        if (len < 42 || memcmp(f + 14, (const uint8_t[]){0, 1, 8, 0, 6, 4}, 6) ||
            memcmp(f + 6, f + 22, 6)) {
            return false;
        }
    } else if (f[13] || (f[14] >> 4) != 4 || (f[14] & 15) < 5 || 14u + 4u * (f[14] & 15) > len) {
        return false;
    }
    uint32_t src, dst;
    memcpy(&src, f + (arp ? 28 : 26), 4);
    memcpy(&dst, f + (arp ? 38 : 30), 4);
    // Do not let lwIP's weak-host IP matching or a forwarding build
    // deliver a packet to the other BSS, including its gateway address.
    if (incoming) {
        // DHCP requests and ARP probes can use 0.0.0.0 before a lease.
        if (src && (src == ip || ((src ^ ip) & mask))) {
            return false;
        }
    } else if (src != ip) {
        return false;
    }
    bool local = !((dst ^ ip) & mask);
    if (arp) {
        return local;
    }
    return dst == ip || dst == UINT32_MAX || dst == (ip | ~mask) ||
           (f[30] & 0xf0) == 0xe0 || (!incoming && local);
}
