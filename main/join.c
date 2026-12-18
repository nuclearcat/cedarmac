// SPDX-License-Identifier: MIT
#include "join.h"
#include "dot11.h"
#include "ie.h"
#include "tx_control.h"

enum {
    SSID = 0, RATES = 1, DS = 3, TIM = 5, RSN = 48, MORE_RATES = 50,
    HT_OPERATION = 61, VENDOR = 221, RSNXE = 244,
    BEACON_FIELDS = 12, REPLY_FIELDS = 6, ESS = 1, PRIVACY = 0x10,
};

typedef struct {
    const uint8_t *name, *channel, *operation, *tim;
    bool ambiguous_tim;
    uint16_t rates, basic;
    personal_ies_t security;
} elements_t;

static bool remember(const uint8_t **slot, const uint8_t *ie)
{
    if (*slot) {
        return false;
    }
    *slot = ie;
    return true;
}

static void collect_rates(elements_t *ap, const uint8_t *ie)
{
    for (unsigned i = 0; i < ie[1]; ++i) {
        uint8_t code = ie[2 + i];
        uint16_t bit = tx_rate_mask(code & 0x7f);
        ap->rates |= bit;
        if (code & 0x80) {
            ap->basic |= bit;
        }
    }
}

static bool collect(elements_t *ap, const uint8_t *tags, size_t len, uint8_t channel)
{
    ie_reader_t reader = {tags, len};
    const uint8_t *ie;
    while ((ie = ie_next(&reader))) {
        switch (ie[0]) {
        case SSID:
            if (!remember(&ap->name, ie)) {
                return false;
            }
            break;
        case RATES:
        case MORE_RATES:
            collect_rates(ap, ie);
            break;
        case DS:
            if (!remember(&ap->channel, ie) || ie[1] != 1 || ie[2] != channel) {
                return false;
            }
            break;
        case HT_OPERATION:
            // Some APs omit DS. Ignore a beacon heard on an adjacent channel.
            if (!remember(&ap->operation, ie) || ie[1] != 22 || ie[2] != channel) {
                return false;
            }
            break;
        case TIM:
            if (!remember(&ap->tim, ie)) {
                ap->ambiguous_tim = true;
            }
            break;
        case RSN:
            if (!remember(&ap->security.rsn, ie)) {
                return false;
            }
            break;
        case RSNXE:
            if (!remember(&ap->security.rsnxe, ie)) {
                return false;
            }
            break;
        case VENDOR:
            if (ie[1] >= 4 && !memcmp(ie + 2, "\x00\x50\xf2\x01", 4) &&
                !remember(&ap->security.wpa, ie)) {
                return false;
            }
            break;
        }
    }
    return reader.left == 0;
}

static sta_tim_t traffic(const elements_t *ap, uint16_t id, uint16_t interval)
{
    sta_tim_t tim = {.interval_tu = interval};
    const uint8_t *ie = ap->tim;
    if (!id || id > STA_MAX_AID || !interval || ap->ambiguous_tim || !ie || ie[1] < 4) {
        return tim;
    }
    // Control bits 7:1 name an even octet in the virtual bitmap.
    unsigned base = ie[4] & 0xfe;
    unsigned bytes = ie[1] - 3;
    if (ie[2] >= ie[3] || base + bytes > 1 + STA_MAX_AID / 8) {
        return tim;
    }
    tim.count = ie[2];
    tim.period = ie[3];
    tim.group = tim.count == 0 && (ie[4] & 1);
    unsigned octet = id / 8;
    if (octet >= base && octet - base < bytes) {
        tim.unicast = ie[5 + octet - base] & (1u << (id % 8));
    }
    return tim;
}

static ht_link_t capabilities(const station_t *s, const uint8_t *tags, size_t len)
{
    ht_link_t ht = ht_parse(tags, len, s->channel);
    // A scan fallback must not expand the allowed channel range.
    bool unscanned = s->channel != s->configured_channel && ht.secondary == 1 &&
                     s->channel + 4 > STA_SCAN_CHANNELS;
    if (!s->allow_ht40 || unscanned) {
        ht.secondary = 0;
    }
    ht.short20 &= s->allow_sgi;
    ht.short40 &= s->allow_sgi && ht.secondary;
    return ht;
}

