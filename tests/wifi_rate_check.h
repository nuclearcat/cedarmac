// SPDX-License-Identifier: MIT
#pragma once

#include "../components/cedarmac/ie.h"
#include "esp_wifi.h"
#include <stdbool.h>
#include <string.h>

typedef struct {
    unsigned kind;
    bool legacy, ofdm;
} test_rates_t;

// Only accept management frames containing our peer's test marker.
// Return rate flags without retaining any addresses or network data.
static inline bool test_rates(const uint8_t *f, size_t n, uint8_t other, test_rates_t *out)
{
    if (n < 24 || (f[1] & 0xc7) || (f[22] & 15)) {
        return false;
    }
    unsigned kind, start;
    switch (f[0]) {
    case 0x80: kind = WIFI_VND_IE_TYPE_BEACON; start = 36; break;
    case 0x40: kind = WIFI_VND_IE_TYPE_PROBE_REQ; start = 24; break;
    case 0x50: kind = WIFI_VND_IE_TYPE_PROBE_RESP; start = 36; break;
    case 0x00: kind = WIFI_VND_IE_TYPE_ASSOC_REQ; start = 28; break;
    case 0x10: kind = WIFI_VND_IE_TYPE_ASSOC_RESP; start = 30; break;
    default: return false;
    }
    if (n < start) {
        return false;
    }
    const uint8_t marker[] = {221, 8, 2, 0, 1, 0x40, 0xce, other, kind, 0};
    ie_reader_t tags = {f + start, n - start};
    const uint8_t *tag;
    bool ours = false;
    *out = (test_rates_t){.kind = kind};
    while ((tag = ie_next(&tags))) {
        if (tag[0] == 1 || tag[0] == 50) {
            if (!tag[1] || (tag[0] == 1 && tag[1] > 8)) {
                return false;
            }
            for (unsigned i = 0; i < tag[1]; ++i) {
                switch (tag[i + 2] & 127) {
                case 2: case 4: case 11: case 22:
                    out->legacy = true;
                    break;
                case 12: case 18: case 24: case 36: case 48: case 72: case 96: case 108:
                    out->ofdm = true;
                    break;
                }
            }
        } else if (tag[1] == 8 && !memcmp(tag, marker, sizeof(marker))) {
            ours = true;
        }
    }
    return ours && !tags.left;
}
