// SPDX-License-Identifier: MIT
// Open, single-channel IBSS. All deadlines use the caller's monotonic clock.
#include "ibss.h"
#include "dot11.h"
#include "ie.h"

enum {
    CAP_IBSS = 2, CAP_PRIVACY = 16,
    SSID = 0, RATES = 1, DS = 3, IBSS_PARAMS = 6, ERP = 42, RSN = 48, MORE_RATES = 50,
    TU_US = 1024, SLOT_US = 20, CW_MIN = 31, PROBE_LIFETIME_US = 10000,
};

static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};
static const uint8_t rates[] = {0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36};
static const uint8_t more_rates[] = {48, 72, 96, 108};
static const uint8_t snap[] = {0xaa, 0xaa, 3, 0, 0, 0};

static bool unicast(const uint8_t *a)
{
    return !(a[0] & 1) && !same(a, (const uint8_t[6]){0});
}

static bool valid_cell(const uint8_t *bssid, const uint8_t *local)
{
    return (bssid[0] & 3) == 2 && !same(bssid, local);
}

bool ibss_init(ibss_t *s, const cedarmac_ibss_config_t *c, const uint8_t mac[6],
               const uint8_t seed[6], int64_t now)
{
    if (!c || !c->ssid_len || c->ssid_len > sizeof(c->ssid) || !c->channel ||
        c->channel > 11 || !unicast(mac) || now < 0) {
        return false;
    }
    bool pinned = !same(c->bssid, (const uint8_t[6]){0});
    if (pinned && !valid_cell(c->bssid, mac)) {
        return false;
    }
    memset(s, 0, sizeof(*s));
    s->config = *c;
    s->status.channel = c->channel;
    memcpy(s->mac, mac, 6);
    if (c->create) {
        if (!pinned && !seed) {
            return false;
        }
        memcpy(s->candidate, pinned ? c->bssid : seed, 6);
        s->candidate[0] = (s->candidate[0] & 0xfc) | 2;
        if (same(s->candidate, mac)) {
            s->candidate[5] ^= 1;
        }
        s->create_us = now + IBSS_SURVEY_US;
    }
    return true;
}

static uint64_t clock_us(const ibss_t *s, int64_t now)
{
    return s->offset_us + (uint64_t)now;
}

cedarmac_ibss_status_t ibss_status(const ibss_t *s, int64_t now)
{
    cedarmac_ibss_status_t status = s->status;
    status.tsf_us = status.active ? clock_us(s, now) : 0;
    return status;
}

static int64_t next_tbtt(const ibss_t *s, int64_t now)
{
    unsigned period = s->status.interval_tu * TU_US;
    return now + period - clock_us(s, now) % period;
}

static void enter(ibss_t *s, const uint8_t *bssid, unsigned interval, uint64_t tsf,
                  int64_t now, bool created)
{
    s->status.active = true;
    s->status.created = created;
    s->status.interval_tu = interval;
    memcpy(s->status.bssid, bssid, 6);
    s->offset_us = tsf - (uint64_t)now;
    s->tbtt_us = created ? now : next_tbtt(s, now);
    s->create_us = 0;
    ++s->generation;
}

static void expire(ibss_t *s, int64_t now)
{
    for (unsigned i = 0; i < IBSS_PEERS; ++i) {
        ibss_peer_t *peer = &s->peers[i];
        if (peer->expires_us && now >= peer->expires_us) {
            peer->expires_us = 0;
            --s->status.peers;
        }
    }
}

static ibss_peer_t *track(ibss_t *s, const uint8_t *src, int64_t now)
{
    // An RX batch can straddle a deadline before the next timer tick.
    expire(s, now);
    ibss_peer_t *slot = NULL;
    for (unsigned i = 0; i < IBSS_PEERS; ++i) {
        ibss_peer_t *peer = &s->peers[i];
        if (peer->expires_us && same(peer->mac, src)) {
            return peer;
        }
        if (!peer->expires_us && !slot) {
            slot = peer;
        }
    }
    if (slot) {
        memcpy(slot->mac, src, 6);
        memset(slot->last_seq, 0xff, sizeof(slot->last_seq));
        slot->expires_us = now + IBSS_PEER_US;
        ++s->status.peers;
    }
    return slot;
}

