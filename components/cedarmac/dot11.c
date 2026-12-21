// SPDX-License-Identifier: MIT
#include "dot11.h"
#include "tx_control.h"
#ifdef CONFIG_CEDARMAC_WDS
#include "wds.h"
#endif

#include <stdlib.h>

enum { ETH_HEADER = 14, LLC_HEADER = 8, EAPOL = 0x888e, KEY_QUEUE_MS = 100 };
static const uint8_t rfc1042[] = {0xaa, 0xaa, 0x03, 0, 0, 0};

static uint16_t be16(const uint8_t *p)
{
    return (p[0] << 8) | p[1];
}

uint8_t *dot11_start(const station_t *s, uint8_t *out, uint8_t type, uint8_t flags,
                     const uint8_t address3[6])
{
    out[0] = type;
    out[1] = flags;
    put16(out + 2, 0); // Duration and sequence are assigned by the transmit path.
    memcpy(out + RA, s->bssid, 6);
    memcpy(out + TA, s->mac, 6);
    memcpy(out + ADDR3, address3, 6);
    put16(out + SEQUENCE, 0);
    if (type == FC_QOS_DATA) {
        put16(out + HEADER, 0); // TID 0, normal ACK, one MSDU
        return out + QOS_HEADER;
    }
    return out + HEADER;
}

size_t dot11_end(uint8_t *out, uint8_t *end)
{
    // Reserve the FCS. Hardware computes the CRC after encryption.
    memset(end, 0, STA_FCS);
    return (size_t)(end - out) + STA_FCS;
}

bool dot11_submit_action(station_t *s, const uint8_t *f, size_t len)
{
    if (!s->submit || len < HEADER + 2 + STA_FCS || f[0] != FC_ACTION) {
        return false;
    }
    if (!personal_uses_pmf(s->security)) {
        return s->submit(f, len);
    }
    // The largest station action is a BSS transition query with all neighbors.
    uint8_t packet[HEADER + 4 + CEDARMAC_MAX_NEIGHBORS * NEIGHBOR_MAX_LEN + 16 + STA_FCS];
    if (len > sizeof(packet) - 16) {
        return false;
    }
    memcpy(packet, f, len - STA_FCS);
    size_t n = personal_protect_mgmt(s->security, packet, len - STA_FCS, sizeof(packet) - STA_FCS);
    return n && s->submit(packet, dot11_end(packet, packet + n));
}

size_t sta_null_data(const station_t *s, uint8_t *out, bool power_save)
{
    if (s->phase != STA_ASSOCIATED) {
        return 0;
    }
    uint8_t flags = TO_DS | (power_save ? POWER_MGMT : 0);
    return dot11_end(out, dot11_start(s, out, FC_NULL, flags, s->bssid));
}

#ifdef CONFIG_CEDARMAC_UAPSD
size_t sta_trigger(const station_t *s, uint8_t *out)
{
    if (s->phase != STA_ASSOCIATED || !s->ht.uapsd) {
        return 0;
    }
    uint8_t *qos = dot11_start(s, out, FC_QOS_NULL, TO_DS | POWER_MGMT, s->bssid);
    put16(qos, wmm_trigger_tid(s->ht.uapsd));
    return dot11_end(out, qos + 2);
}
#endif

// Ethernet and EAPOL share framing. EAPOL always uses the non-QoS sequence
// space and can be sent before a pairwise key has been installed.
static size_t encode(station_t *s, uint8_t *out, const uint8_t *dest, uint16_t protocol,
                     const uint8_t *payload, size_t n, bool control)
{
    if (n > STA_MAX_ETHERNET - ETH_HEADER) {
        return 0;
    }
    uint8_t type = !control && s->ht.mcs ? FC_QOS_DATA : FC_DATA;
    uint8_t *body = dot11_start(s, out, type, TO_DS, dest);
#ifdef CONFIG_CEDARMAC_WDS
    if (!control && s->wds) {
        // dest points at the Ethernet header. Keep both LAN addresses
        // intact, even for packets from the station's own network stack.
        out[1] |= FROM_DS;
        memcpy(out + HEADER, dest + 6, 6);
        body += 6;
        if (type == FC_QOS_DATA) {
            put16(body - 2, 0);
        }
    }
#endif
#ifdef CONFIG_CEDARMAC_STA_WMM
    if (type == FC_QOS_DATA) {
        body[-2] = wmm_uplink(s->ht.edca, dest, ETH_HEADER + n);
    }
#endif
    memcpy(body, rfc1042, sizeof(rfc1042));
    body[6] = protocol >> 8;
    body[7] = protocol;
    memcpy(body + LLC_HEADER, payload, n);
    size_t used = (body - out) + LLC_HEADER + n;
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    if (!control && (!s->security || personal_allows_ht(s->security))) {
        used = fragment_tx_start(&s->tx_fragment, out, used, s->security != NULL,
                                 s->fragment_threshold);
    }
#endif
    if (used && s->security && (!control || personal_has_ptk(s->security))) {
        used = personal_encrypt(s->security, out, used, STA_MAX_TX - STA_FCS);
    }
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    if (!used && !control) {
        fragment_tx_clear(&s->tx_fragment);
    }
#endif
    return used ? dot11_end(out, out + used) : 0;
}

