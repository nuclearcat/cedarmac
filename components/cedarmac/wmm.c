// SPDX-License-Identifier: MIT
#include "wmm.h"
#include "tx_control.h"
#include <string.h>

// ERP contention values. TXOP limits are in 32 us units. The AP sends
// one MPDU per channel access even when it permits a longer client TXOP.
static const struct {
    uint8_t aci, aifsn, min, max, txop;
} params[] = {
    [WMM_BACKGROUND]  = {1, 7, 4, 10,  0},
    [WMM_BEST_EFFORT] = {0, 3, 4, 10,  0},
    [WMM_VIDEO]       = {2, 2, 3,  4, 94},
    [WMM_VOICE]       = {3, 2, 2,  3, 47},
};

size_t wmm_parameters(uint8_t out[WMM_PARAM_LEN], bool uapsd)
{
    // Parameter set 0, version 1. No admission control.
    static const uint8_t prefix[] = {221, 24, 0, 0x50, 0xf2, 2, 1, 1, 0, 0};
    memcpy(out, prefix, sizeof(prefix));
    out[8] = uapsd ? WMM_AP_UAPSD : 0;
    for (unsigned ac = 0; ac < 4; ++ac) {
        unsigned index = params[ac].aci;
        uint8_t *p = out + sizeof(prefix) + 4 * index;
        p[0] = (index << 5) | params[ac].aifsn;
        p[1] = (params[ac].max << 4) | params[ac].min;
        p[2] = params[ac].txop;
        p[3] = 0;
    }
    return WMM_PARAM_LEN;
}

uint8_t wmm_tid(const uint8_t *eth, size_t len)
{
    if (len < 14) {
        return 0;
    }
    unsigned type = (eth[12] << 8) | eth[13];
    if ((type == 0x8100 || type == 0x88a8) && len >= 18) {
        return eth[14] >> 5; // IEEE 802.1Q priority code point
    }
    if (type == 0x0800 && len >= 34 && (eth[14] >> 4) == 4 &&
        (eth[14] & 15) >= 5 && 4u * (eth[14] & 15) <= len - 14) {
        return eth[15] >> 5;
    }
    if (type == 0x86dd && len >= 54 && (eth[14] >> 4) == 6) {
        return (eth[14] >> 1) & 7;
    }
    return 0;
}

wmm_ac_t wmm_class(uint8_t tid)
{
    static const wmm_ac_t classes[8] = {
        WMM_BEST_EFFORT, WMM_BACKGROUND, WMM_BACKGROUND, WMM_BEST_EFFORT,
        WMM_VIDEO, WMM_VIDEO, WMM_VOICE, WMM_VOICE,
    };
    return tid < 8 ? classes[tid] : WMM_BEST_EFFORT;
}

uint8_t wmm_uapsd_bit(uint8_t tid)
{
    static const uint8_t bits[] = {WMM_UAPSD_BK, WMM_UAPSD_BE, WMM_UAPSD_VI, WMM_UAPSD_VO};
    return tid < 8 ? bits[wmm_class(tid)] : 0;
}

uint8_t wmm_trigger_tid(uint8_t mask)
{
    return mask & WMM_UAPSD_VO ? 6 : mask & WMM_UAPSD_VI ? 5 : mask & WMM_UAPSD_BE ? 0 : 1;
}

uint8_t wmm_uplink(const wmm_edca_t *edca, const uint8_t *ethernet, size_t len)
{
    uint8_t tid = wmm_tid(ethernet, len);
    return edca && edca[wmm_class(tid)].aifsn ? tid : 0;
}

uint32_t wmm_access(uint8_t tid, unsigned attempt, uint32_t random)
{
    wmm_ac_t ac = wmm_class(tid);
    return tx_contention(params[ac].aifsn, params[ac].min, params[ac].max, attempt, random);
}