void ibss_tick(ibss_t *s, int64_t now, uint32_t random)
{
    if (!s->status.active) {
        if (!s->create_us || now < s->create_us) {
            return;
        }
        enter(s, s->candidate, IBSS_BEACON_TU, 0, now, true);
    }
    expire(s, now);
    if (!s->status.peers && !s->config.create) {
        // A join-only node must not keep advertising an abandoned network.
        s->status.active = false;
        memset(s->status.bssid, 0, 6);
        s->status.interval_tu = 0;
        s->beacon_us = s->probe_limit_us = 0;
        s->last_beacon = false;
        ++s->generation;
        return;
    }
    if (now >= s->tbtt_us) {
        // Compete once per interval even if the task missed several TBTTs.
        // A peer's earlier beacon cancels this pending transmission.
        s->tbtt_us = next_tbtt(s, now);
        int64_t edge = s->tbtt_us - s->status.interval_tu * TU_US;
        s->beacon_us = edge + (random % (2 * CW_MIN + 1)) * SLOT_US;
    }
    if (now >= s->probe_limit_us) {
        s->probe_limit_us = 0;
    }
}

int64_t ibss_deadline(const ibss_t *s)
{
    if (!s->status.active) {
        return s->create_us;
    }
    int64_t deadline = s->beacon_us ? s->beacon_us : s->tbtt_us;
    for (unsigned i = 0; i < IBSS_PEERS; ++i) {
        int64_t until = s->peers[i].expires_us;
        if (until && until < deadline) {
            deadline = until;
        }
    }
    return deadline;
}

static uint8_t *header(const ibss_t *s, uint8_t *out, uint8_t type, const uint8_t *dest)
{
    out[0] = type;
    out[1] = 0;
    put16(out + 2, 0);
    memcpy(out + RA, dest, 6);
    memcpy(out + TA, s->mac, 6);
    memcpy(out + ADDR3, s->status.bssid, 6);
    put16(out + SEQUENCE, 0);
    return out + HEADER;
}

static uint8_t *element(uint8_t *out, uint8_t id, const uint8_t *value, uint8_t len)
{
    *out++ = id;
    *out++ = len;
    memcpy(out, value, len);
    return out + len;
}

size_t ibss_control(ibss_t *s, int64_t now, uint8_t out[STA_MAX_TX])
{
    if (!s->status.active) {
        return 0;
    }
    bool beacon = s->beacon_us && now >= s->beacon_us;
    if (beacon) {
        s->beacon_us = 0;
        s->last_beacon = true;
    } else if (s->last_beacon && now < s->probe_limit_us) {
        s->probe_limit_us = 0;
    } else {
        return 0;
    }
    uint8_t *p = header(s, out, beacon ? FC_BEACON : FC_PROBE_RESP, beacon ? broadcast : s->probe);
    uint64_t tsf = clock_us(s, now);
    for (unsigned i = 0; i < 8; ++i) {
        p[i] = tsf >> (8 * i);
    }
    put16(p + 8, s->status.interval_tu);
    put16(p + 10, CAP_IBSS);
    p = element(p + 12, SSID, s->config.ssid, s->config.ssid_len);
    p = element(p, RATES, rates, sizeof(rates));
    p = element(p, DS, &s->status.channel, 1);
    p = element(p, IBSS_PARAMS, (const uint8_t[2]){0}, 2); // ATIM window zero
    p = element(p, ERP, (const uint8_t[1]){0}, 1);
    p = element(p, MORE_RATES, more_rates, sizeof(more_rates));
    return dot11_end(out, p);
}

