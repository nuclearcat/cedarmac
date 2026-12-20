// SPDX-License-Identifier: MIT
#include "join.h"
#include "dot11.h"
#include "ie.h"
#include "tx_control.h"
#ifdef CONFIG_CEDARMAC_WDS
#include "wds.h"
#endif

enum {
    SSID = 0, RATES = 1, DS = 3, TIM = 5, RSN = 48, MORE_RATES = 50,
    MOBILITY_DOMAIN = 54, FAST_TRANSITION = 55, HT_OPERATION = 61, VENDOR = 221, RSNXE = 244,
    OFFER_FIELDS = 12, REPLY_FIELDS = 6, ESS = 1, PRIVACY = 0x10,
};

typedef struct {
    const uint8_t *name, *channel, *operation, *tim, *rm, *ext, *ftie;
    bool ambiguous_tim, have_rates, have_extended;
#ifdef CONFIG_CEDARMAC_MBO
    const uint8_t *mbo;
#endif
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
        if (code == (0x80 | 123)) { // SAE H2E-only BSS membership selector
            ap->security.h2e_only = true;
            continue;
        }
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
            if (ap->have_rates || !ie[1] || ie[1] > 8) {
                return false;
            }
            ap->have_rates = true;
            collect_rates(ap, ie);
            break;
        case MORE_RATES:
            if (ap->have_extended || !ie[1]) {
                return false;
            }
            ap->have_extended = true;
            collect_rates(ap, ie);
            break;
        case DS:
            if (!remember(&ap->channel, ie) || ie[1] != 1 || ie[2] != channel) {
                return false;
            }
            break;
        case HT_OPERATION:
            // Some APs omit DS. Ignore offers heard on an adjacent channel.
            if (!remember(&ap->operation, ie) || ie[1] != 22 || ie[2] != channel) {
                return false;
            }
            break;
        case TIM:
            if (!remember(&ap->tim, ie)) {
                ap->ambiguous_tim = true;
            }
            break;
        case MOBILITY_DOMAIN:
            if (ie[1] != 3 || !remember(&ap->security.mdie, ie)) {
                return false;
            }
            break;
        case FAST_TRANSITION:
            if (!remember(&ap->ftie, ie)) {
                return false;
            }
            break;
        case EXT_CAPS_IE:
            if (!remember(&ap->ext, ie)) {
                return false;
            }
            break;
        case RM_CAPABILITIES:
            if (ie[1] != 5 || !remember(&ap->rm, ie)) {
                return false;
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
#ifdef CONFIG_CEDARMAC_MBO
            if (mbo_ie(ie) && !remember(&ap->mbo, ie)) {
                return false;
            }
#endif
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

static ht_link_t capabilities(const station_t *s, const uint8_t *tags, size_t len, uint8_t channel)
{
    ht_link_t ht = ht_parse(tags, len, channel);
    // A scan fallback must not expand the allowed channel range.
    bool unscanned = channel != s->configured_channel && ht.secondary == 1 &&
                     channel + 4 > STA_SCAN_CHANNELS;
    if (s->channels && ht.secondary) {
        unsigned other = ht.secondary == 1 ? channel + 4 : channel - 4;
        unscanned = !sta_in_channels(s->channels, other);
    }
    if (!s->allow_ht40 || unscanned) {
        ht.secondary = 0;
    }
    ht.uapsd &= s->uapsd;
    if (!ht.edca[WMM_VOICE].aifsn) {
        ht.uapsd &= ~WMM_UAPSD_VO;
    }
    if (!ht.edca[WMM_VIDEO].aifsn) {
        ht.uapsd &= ~WMM_UAPSD_VI;
    }
    if (!ht.edca[WMM_BACKGROUND].aifsn) {
        ht.uapsd &= ~WMM_UAPSD_BK;
    }
    ht.short20 &= s->allow_sgi;
    ht.short40 &= s->allow_sgi && ht.secondary;
    return ht;
}

static bool matches_name(const station_t *s, const uint8_t *name)
{
    if (name[1] == s->ssid_len && !memcmp(name + 2, s->ssid, s->ssid_len)) {
        return true;
    }
    // A directed response must carry the real name. The caller verifies
    // the selected BSSID before accepting blank or zero-filled names.
    bool directed = s->scan_mode == STA_SCAN_DIRECTED;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    directed |= s->directed_result;
#endif
    return directed && s->joined_by_probe &&
           name[1] <= STA_MAX_SSID && !memcmp(name + 2, (const uint8_t[STA_MAX_SSID]){0}, name[1]);
}

static bool offer(const station_t *s, const uint8_t *f, size_t len, uint8_t channel,
                  join_offer_t *out, bool match)
{
    size_t fixed = HEADER + OFFER_FIELDS;
    if (!channel || len < fixed ||
        (f[TA] & 1) || !same(f + TA, f + ADDR3) || same(f + TA, s->mac) ||
        same(f + TA, (const uint8_t[6]){0})) {
        return false;
    }
    bool probe = f[0] == FC_PROBE_RESP;
    if (probe ? !same(f + RA, s->mac) : f[0] != FC_BEACON || !is_broadcast(f + RA)) {
        return false;
    }
    const uint8_t *body = f + HEADER;
    uint16_t caps = le16(body + 10);
    if ((caps & 3) != ESS) {
        return false;
    }
    elements_t ap = {0};
    if (!collect(&ap, f + fixed, len - fixed, channel) || !ap.name ||
        ap.name[1] > STA_MAX_SSID || (match && !matches_name(s, ap.name))) {
        return false;
    }
#ifdef CONFIG_CEDARMAC_MBO
    mbo_offer_t mbo = {0};
    if (s->mbo.config && ap.mbo && !mbo_offer(&mbo, ap.mbo)) {
        return false;
    }
#endif
    uint16_t interval = le16(body + 8);
    // A delayed response from the last channel must not start a join.
    if (probe && (!interval || !ap.have_rates || !ap.rates || (!ap.channel && !ap.operation))) {
        return false;
    }
    *out = (join_offer_t){
        .peer = f + TA, .name = ap.name, .security = ap.security, .rates = ap.rates, .basic = ap.basic,
        .interval = interval, .privacy = caps & PRIVACY,
#ifdef CONFIG_CEDARMAC_MBO
        .mbo = mbo,
#endif
        .primary_known = ap.channel || ap.operation,
        .radio_measurement = (caps & RM_CAPABLE) && ap.rm,
        .neighbors = (caps & RM_CAPABLE) && ap.rm && (ap.rm[2] & RM_NEIGHBORS),
        .btm = ap.ext && ap.ext[1] >= 3 && (ap.ext[4] & EXT_BSS_TRANSITION),
        .tim = traffic(&ap, s->aid, interval),
    };
    if (match && (s->ht_enabled || s->ht.mcs)) {
        out->ht = capabilities(s, f + fixed, len - fixed, channel);
    }
    return true;
}

bool join_offer(const station_t *s, const uint8_t *f, size_t len, join_offer_t *out)
{
    return offer(s, f, len, s->channel, out, true);
}

bool join_announcement(const station_t *s, const uint8_t *f, size_t len, join_offer_t *out)
{
    return offer(s, f, len, s->channel, out, false);
}

unsigned join_rank(const station_t *s, const join_offer_t *ap)
{
#ifdef CONFIG_CEDARMAC_MBO
    if (s->mbo.config && (ap->mbo.disallowed || (s->mbo.config->blocked_until_ms &&
        same(ap->peer, s->mbo.config->blocked_bssid)))) {
        return 0;
    }
#endif
#ifdef CONFIG_CEDARMAC_WDS
    if (s->wds && wds_contains(s->wds, ap->peer)) {
        return false;
    }
#endif
    if (!ap->interval || !ap->rates || (s->disable_11b && !(ap->rates & TX_OFDM_MASK))) {
        return false;
    }
    if (s->security) {
        return ap->privacy ? personal_rank(s->security, &ap->security) : 0;
    }
    return !ap->privacy && !ap->security.rsn && !ap->security.wpa;
}

bool join_alternative(const station_t *s, const uint8_t *f, size_t len,
                      uint8_t channel, join_offer_t *out)
{
    return s->phase == STA_ASSOCIATED && !s->shared_channel && !s->csa.target && !s->csa.verify_ms &&
           sta_channel_allowed(s, channel) && f && len >= HEADER && !(f[SEQUENCE] & 15) &&
           !(f[1] & (PROTECTED | TO_DS | FROM_DS | MORE_FRAG | ORDER)) &&
           !same(f + TA, s->bssid) && offer(s, f, len, channel, out, true) &&
           out->primary_known && out->name[1] == s->ssid_len &&
           !memcmp(out->name + 2, s->ssid, s->ssid_len) && join_compatible(s, out);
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
        unsigned seq = personal_sae_sequence(s->security);
        if (seq) {
            if (f[0] != FC_AUTH || le16(body) != 3 || le16(body + 2) != seq) {
                return false;
            }
            // Commit and confirm bodies contain binary data, not an IE list.
            *out = (join_reply_t){.status = le16(body + 4), .ies = f + fixed, .ies_len = len - fixed};
            return true;
        }
        // Open System authentication is also the first step for WPA/WPA2.
        if (f[0] != FC_AUTH || le16(body) != (s->fast_transition ? 2 : 0) || le16(body + 2) != 2) {
            return false;
        }
        if (s->fast_transition) {
            elements_t tags = {0};
            if (!collect(&tags, f + fixed, len - fixed, s->channel)) {
                return false;
            }
        } else {
            ie_reader_t extras = {f + fixed, len - fixed};
            while (ie_next(&extras)) {
                // Optional IEs do not affect Open System authentication.
            }
            if (extras.left) {
                return false;
            }
        }
        *out = (join_reply_t){.status = le16(body + 4), .ies = f + fixed, .ies_len = len - fixed};
        return true;
    }
    if (s->phase != STA_ASSOCIATING ||
        f[0] != (s->reassociating ? FC_REASSOC_RESP : FC_ASSOC_RESP)) {
        return false;
    }
    elements_t tags = {0};
    if (!collect(&tags, f + fixed, len - fixed, s->channel) ||
        (tags.name && !matches_name(s, tags.name))) {
        return false;
    }
    uint16_t id = le16(body + 4) & 0x3fff;
    *out = (join_reply_t){.status = le16(body + 2), .aid = id <= STA_MAX_AID ? id : 0,
                          .ies = f + fixed, .ies_len = len - fixed};
    if (!out->status && s->ht.mcs) {
        // Intersect the confirmation with the offer we actually accepted.
        ht_link_t ht = capabilities(s, f + fixed, len - fixed, s->channel);
        ht.mcs &= s->ht.mcs;
        // Never add a category the association request did not enable.
        ht.uapsd &= s->ht.uapsd;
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

static const uint8_t supported[] = {0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36};
static const uint8_t extended[] = {48, 72, 96, 108};

static uint8_t *station_ies(uint8_t *out, const uint8_t *name, uint8_t len, uint8_t probe_channel)
{
    out = append(out, SSID, name, len);
    out = append(out, RATES, supported, sizeof(supported));
    if (probe_channel) {
        out = append(out, DS, &probe_channel, 1);
    }
    return append(out, MORE_RATES, extended, sizeof(extended));
}

bool join_probe(const station_t *s, uint8_t channel)
{
    if ((s->scan_mode != STA_SCAN_ACTIVE && s->scan_mode != STA_SCAN_DIRECTED) ||
        (!s->ssid_len && s->scan_mode == STA_SCAN_DIRECTED) || s->ssid_len > STA_MAX_SSID) {
        return false;
    }
    return join_probe_name(s, channel, s->ssid, s->scan_mode == STA_SCAN_ACTIVE ? 0 : s->ssid_len);
}

bool join_probe_name(const station_t *s, uint8_t channel, const uint8_t *name, size_t len)
{
    if (!s->submit || !name || len > STA_MAX_SSID ||
        !sta_in_channels(s->channels ? s->probe_channels : STA_DEFAULT_CHANNELS, channel)) {
        return false;
    }
    static const uint8_t all[] = {255, 255, 255, 255, 255, 255};
    uint8_t request[HEADER + 2 + STA_MAX_SSID + 2 + sizeof(supported) + 3 +
#ifdef CONFIG_CEDARMAC_MBO
                    MBO_PROBE_LEN +
#endif
                    2 + sizeof(extended) + HT_REQUEST_LEN + STA_FCS];
    uint8_t *body = dot11_start(s, request, FC_PROBE_REQ, 0, all);
    memcpy(request + RA, all, sizeof(all));
    uint8_t *end = station_ies(body, name, len, channel);
    if (s->ht_enabled) {
        // Discover on the primary. Negotiate channel width during association.
        end += ht_request(end, &(ht_link_t){.short20 = s->allow_sgi});
    }
#ifdef CONFIG_CEDARMAC_MBO
    if (s->mbo.config) {
        end += mbo_station(end, NULL);
    }
#endif
    return s->submit(request, dot11_end(request, end));
}

bool sta_probe(station_t *s, int64_t now)
{
    if (s->phase != STA_SCANNING || now < s->retry_after_ms || now >= s->deadline_ms) {
        return false;
    }
#ifdef CEDARMAC_SAVED_SCAN
    sta_networks_t *saved = &s->networks;
    if (saved->count > 1 && !s->candidates.confirming && s->scan_mode == STA_SCAN_DIRECTED) {
        unsigned pending = saved->batch.pending;
        if (!pending) {
            return false;
        }
        unsigned i = pending & (1u << saved->index) ? saved->index : (unsigned)__builtin_ctz(pending);
        const char *name = saved->list[i].ssid;
        if (!join_probe_name(s, s->channel, (const uint8_t *)name, strlen(name))) {
            return false;
        }
        saved->batch.pending &= ~(1u << i);
    } else
#endif
    if (s->probe_sent || !join_probe(s, s->channel)) {
        return false;
    }
    // On a fixed channel keep the longer interval between requests.
    if (!s->probe_sent && s->next_channel != s->channel &&
        now + STA_ACTIVE_DWELL_MS < s->deadline_ms) {
        s->deadline_ms = now + STA_ACTIVE_DWELL_MS;
    }
    s->probe_sent = true;
    return true;
}

size_t sta_request(const station_t *s, uint8_t out[STA_MAX_TX])
{
    if (s->phase == STA_AUTHENTICATING) {
        uint8_t *auth = dot11_start(s, out, FC_AUTH, 0, s->bssid);
        if (personal_sae_sequence(s->security)) {
            size_t n = personal_sae_request(s->security, auth, STA_MAX_TX - HEADER - STA_FCS);
            return n ? dot11_end(out, auth + n) : 0;
        }
        put16(auth, s->fast_transition ? 2 : 0);
        put16(auth + 2, 1);
        put16(auth + 4, 0);
        uint8_t *end = auth + 6;
        if (s->fast_transition) {
            size_t n = personal_assoc_ie(s->security, end, STA_MAX_TX - HEADER - 6 - STA_FCS);
            if (!n) {
                return 0;
            }
            end += n;
        }
        return dot11_end(out, end);
    }
    if (s->phase != STA_ASSOCIATING || !s->listen_interval ||
        !s->ssid_len || s->ssid_len > STA_MAX_SSID) {
        return 0;
    }
    uint8_t type = s->reassociating ? FC_REASSOC_REQ : FC_ASSOC_REQ;
    uint8_t *body = dot11_start(s, out, type, 0, s->bssid);
    bool rm = s->rrm.supported;
    uint8_t measurements = 0;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    if (s->rrm.capable) {
        rm = true;
        measurements = RM_TABLE | RM_PASSIVE | (s->rrm.power_quarter_dbm ? RM_LINK : 0);
    }
#endif
    put16(body, ESS | (s->security ? PRIVACY : 0) | (rm ? RM_CAPABLE : 0));
    put16(body + 2, s->listen_interval);
    body += 4;
    if (s->reassociating) {
        memcpy(body, s->previous_ap, 6);
        body += 6;
    }
    uint8_t *end = station_ies(body, s->ssid, s->ssid_len, 0);
    if (rm) {
        end = append(end, RM_CAPABILITIES, (uint8_t[5]){measurements}, 5);
    }
    if (s->btm.supported) {
        end = append(end, EXT_CAPS_IE, (uint8_t[]){0, 0, EXT_BSS_TRANSITION}, 3);
    }
#ifdef CONFIG_CEDARMAC_MBO
    if (s->mbo.capable) {
        end += mbo_station(end, &s->mbo.config->channels);
    }
#endif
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