bool join_offer(const station_t *s, const uint8_t *f, size_t len, join_offer_t *out)
{
    size_t fixed = HEADER + BEACON_FIELDS;
    if (!s->channel || len < fixed || f[0] != FC_BEACON || !is_broadcast(f + RA) ||
        (f[TA] & 1) || !same(f + TA, f + ADDR3) || same(f + TA, s->mac) ||
        same(f + TA, (const uint8_t[6]){0})) {
        return false;
    }
    const uint8_t *body = f + HEADER;
    uint16_t caps = le16(body + 10);
    if ((caps & 3) != ESS) {
        return false;
    }
    elements_t ap = {0};
    if (!collect(&ap, f + fixed, len - fixed, s->channel) || !ap.name ||
        ap.name[1] != s->ssid_len || memcmp(ap.name + 2, s->ssid, s->ssid_len)) {
        return false;
    }
    uint16_t interval = le16(body + 8);
    *out = (join_offer_t){
        .peer = f + TA, .security = ap.security, .rates = ap.rates, .basic = ap.basic,
        .interval = interval, .privacy = caps & PRIVACY,
        .tim = traffic(&ap, s->aid, interval),
    };
    if (s->ht_enabled || s->ht.mcs) {
        out->ht = capabilities(s, f + fixed, len - fixed);
    }
    return true;
}

bool join_reply(const station_t *s, const uint8_t *f, size_t len, join_reply_t *out)
{
    size_t fixed = HEADER + REPLY_FIELDS;
    if (!s->attempts || len < fixed || !same(f + RA, s->mac) ||
        !same(f + TA, s->bssid) || !same(f + ADDR3, s->bssid)) {
        return false;
    }
    const uint8_t *body = f + HEADER;
    if (s->phase == STA_AUTHENTICATING) {
        // Open System authentication is also the first step for WPA/WPA2.
        if (f[0] != FC_AUTH || le16(body) != 0 || le16(body + 2) != 2) {
            return false;
        }
        ie_reader_t extras = {f + fixed, len - fixed};
        while (ie_next(&extras)) {
            // Optional IEs do not affect Open System authentication.
        }
        if (extras.left) {
            return false;
        }
        *out = (join_reply_t){.status = le16(body + 4)};
        return true;
    }
    if (s->phase != STA_ASSOCIATING || f[0] != FC_ASSOC_RESP) {
        return false;
    }
    elements_t tags = {0};
    if (!collect(&tags, f + fixed, len - fixed, s->channel) ||
        (tags.name && (tags.name[1] != s->ssid_len ||
                       memcmp(tags.name + 2, s->ssid, s->ssid_len)))) {
        return false;
    }
    uint16_t id = le16(body + 4) & 0x3fff;
    *out = (join_reply_t){.status = le16(body + 2), .aid = id <= STA_MAX_AID ? id : 0};
    if (!out->status && s->ht.mcs) {
        // Intersect the confirmation with the offer we actually accepted.
        ht_link_t ht = capabilities(s, f + fixed, len - fixed);
        ht.mcs &= s->ht.mcs;
        if (ht.secondary != s->ht.secondary) {
            ht.secondary = 0;
        }
        ht.short20 &= s->ht.short20;
        ht.short40 &= s->ht.short40 && ht.secondary;
        if (ht.mcs) {
            out->ht = ht;
        }
    }
    return true;
}

static uint8_t *append(uint8_t *out, uint8_t id, const uint8_t *data, uint8_t len)
{
    out[0] = id;
    out[1] = len;
    memcpy(out + 2, data, len);
    return out + 2 + len;
}

size_t sta_request(const station_t *s, uint8_t out[STA_MAX_TX])
{
    if (s->phase == STA_AUTHENTICATING) {
        uint8_t *auth = dot11_start(s, out, FC_AUTH, 0, s->bssid);
        put16(auth, 0);
        put16(auth + 2, 1);
        put16(auth + 4, 0);
        return dot11_end(out, auth + 6);
    }
    if (s->phase != STA_ASSOCIATING || !s->listen_interval ||
        !s->ssid_len || s->ssid_len > STA_MAX_SSID) {
        return 0;
    }
    static const uint8_t supported[] = {0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36};
    static const uint8_t extended[] = {48, 72, 96, 108};
    uint8_t *body = dot11_start(s, out, FC_ASSOC_REQ, 0, s->bssid);
    put16(body, ESS | (s->security ? PRIVACY : 0));
    put16(body + 2, s->listen_interval);
    uint8_t *end = append(body + 4, SSID, s->ssid, s->ssid_len);
    end = append(end, RATES, supported, sizeof(supported));
    end = append(end, MORE_RATES, extended, sizeof(extended));
    if (s->security) {
        size_t room = STA_MAX_TX - (end - out) - HT_REQUEST_LEN - STA_FCS;
        size_t used = personal_assoc_ie(s->security, end, room);
        if (!used) {
            return 0;
        }
        end += used;
    }
    if (s->ht.mcs) {
        end += ht_request(end, &s->ht);
    }
    return dot11_end(out, end);
}