static bool elements(const ibss_t *s, const uint8_t *body, size_t length, bool request)
{
    ie_reader_t reader = {body, length};
    bool name = false, supported = false, one_mbps = false, ds = false, params = false;
    bool extended = false;
    const uint8_t *ie;
    while ((ie = ie_next(&reader))) {
        uint8_t n = ie[1];
        const uint8_t *v = ie + 2;
        switch (ie[0]) {
        case SSID:
            if (name || ((!request || n) &&
                         (n != s->config.ssid_len || memcmp(v, s->config.ssid, n)))) {
                return false;
            }
            name = true;
            break;
        case RATES:
        case MORE_RATES:
            if (!n || (ie[0] == RATES ? supported || n > 8 : extended)) {
                return false;
            }
            supported |= ie[0] == RATES;
            extended |= ie[0] == MORE_RATES;
            for (unsigned i = 0; i < n; ++i) {
                unsigned rate = v[i] & 127;
                if ((v[i] & 128) && !tx_rate_mask(rate)) {
                    return false;
                }
                one_mbps |= rate == 2;
            }
            break;
        case DS:
            if (ds || n != 1 || v[0] != s->status.channel) {
                return false;
            }
            ds = true;
            break;
        case IBSS_PARAMS:
            if (params || n != 2 || le16(v)) {
                return false;
            }
            params = true;
            break;
        case RSN:
            return false;
        case 221:
            if (n >= 4 && !memcmp(v, "\0\x50\xf2\x01", 4)) {
                return false;
            }
            break;
        }
    }
    return !reader.left && name && supported && one_mbps && (request || params);
}

static void advertisement(ibss_t *s, const uint8_t *f, size_t len, int64_t now)
{
    const uint8_t *cell = f + ADDR3;
    bool beacon = f[0] == FC_BEACON;
    const uint8_t *target = s->status.active ? s->status.bssid : s->config.bssid;
    if (len < HEADER + 12 || !same(f + RA, beacon ? broadcast : s->mac) ||
        !valid_cell(cell, s->mac) || same(cell, f + TA) ||
        (target[0] && !same(cell, target)) ||
        (le16(f + 34) & (1 | CAP_IBSS | CAP_PRIVACY)) != CAP_IBSS) {
        return;
    }
    uint16_t interval = le16(f + 32);
    if (interval < 20 || interval > 1000 ||
        (s->status.active && interval != s->status.interval_tu) ||
        !elements(s, f + 36, len - 36, false)) {
        return;
    }
    uint64_t tsf = 0;
    for (unsigned i = 0; i < 8; ++i) {
        tsf |= (uint64_t)f[HEADER + i] << (8 * i);
    }
    if (!s->status.active) {
        if (!beacon) {
            return;
        }
        enter(s, cell, interval, tsf, now, false);
    }
    ibss_peer_t *peer = track(s, f + TA, now);
    if (!peer) {
        return;
    }
    peer->expires_us = now + IBSS_PEER_US;
    // A later timestamp moves the software clock forward. An earlier
    // beacon still wins the contention for the current interval.
    bool competing = s->beacon_us || now >= s->tbtt_us;
    uint64_t ahead = tsf - clock_us(s, now);
    if (ahead && ahead <= INT64_MAX) {
        s->offset_us += ahead;
        s->tbtt_us = next_tbtt(s, now);
        ++s->status.clock_updates;
    }
    if (beacon) {
        ++s->status.beacons_rx;
        if (competing) {
            ++s->status.suppressed;
        }
        s->last_beacon = false;
        s->beacon_us = s->probe_limit_us = 0;
        s->tbtt_us = next_tbtt(s, now);
    }
}

static bool ethernet_type(const uint8_t *p)
{
    return p[0] >= 6 && !(p[0] == 0x88 && p[1] == 0x8e);
}

