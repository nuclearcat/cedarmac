// SPDX-License-Identifier: MIT
#include "mbo.h"
#include "ie.h"
#include <string.h>

enum {
    VENDOR = 221, MBO_TYPE = 22, CLASS_24_GHZ = 81, WNM = 10,
    AP_CAPABILITY = 1, NON_PREFERRED = 2, CELLULAR = 3, DISALLOWED = 4,
    CELL_PREFERENCE = 5, TRANSITION_REASON = 6, REJECT_REASON = 7, RETRY_DELAY = 8,
    NO_CELLULAR = 3,
};

bool mbo_add(cedarmac_mbo_channels_t *c, unsigned op, unsigned ch, unsigned pref, unsigned reason)
{
    if (op != CLASS_24_GHZ || ch < 1 || ch > MBO_CHANNEL_MAX || (c->reported & (1u << ch)) ||
        (pref != 0 && pref != 1 && pref != 255) || reason > 3) {
        return false;
    }
    c->reported |= 1u << ch;
    c->preference[ch] = pref;
    c->reason[ch] = reason;
    return true;
}

static bool vendor(const uint8_t *ie, uint8_t type)
{
    return ie[0] == VENDOR && ie[1] >= 4 && !memcmp(ie + 2, "\x50\x6f\x9a", 3) && ie[5] == type;
}

bool mbo_ie(const uint8_t *ie)
{
    return vendor(ie, MBO_TYPE);
}

bool mbo_offer(mbo_offer_t *out, const uint8_t *ie)
{
    if (!mbo_ie(ie)) {
        return false;
    }
    mbo_offer_t o = {0};
    ie_reader_t r = {ie + 6, ie[1] - 4u};
    const uint8_t *a;
    unsigned seen = 0;
    while ((a = ie_next(&r))) {
        if (!a[0] || a[0] > RETRY_DELAY || a[0] == NON_PREFERRED) {
            continue;
        }
        unsigned bit = 1u << a[0];
        if ((seen & bit) || a[1] != (a[0] == RETRY_DELAY ? 2 : 1)) {
            return false;
        }
        seen |= bit;
        if (a[0] == AP_CAPABILITY) {
            o.present = true;
        } else if (a[0] == DISALLOWED) {
            o.disallowed = true;
        } else if (a[0] == RETRY_DELAY) {
            o.retry = true;
            o.delay = a[2] | (a[3] << 8);
        }
    }
    if (r.left) {
        return false;
    }
    *out = o;
    return true;
}

static uint8_t *header(uint8_t *p, uint8_t type)
{
    memcpy(p, (uint8_t[]){VENDOR, 4, 0x50, 0x6f, 0x9a, type}, 6);
    return p + 6;
}

static size_t finish(uint8_t *out, uint8_t *end)
{
    out[1] = end - out - 2;
    return end - out;
}

size_t mbo_ap(uint8_t *out, cedarmac_mbo_policy_t policy)
{
    if (policy == CEDARMAC_MBO_DISABLED) {
        return 0;
    }
    uint8_t *p = header(out, MBO_TYPE);
    *p++ = AP_CAPABILITY;
    *p++ = 1;
    *p++ = 0; // No cellular steering
    if (policy != CEDARMAC_MBO_ACCEPT) {
        *p++ = DISALLOWED;
        *p++ = 1;
        *p++ = policy - CEDARMAC_MBO_ACCEPT;
    }
    return finish(out, p);
}

// Association attributes and WNM subelements carry the same body.
// Group all channels with identical preference and reason together.
static uint8_t *preferences(uint8_t *p, const cedarmac_mbo_channels_t *c, bool notification)
{
    unsigned left = c->reported & 0x3ffe;
    do {
        if (notification) {
            p = header(p, NON_PREFERRED);
        } else {
            *p++ = NON_PREFERRED;
            *p++ = 0;
        }
        if (!left) {
            break; // An empty attribute explicitly clears the list.
        }
        uint8_t *len = p - (notification ? 5 : 1);
        unsigned first = __builtin_ctz(left);
        uint8_t pref = c->preference[first], why = c->reason[first];
        *p++ = CLASS_24_GHZ;
        for (unsigned ch = first; ch <= MBO_CHANNEL_MAX; ++ch) {
            if ((left & (1u << ch)) && c->preference[ch] == pref && c->reason[ch] == why) {
                *p++ = ch;
                left &= ~(1u << ch);
                ++*len;
            }
        }
        *p++ = pref;
        *p++ = why;
        *len += 3;
    } while (left);
    return p;
}

size_t mbo_station(uint8_t *out, const cedarmac_mbo_channels_t *channels)
{
    uint8_t *p = header(out, MBO_TYPE);
    if (channels) {
        p = preferences(p, channels, false);
    }
    *p++ = CELLULAR;
    *p++ = 1;
    *p++ = NO_CELLULAR;
    return finish(out, p);
}

size_t mbo_notify(uint8_t *out, const cedarmac_mbo_channels_t *channels, uint8_t token)
{
    memcpy(out, (uint8_t[]){WNM, MBO_NOTIFY, token, VENDOR}, 4);
    return preferences(out + 4, channels, true) - out;
}

static bool read_preferences(cedarmac_mbo_peer_t *peer, const uint8_t *data, size_t len, bool notification)
{
    cedarmac_mbo_channels_t list = {0};
    uint8_t cellular = notification ? peer->cellular : 0;
    ie_reader_t r = {data, len};
    const uint8_t *ie;
    bool seen = false, clear = false;
    while ((ie = ie_next(&r))) {
        if (!notification && ie[0] == CELLULAR) {
            if (cellular || ie[1] != 1 || !ie[2] || ie[2] > NO_CELLULAR) {
                return false;
            }
            cellular = ie[2];
            continue;
        }
        if (notification ? !vendor(ie, NON_PREFERRED) : ie[0] != NON_PREFERRED) {
            continue;
        }
        const uint8_t *p = ie + (notification ? 6 : 2);
        unsigned n = ie[1] - (notification ? 4 : 0);
        if (clear || (!n && seen) || (n && n < 4)) {
            return false;
        }
        seen = true;
        clear = !n;
        if (!n || p[0] != CLASS_24_GHZ) {
            continue;
        }
        for (unsigned i = 1; i < n - 2; ++i) {
            if (!mbo_add(&list, p[0], p[i], p[n - 2], p[n - 1])) {
                return false;
            }
        }
    }
    if (r.left || !cellular || (notification && !seen)) {
        return false;
    }
    peer->channels = list;
    peer->cellular = cellular;
    return true;
}

bool mbo_association(cedarmac_mbo_peer_t *peer, const uint8_t *ie)
{
    if (!mbo_ie(ie) || !read_preferences(peer, ie + 6, ie[1] - 4, false)) {
        return false;
    }
    peer->token = 0;
    return true;
}

bool mbo_update(cedarmac_mbo_peer_t *peer, const uint8_t *body, size_t n)
{
    if (n < 4 || body[0] != WNM || body[1] != MBO_NOTIFY || !body[2] || body[3] != VENDOR ||
        !read_preferences(peer, body + 4, n - 4, true)) {
        return false;
    }
    peer->token = body[2];
    return true;
}

size_t mbo_transition(uint8_t *out, bool reject)
{
    uint8_t *p = header(out, MBO_TYPE);
    *p++ = reject ? REJECT_REASON : TRANSITION_REASON;
    *p++ = 1;
    *p++ = 0; // Unspecified
    return finish(out, p);
}