#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
size_t sta_next_fragment(station_t *s, uint8_t out[STA_MAX_TX])
{
    size_t n = fragment_tx_next(&s->tx_fragment, out);
    if (n && s->security) {
        n = personal_encrypt(s->security, out, n, STA_MAX_TX - STA_FCS);
        if (!n) {
            fragment_tx_clear(&s->tx_fragment);
        }
    }
    return n ? dot11_end(out, out + n) : 0;
}
#endif

#ifdef CONFIG_CEDARMAC_TX_AMSDU
static void write_subframe(uint8_t *p, const uint8_t *eth, size_t len)
{
    memcpy(p, eth, 12);
    unsigned n = len - ETH_HEADER + LLC_HEADER;
    p[12] = n >> 8;
    p[13] = n;
    memcpy(p + ETH_HEADER, rfc1042, sizeof(rfc1042));
    memcpy(p + ETH_HEADER + sizeof(rfc1042), eth + 12, len - 12);
}

size_t sta_amsdu_pair(const station_t *s, const uint8_t *first, size_t a,
                      const uint8_t *second, size_t b, uint8_t out[STA_MAX_TX])
{
    if (s->phase != STA_ASSOCIATED || !s->ht.mcs ||
        !first || !second || a < ETH_HEADER || b < ETH_HEADER ||
        a > STA_MAX_ETHERNET || b > STA_MAX_ETHERNET ||
        (first[0] & 1) || !same(first + 6, s->mac) || memcmp(first, second, 12) ||
        be16(first + 12) == EAPOL || be16(second + 12) == EAPOL) {
        return 0;
    }
#ifdef CONFIG_CEDARMAC_WDS
    if (s->wds) {
        return 0;
    }
#endif
    uint8_t tid = wmm_uplink(s->ht.edca, first, a);
    if (tid != wmm_uplink(s->ht.edca, second, b) ||
        (tid < STA_TX_TIDS && (s->tx_ba[tid].state == BA_ACTIVE || s->tx_ba[tid].state == BA_WAIT))) {
        return 0;
    }
    // Pad only between subframes. Stay within a single ordinary TX
    // buffer and the existing CCMP data limit, even on an open link.
    size_t first_len = a + LLC_HEADER;
    size_t offset = (first_len + 3) & ~(size_t)3;
    size_t total = offset + b + LLC_HEADER;
    if (total > STA_MAX_ETHERNET - ETH_HEADER + LLC_HEADER) {
        return 0;
    }
    uint8_t *body = dot11_start(s, out, FC_QOS_DATA, TO_DS, s->bssid);
    body[-2] = 0x80 | tid;
    write_subframe(body, first, a);
    memset(body + first_len, 0, offset - first_len);
    write_subframe(body + offset, second, b);
    size_t len = QOS_HEADER + total;
    if (s->security) {
        len = personal_encrypt_amsdu(s->security, out, len, STA_MAX_TX - STA_FCS);
    }
    return len ? dot11_end(out, out + len) : 0;
}
#endif

size_t sta_encapsulate(station_t *s, const uint8_t *eth, size_t len, uint8_t out[STA_MAX_TX])
{
    if (s->phase != STA_ASSOCIATED || !eth || len < ETH_HEADER || len > STA_MAX_ETHERNET ||
        be16(eth + 12) == EAPOL) {
        return 0;
    }
    if (!same(eth + 6, s->mac)) {
#ifdef CONFIG_CEDARMAC_WDS
        if (!s->wds || !wds_uplink(s->wds, s->mac, s->bssid, eth, len)) {
            return 0;
        }
#else
        return 0;
#endif
    }
    return encode(s, out, eth, be16(eth + 12), eth + ETH_HEADER, len - ETH_HEADER, false);
}