tx_result_t ibss_tx_complete(ibss_t *s, const uint8_t *frame, uint32_t generation,
                             unsigned attempt, uint32_t pmd, bool error)
{
    if (generation != s->generation) {
        return TX_FAILED;
    }
    bool unicast_data = frame[0] == FC_DATA && !(frame[RA] & 1);
    tx_result_t result = tx_result(pmd, error, attempt, unicast_data ? TX_RETRY_LIMIT : 0,
                                   generation, s->generation);
    if (frame[0] == FC_BEACON) {
        s->status.beacons_tx += result == TX_ACKED;
        if (result != TX_ACKED) {
            s->last_beacon = false;
        }
    } else if (unicast_data) {
        s->status.unicast_acked += result == TX_ACKED;
        s->status.unicast_failed += result == TX_FAILED;
    }
    return result;
}

size_t ibss_encapsulate(const ibss_t *s, const uint8_t *eth, size_t len, uint8_t out[STA_MAX_TX])
{
    if (!s->status.active || !eth || len < 14 || len > STA_MAX_ETHERNET ||
        !same(eth + 6, s->mac) || same(eth, s->mac) || same(eth, s->status.bssid) ||
        same(eth, (const uint8_t[6]){0}) || !ethernet_type(eth + 12)) {
        return 0;
    }
    uint8_t *body = header(s, out, FC_DATA, eth);
    memcpy(body, snap, sizeof(snap));
    memcpy(body + sizeof(snap), eth + 12, len - 12);
    return dot11_end(out, body + sizeof(snap) + len - 12);
}

sta_ethernet_t ibss_receive(ibss_t *s, const uint8_t *f, size_t len, int64_t now)
{
    sta_ethernet_t none = {0};
    if (!f || len < HEADER + STA_FCS || (f[1] & ~RETRY) || (f[SEQUENCE] & 15) ||
        !unicast(f + TA) || same(f + TA, s->mac)) {
        return none;
    }
    len -= STA_FCS;
    if (f[0] == FC_BEACON || f[0] == FC_PROBE_RESP) {
        advertisement(s, f, len, now);
        return none;
    }
    if (!s->status.active || same(f + TA, s->status.bssid)) {
        return none;
    }
    if (f[0] == FC_PROBE_REQ) {
        if (s->last_beacon && (!s->probe_limit_us || now >= s->probe_limit_us) &&
            (same(f + RA, s->mac) || is_broadcast(f + RA)) &&
            (same(f + ADDR3, s->status.bssid) || is_broadcast(f + ADDR3)) &&
            elements(s, f + HEADER, len - HEADER, true)) {
            memcpy(s->probe, f + TA, 6);
            s->probe_limit_us = now + PROBE_LIFETIME_US;
        }
        return none;
    }
    bool qos = f[0] == FC_QOS_DATA;
    size_t hdr = qos ? QOS_HEADER : HEADER;
    if ((!qos && f[0] != FC_DATA) || !same(f + ADDR3, s->status.bssid) ||
        (!(f[RA] & 1) && !same(f + RA, s->mac)) ||
        len < hdr + 8 || len > hdr + 8 + STA_MAX_ETHERNET - 14 ||
        (qos && (f[HEADER] & 0x80)) || memcmp(f + hdr, snap, sizeof(snap)) ||
        !ethernet_type(f + hdr + 6)) {
        return none;
    }
    ibss_peer_t *peer = track(s, f + TA, now);
    unsigned stream = qos ? f[HEADER] & 15 : 16;
    uint16_t sequence = le16(f + SEQUENCE);
    if (!peer) {
        return none;
    }
    if ((f[1] & RETRY) && peer->last_seq[stream] == sequence) {
        ++s->status.duplicates;
        return none;
    }
    dot11_msdu_t m = {f + RA, f + TA, f + hdr, len - hdr};
    sta_ethernet_t eth = dot11_ethernet(&m);
    if (eth.bytes) {
        peer->last_seq[stream] = sequence;
        peer->expires_us = now + IBSS_PEER_US;
        ++s->status.data_rx;
    }
    return eth;
}
