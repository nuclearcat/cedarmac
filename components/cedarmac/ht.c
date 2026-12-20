// SPDX-License-Identifier: MIT
#include "ht.h"
#include "ie.h"

#include <stdbool.h>
#include <string.h>

enum { HT_CAP = 45, HT_OPERATION = 61, VENDOR = 221 };

static bool parse_edca(ht_link_t *link, const uint8_t *wmm)
{
    // ACI is the on-air index. The AP may order its four records arbitrarily.
    static const wmm_ac_t classes[] = {WMM_BEST_EFFORT, WMM_BACKGROUND, WMM_VIDEO, WMM_VOICE};
    unsigned seen = 0;
    for (unsigned i = 8; i < 24; i += 4) {
        wmm_ac_t ac = classes[(wmm[i] >> 5) & 3];
        seen |= 1u << ac;
        wmm_edca_t p = {wmm[i] & 15, wmm[i + 1] & 15, wmm[i + 1] >> 4};
        // Use only categories that don't need admission control and
        // whose complete contention window fits the 10-bit MAC field.
        if (!(wmm[i] & 0x10) && p.aifsn >= 2 && p.cw_min <= p.cw_max && p.cw_max <= 10) {
            link->edca[ac] = p;
        }
    }
    return seen == 15 && link->edca[WMM_BEST_EFFORT].aifsn;
}

ht_link_t ht_parse(const uint8_t *ies, size_t len, uint8_t channel)
{
    const ht_link_t legacy = {0};
    ht_link_t link = {0};
    bool wide = false;
    bool cap = false, operation = false, wmm = false;
    ie_reader_t reader = {ies, len};
    const uint8_t *ie;
    while ((ie = ie_next(&reader))) {
        const uint8_t *v = ie + 2;
        unsigned n = ie[1];
        if (ie[0] == HT_CAP) {
            if (cap || n != 26) {
                return legacy;
            }
            cap = true;
            link.mcs = v[3]; // AP receive MCS 0-7
            wide = v[0] & 2;
            link.short20 = v[0] & 0x20;
            link.short40 = v[0] & 0x40;
            link.ampdu_params = v[2] & 0x1f;
        } else if (ie[0] == HT_OPERATION) {
            if (operation || n != 22 || v[0] != channel) {
                return legacy;
            }
            // Basic MCS indices beyond 7 require capabilities we lack.
            for (unsigned i = 7; i < 16; ++i) {
                if (v[i]) {
                    return legacy;
                }
            }
            operation = true;
            // Require both the offset and permission to use 40 MHz.
            if ((v[1] & 7) == 5 && channel >= 1 && channel <= 9) {
                link.secondary = 1;
            } else if ((v[1] & 7) == 7 && channel >= 5 && channel <= 13) {
                link.secondary = 3;
            }
        } else if (ie[0] == VENDOR && n >= 5 && !memcmp(v, "\x00\x50\xf2\x02\x01", 5)) {
            if (wmm || n != 24 || v[5] != 1 || !parse_edca(&link, v)) {
                return legacy;
            }
            wmm = true;
            link.uapsd = (v[6] & WMM_AP_UAPSD) ? WMM_UAPSD_ALL : 0;
        }
    }
    if (!wide) {
        link.secondary = 0;
    }
    return !reader.left && cap && operation && wmm && link.mcs ? link : legacy;
}

uint8_t ht_secondary(uint8_t primary, uint16_t channels)
{
    if (!primary || primary > 13 || !(channels & (1u << primary))) {
        return 0;
    }
    bool above = primary <= 9 && (channels & (1u << (primary + 4)));
    bool below = primary >= 5 && (channels & (1u << (primary - 4)));
    if (above && (!below || primary <= 7)) {
        return 1;
    }
    return below ? 3 : 0;
}

uint8_t ht_center(uint8_t primary, uint8_t secondary)
{
    return secondary == 1 ? primary + 2 : secondary == 3 ? primary - 2 : primary;
}

uint8_t ht_phy_mode(uint8_t secondary)
{
    // PHY codes used by ESP32 chm_set_current_channel. The PHY takes
    // the center channel, not the primary reported in the beacon.
    return secondary == 1 ? 2 : secondary == 3 ? 3 : 0;
}

static void capabilities(uint8_t out[HT_CAP_LEN], const ht_link_t *link)
{
    // Mixed format, SM power save disabled. Minimum A-MPDU
    // limit (8191 bytes), 16 us spacing. ADDBA is negotiated separately.
    static const uint8_t request[HT_CAP_LEN] = {
        HT_CAP, 26, 0x0c, 0, 7 << 2, 0xff, // one RX stream, MCS 0-7
        [2 + 3 + 12] = 1, // TX MCS set defined, same as RX
    };
    memcpy(out, request, sizeof(request));
    if (link->short20) {
        out[2] |= 0x20;
    }
    if (link->secondary) {
        out[2] |= 2;
        if (link->short40) {
            out[2] |= 0x40;
        }
    }
}

size_t ht_request(uint8_t out[HT_REQUEST_LEN], const ht_link_t *link)
{
    static const uint8_t info[] = {VENDOR, 7, 0, 0x50, 0xf2, 2, 0, 1, 0};
    capabilities(out, link);
    memcpy(out + HT_CAP_LEN, info, sizeof(info));
    if (link->uapsd) {
        out[HT_REQUEST_LEN - 1] = WMM_SP_TWO | link->uapsd;
    }
    return HT_REQUEST_LEN;
}

size_t ht_bss(uint8_t out[HT_BSS_LEN], uint8_t channel, uint8_t secondary, bool mixed, bool narrow)
{
    capabilities(out, &(ht_link_t){.short20 = true, .short40 = true, .secondary = secondary});
    // Non-Greenfield Present and MCS 0 as the basic MCS. Use protection
    // mode 3 with legacy stations or mode 2 with HT20-only stations.
    uint8_t protection = mixed ? 3 : secondary && narrow ? 2 : 0;
    uint8_t offset = secondary ? 4 | secondary : 0;
    uint8_t operation[24] = {HT_OPERATION, 22, channel, offset, 4 | protection, [8] = 1};
    memcpy(out + HT_CAP_LEN, operation, sizeof(operation));
    return HT_BSS_LEN;
}