bool dot11_eapol(void *ctx, const uint8_t *payload, size_t len)
{
    station_t *s = ctx;
    if (s->key_reply.frame) {
        return false;
    }
    uint8_t *frame = malloc(STA_MAX_TX);
    if (!frame) {
        return false;
    }
    size_t n = encode(s, frame, s->bssid, EAPOL, payload, len, true);
    // Invalidate queued retries even if the driver cannot submit a key
    // reply. Encryption may already have consumed a fresh packet number.
    ++s->tx_epoch;
    bool sent = n && s->submit(frame, n);
    // The AP's next request can arrive before the radio reports the
    // previous TX completion. Retain only an unprotected initial reply.
    if (!sent && s->phase == STA_SECURING && tx_clear_key_reply(frame, n)) {
        s->key_reply.frame = frame;
        s->key_reply.len = n;
        return true;
    }
    free(frame);
    return sent;
}

static bool valid_msdu(const dot11_msdu_t *m)
{
    return m->len >= LLC_HEADER && m->len - LLC_HEADER <= STA_MAX_ETHERNET - ETH_HEADER &&
           !(m->src[0] & 1) && !memcmp(m->llc, rfc1042, sizeof(rfc1042));
}

sta_ethernet_t dot11_ethernet(const dot11_msdu_t *m)
{
    size_t n = ETH_HEADER + m->len - LLC_HEADER;
    uint8_t *eth = malloc(n);
    if (!eth) {
        return (sta_ethernet_t){0};
    }
    memcpy(eth, m->dest, 6);
    memcpy(eth + 6, m->src, 6);
    memcpy(eth + 12, m->llc + sizeof(rfc1042), n - 12);
    return (sta_ethernet_t){eth, n};
}

typedef struct {
    station_t *sta;
    bool four;
} station_rx_t;

static bool station_msdu(void *ctx, const dot11_msdu_t *m, bool commit)
{
    station_rx_t *rx = ctx;
    station_t *s = rx->sta;
#ifdef CONFIG_CEDARMAC_WDS
    unsigned route = s->wds ? wds_route(s->wds, s->mac, rx->four, m->dest, m->src,
                                        be16(m->llc + 6)) : WDS_LOCAL;
    if (s->wds && !commit) {
        return route != 0;
    }
#endif
    if (!commit) {
        return (m->dest[0] & 1) || same(m->dest, s->mac);
    }
    sta_ethernet_t packet = dot11_ethernet(m);
    if (!packet.bytes) {
        ++s->ethernet_nomem;
        return false;
    }
#ifdef CONFIG_CEDARMAC_WDS
    if (route & WDS_WIRED) {
        s->wds->receive(s->wds->arg, packet.bytes, packet.len);
    }
    if (!(route & WDS_LOCAL)) {
        free(packet.bytes);
        return true;
    }
#endif
    s->deliver(packet);
    return true;
}

bool dot11_amsdu(const uint8_t *source, const uint8_t *body, size_t len,
                 dot11_msdu_sink_t sink, void *ctx)
{
    // CCMP does not authenticate the A-MSDU bit. Never reinterpret an
    // ordinary LLC header as the first subframe destination.
    if (!sink || len < ETH_HEADER + LLC_HEADER || len > CEDARMAC_MAX_AMSDU ||
        !memcmp(body, rfc1042, sizeof(rfc1042))) {
        return false;
    }
    bool sent = false;
    // Validate the entire aggregate, including its last subframe, before
    // delivering anything. Padding is legal only between subframes.
    for (unsigned pass = 0; pass < 2; ++pass) {
        const uint8_t *p = body;
        size_t left = len;
        for (;;) {
            if (left < ETH_HEADER) {
                return false;
            }
            dot11_msdu_t m = {p, p + 6, p + ETH_HEADER, be16(p + 12)};
            size_t span = ETH_HEADER + m.len;
            if (span > left || !valid_msdu(&m) || (source && !same(m.src, source)) ||
                be16(m.llc + 6) == EAPOL) {
                return false;
            }
            if (pass) {
                sent |= sink(ctx, &m, true);
            } else if (!sink(ctx, &m, false)) {
                return false;
            }
            if (span == left) {
                break;
            }
            span = (span + 3) & ~(size_t)3;
            if (span >= left) {
                return false;
            }
            p += span;
            left -= span;
        }
    }
    return sent;
}

