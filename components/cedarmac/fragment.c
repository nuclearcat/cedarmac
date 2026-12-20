// SPDX-License-Identifier: MIT
#include "fragment.h"
#include "dot11.h"
#include <stdlib.h>

_Static_assert(FRAGMENT_MAX_LLC + 6 == STA_MAX_ETHERNET, "Reassembly must fit Ethernet");

bool fragment_eligible(const uint8_t *f, size_t len, bool aggregate)
{
    if (aggregate || len < HEADER || (f[0] != FC_DATA && f[0] != FC_QOS_DATA) ||
        (f[1] & ORDER) || (f[RA] & 1) || (f[TA] & 1) || (f[ADDR3] & 1) ||
        ((f[1] & (TO_DS | FROM_DS)) != TO_DS && (f[1] & (TO_DS | FROM_DS)) != FROM_DS)) {
        return false;
    }
    size_t hdr = data_header_size(f);
    return fragmented(f) && len > hdr && (f[0] != FC_QOS_DATA || !(f[HEADER] & ~7));
}

void fragment_clear(fragment_rx_t **slot)
{
    free(*slot);
    *slot = NULL;
}

void fragment_expire(fragment_rx_t **slot, int64_t now_ms)
{
    if (*slot && now_ms >= (*slot)->until_ms) {
        fragment_clear(slot);
    }
}

static uint64_t packet_number(const uint8_t *iv)
{
    return le16(iv) | ((uint64_t)le16(iv + 4) << 16) | ((uint64_t)le16(iv + 6) << 32);
}

fragment_rx_t *fragment_receive(fragment_rx_t **slot, const uint8_t *f, const uint8_t *body,
                                size_t length, uint32_t epoch, int64_t now_ms)
{
    fragment_expire(slot, now_ms);
    uint16_t sequence = le16(f + SEQUENCE);
    unsigned number = sequence & 15;
    uint8_t flags = f[1] & (TO_DS | FROM_DS | PROTECTED);
    uint8_t tid = f[0] == FC_QOS_DATA ? f[HEADER] & 15 : 16;
    bool more = f[1] & MORE_FRAG;
    if (!length || length > FRAGMENT_MAX_LLC || (number == 15 && more)) {
        return NULL;
    }
    uint64_t pn = flags & PROTECTED ? packet_number(f + data_header_size(f)) : 0;
    fragment_rx_t *r = *slot;
    if (!number) {
        // Only ordinary Ethernet payloads use this path. Key exchanges
        // always go through the association's existing EAPOL handler.
        if (!more || length < 8 || memcmp(body, "\xaa\xaa\x03\x00\x00\x00", 6) ||
            (body[6] == 0x88 && body[7] == 0x8e)) {
            return NULL;
        }
        if (!r) {
            r = malloc(sizeof(*r));
            if (!r) {
                return NULL;
            }
            *slot = r;
        } else if ((f[1] & RETRY) && (r->sequence >> 4) == (sequence >> 4) &&
                   r->tid == tid && r->epoch == epoch) {
            return NULL;
        }
        r->epoch = epoch;
        r->flags = flags;
        r->type = f[0];
        r->tid = tid;
        r->until_ms = now_ms + FRAGMENT_LIFETIME_MS;
        r->length = 0;
        memcpy(r->addresses, f + RA, sizeof(r->addresses));
    } else if (!r || r->epoch != epoch || r->flags != flags || r->type != f[0] ||
               r->tid != tid || r->sequence + 1 != sequence ||
               memcmp(r->addresses, f + RA, sizeof(r->addresses)) ||
               ((flags & PROTECTED) && pn != r->pn + 1)) {
        return NULL;
    }
    if (length > (size_t)FRAGMENT_MAX_LLC - r->length) {
        fragment_clear(slot);
        return NULL;
    }
    memcpy(r->body + r->length, body, length);
    r->length += length;
    r->sequence = sequence;
    r->pn = pn;
    if (more) {
        return NULL;
    }
    *slot = NULL;
    return r;
}

struct fragment_tx {
    uint16_t offset, left, chunk;
    uint8_t body[];
};

void fragment_tx_clear(fragment_tx_t **slot)
{
    free(*slot);
    *slot = NULL;
}

size_t fragment_tx_start(fragment_tx_t **slot, uint8_t *f, size_t len, bool ccmp, unsigned threshold)
{
    if (*slot || len < HEADER) {
        return 0;
    }
    // The threshold counts the entire MPDU including CCMP and FCS.
    size_t extra = STA_FCS + (ccmp ? 16 : 0);
    if (!threshold || len + extra <= threshold || (f[RA] & 1) || (f[ADDR3] & 1) ||
        (f[1] & (TO_DS | FROM_DS)) == (TO_DS | FROM_DS)) {
        return len;
    }
    size_t hdr = data_header_size(f);
    if (threshold < 256 || len > hdr + FRAGMENT_MAX_LLC || fragmented(f) ||
        (f[0] != FC_DATA && f[0] != FC_QOS_DATA) || (f[0] == FC_QOS_DATA && (f[HEADER] & ~7))) {
        return 0;
    }
    size_t end = threshold - extra;
    fragment_tx_t *t = malloc(sizeof(*t) + len - end);
    if (!t) {
        return 0;
    }
    t->chunk = end - hdr;
    t->offset = 0;
    t->left = len - end;
    memcpy(t->body, f + end, t->left);
    *slot = t;
    f[1] |= MORE_FRAG;
    return end;
}

size_t fragment_tx_next(fragment_tx_t **slot, uint8_t *f)
{
    fragment_tx_t *t = *slot;
    if (!t) {
        return 0;
    }
    size_t hdr = data_header_size(f);
    size_t n = t->left < t->chunk ? t->left : t->chunk;
    memcpy(f + hdr, t->body + t->offset, n);
    t->offset += n;
    t->left -= n;
    // The first MPDU acquired a sequence number at submission. Its low
    // nibble cannot overflow with a minimum threshold of 256 bytes.
    ++f[SEQUENCE];
    f[1] &= ~(PROTECTED | RETRY);
    if (!t->left) {
        f[1] &= ~MORE_FRAG;
        fragment_tx_clear(slot);
    }
    return hdr + n;
}