#ifdef CONFIG_CEDARMAC_FRAGMENT
bool dot11_fragment(fragment_rx_t **slot, const uint8_t *f, const dot11_msdu_t *part,
                    uint32_t epoch, int64_t now, dot11_msdu_sink_t sink, void *ctx)
{
    fragment_rx_t *r = fragment_receive(slot, f, part->llc, part->len, epoch, now);
    if (!r) {
        return false;
    }
    dot11_msdu_t m = {part->dest, part->src, r->body, r->length};
    bool sent = valid_msdu(&m) && sink(ctx, &m, false) && sink(ctx, &m, true);
    fragment_clear(&r);
    return sent;
}
#endif

static sta_event_t key_message(station_t *s, const dot11_msdu_t *m, bool encrypted, int64_t now)
{
    if (!s->security || !same(m->dest, s->mac) || !same(m->src, s->bssid)) {
        return STA_IDLE;
    }
    ++s->tx_epoch;
    personal_eapol(s->security, m->llc + LLC_HEADER, m->len - LLC_HEADER, encrypted);
    if (s->key_reply.frame) {
        s->key_reply.until_ms = now + KEY_QUEUE_MS;
        return STA_IDLE;
    }
    return s->phase == STA_SECURING && personal_ready(s->security) ? STA_CONNECTED : STA_IDLE;
}

sta_event_t dot11_data(station_t *s, const uint8_t *f, size_t len, int64_t now, size_t stripped)
{
    if (s->key_reply.frame || (s->phase != STA_ASSOCIATED && s->phase != STA_SECURING)) {
        return STA_IDLE;
    }
    bool qos = f[0] == FC_QOS_DATA;
    size_t header = data_header_size(f);
    station_rx_t rx = {s, data_address_end(f) == 30};
    if (len < header + data_min_body(f) || !(f[1] & FROM_DS) ||
        !same(f + TA, s->bssid) || (!(f[RA] & 1) && !same(f + RA, s->mac))) {
        return STA_IDLE;
    }

    dot11_msdu_t m = {f + RA, f + ADDR3, f + header, len - header};
    if (f[1] & TO_DS) {
#ifdef CONFIG_CEDARMAC_WDS
        if (!s->wds || (f[RA] & 1)) {
            return STA_IDLE;
        }
        m.dest = f + ADDR3;
        m.src = f + HEADER;
#else
        return STA_IDLE;
#endif
    }
    bool encrypted = f[1] & PROTECTED;
    if (encrypted) {
        if (!s->security) {
            return STA_IDLE;
        }
        m.len = len;
        m.llc = personal_decrypt(s->security, f, header, &m.len, now, stripped);
        if (!m.llc) {
            return STA_IDLE;
        }
    }

#ifdef CONFIG_CEDARMAC_FRAGMENT
    if (fragmented(f)) {
        unsigned stream = qos ? f[header - 2] & 7 : 16;
        uint16_t seq = le16(f + SEQUENCE);
        if (((f[1] & RETRY) && (s->last_seq[stream] >> 4) == (seq >> 4)) ||
            !dot11_fragment(&s->fragment, f, &m, s->tx_epoch, now, station_msdu, &rx)) {
            return STA_IDLE;
        }
        ++s->reassembled;
        s->last_seq[stream] = seq;
        return STA_DATA;
    }
#endif
    bool bundled = qos && (f[header - 2] & 0x80);
    if (!bundled) {
        if (!valid_msdu(&m) || !station_msdu(&rx, &m, false)) {
            return STA_IDLE;
        }
        if (be16(m.llc + 6) == EAPOL) {
            return key_message(s, &m, encrypted, now);
        }
    }
    if (!s->deliver || s->phase != STA_ASSOCIATED || (s->security && !encrypted)) {
        return STA_IDLE;
    }
    unsigned stream = qos ? (f[header - 2] & 15) : 16;
    uint16_t seq = le16(f + SEQUENCE);
    if ((f[1] & RETRY) && s->last_seq[stream] == seq) {
        return STA_IDLE;
    }
    bool sent = bundled ? s->ht.mcs && !(f[RA] & 1) &&
                          dot11_amsdu(NULL, m.llc, m.len, station_msdu, &rx)
                        : station_msdu(&rx, &m, true);
    if (!sent) {
        return STA_IDLE;
    }
    s->last_seq[stream] = seq;
    return STA_DATA;
}
