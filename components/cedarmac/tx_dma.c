// SPDX-License-Identifier: MIT
#include "tx_dma.h"
#ifdef CONFIG_CEDARMAC_BT_COEX
#include "idf_coex.h"
#endif
#include "cedarmac_time.h"
#include "data_header.h"
#include "wmm.h"

#include <stdatomic.h>
#include <string.h>

enum {
    TX_ERROR_CLEAR = WMAC_TX_ERROR_CLEAR, TX_ERROR = WMAC_TX_ERROR,
    TX_DONE_CLEAR = WMAC_TX_DONE_CLEAR, TX_DONE = WMAC_TX_DONE,
    ACCESS = WMAC_TX_ACCESS, COMMAND = WMAC_TX_COMMAND, PHY = WMAC_TX_PHY,
#ifdef WMAC_LAYOUT_S3
    RATE = 0, PRIORITY = 4, HT_SIG = 8, HT_LENGTH = 24, RESPONSE = 28, DURATION = 32,
    PMD = 40, BA_HIGH = 44, BA_LOW = 48, BA_INFO = 60,
    SENT_US = 64, SENT_TICK = 68, ACKED = 72,
#else
    RATE = 0, ANTENNA = 4, HT_SIG = 8, HT_LENGTH = 12, DURATION = 16,
    PMD = 24, BA_HIGH = 28, BA_LOW = 32, BA_INFO = 44,
    SENT_US = 48, SENT_TICK = 52, ACKED = 56,
#endif
};

// Slots 0/2 are station control/data. AP traffic uses slot 0 alone,
// slot 1 alongside a station. ESP-NOW and raw TX share slot 3. Both
// register arrays run downwards.
static const unsigned slot[] = {
    [TXQ_CTRL] = 0, [TXQ_DATA] = 2,
#if defined(CONFIG_CEDARMAC_APSTA) || (defined(CONFIG_CEDARMAC_IDF_API) && !defined(CONFIG_CEDARMAC_STA_ONLY))
    [TXQ_AP] = 1,
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
    [TXQ_NOW] = 3,
#endif
};
static const uint32_t start_bits = 0xc0000000u;

static bool valid(const tx_frame_t *f)
{
    return f->payload && !((uintptr_t)f->payload & 3) && f->rate < 32 &&
           f->len >= 28 && f->len <= DMA_CAPACITY_MASK - TX_TAILROOM &&
           (f->payload[0] != 0x88 || f->len >= data_header_size(f->payload) + 4);
}

static void describe(mac_desc_t *desc, const tx_frame_t *frame, mac_desc_t *next, const uint32_t *prefix)
{
    unsigned length = frame->len;
    uint8_t *data = frame->payload;
    uint32_t flags = DMA_OWNED | (next ? 0 : DMA_END);
    if (prefix) {
        flags |= DMA_MEMBER_START;
        data -= TX_PREFIX;
        length += TX_PREFIX;
        memcpy(data, prefix, TX_PREFIX);
    }
    desc->buffer = data;
    desc->next = next;
    desc->control = flags | dma_counts(length + TX_TAILROOM, length);
}

#ifdef WMAC_LAYOUT_S3
// The rate for control frames around this one: the same DSSS or CCK rate,
// or the highest mandatory OFDM rate that is no faster.
static uint32_t response_rate(uint32_t rate)
{
    enum { OFDM_6M = 11, OFDM_24M = 9 };
    if (rate < 8) {
        return rate;
    }
    return rate >= TX_HT && (rate & 7) > 2 ? OFDM_24M : OFDM_6M;
}
#endif

static void launch(wmac_t *r, tx_dma_t *tx, tx_queue_t q, const tx_frame_t *f,
                   uint32_t access, bool wide, uint32_t length, unsigned slot_id, unsigned iface,
                   bool no_ack)
{
    const mac_desc_t *desc = &tx->head[q];
    bool aggregate = desc->next != NULL;
    uint32_t rate = f->rate;
    bool ht = rate >= TX_HT;
    unsigned command = COMMAND - 8 * slot[q];
    unsigned cfg = ACCESS - 8 * slot[q];
    unsigned phy = PHY - WMAC_TX_PHY_STRIDE * slot[q];

    // The first address is the wireless receiver. A multicast Ethernet
    // destination still needs the AP's ACK on a To-DS transmission.
    bool wait_ack = !no_ack && !(f->payload[4] & 1);
    uint32_t ack = aggregate ? 0x02200000u : tx_plcp0_flags(rate, wait_ack);
    uint32_t pointer = (uintptr_t)desc & 0xfffffu;
    uint32_t settings = length | (rate << 12);
    // On ESP32, protected IF1 transmissions need PLCP1 bit 23. With
    // both roles protected, IF0 selection for an IF1 key ends TX with
    // PMD 0x40c0 before the ACK wait.
    if ((f->payload[1] & 0x40) && !(f->payload[0] & 0x0c) && (q == TXQ_CTRL || q == TXQ_AP)) {
        // The original ESP32 uses selector 3 for software-sealed PMF.
        // Leave the CCMP header, encrypted body and MIC intact. ESP-NOW
        // uses a different queue and retains its own hardware key selector.
        settings |= 3u << 23;
    } else if (f->payload[1] & 0x40) {
        settings |= slot_id << 17;
        // Single-interface builds always use bank zero.
        if (WMAC_AP_INTERFACE) {
            settings |= iface << 23;
        }
    }
    if (ht) {
        settings |= 1u << 25;
    }

    WMAC_REG(r, cfg) = (WMAC_REG(r, cfg) & ~0x0f3fffffu) | access;
    WMAC_REG(r, command) = pointer | ack;
    WMAC_REG(r, phy + RATE) = settings;
#ifdef WMAC_LAYOUT_S3
    // One stream in both length words, for legacy frames too. Bit 5 selects
    // the default antenna. Nothing competes with Wi-Fi for the radio.
    WMAC_REG(r, phy + PRIORITY) = 0;
    WMAC_REG(r, phy + RESPONSE) = (1u << 22) | (response_rate(rate) << 6) | 0x20;
    WMAC_REG(r, phy + HT_LENGTH) = ((rate & 7) << 28) | (1u << 22) | length;
#else
    WMAC_REG(r, phy + ANTENNA) = 0x20;
#endif
    WMAC_REG(r, phy + DURATION) = ht ? tx_ht_duration(rate, aggregate) : 0;
    if (ht) {
        // One stream, mixed format, no sounding. SGI is encoded in rate bit 3.
        uint32_t sig = 0x07000000u | (length << 8) | (rate & 7);
        sig |= (uint32_t)wide << 7;
        sig |= (uint32_t)aggregate << 27;
        sig |= (rate & 8) << 28;
        WMAC_REG(r, phy + HT_SIG) = sig;
#ifndef WMAC_LAYOUT_S3
        WMAC_REG(r, phy + HT_LENGTH) = 0x50000u | length;
#endif
    }
#ifdef CONFIG_CEDARMAC_BT_COEX
    if (q == TXQ_CTRL || q == TXQ_DATA) {
        idf_coex_tx();
    }
#endif
    tx->busy[q] = true;
    atomic_thread_fence(memory_order_release);
    WMAC_REG(r, command) = pointer | ack | start_bits;
}

// The first MPDU owns a sequence number. New fragments keep it and
// retries only set the Retry bit, including on the final fragment.
static bool continuation(const uint8_t *f)
{
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    return (f[0] == 8 || f[0] == 0x88) && (f[22] & 15);
#else
    (void)f;
    return false;
#endif
}

bool tx_dma_start(wmac_t *mac, tx_dma_t *tx, tx_queue_t q, const tx_frame_t *frame,
                  const ht_link_t *link, unsigned attempt, uint32_t random)
{
    if ((unsigned)q > TXQ_DATA || tx->busy[q] || !valid(frame)) {
        return false;
    }
    if (attempt || q != TXQ_DATA || !continuation(frame->payload)) {
        tx_sequence(frame->payload, &tx->seq, attempt);
    }
    describe(&tx->head[q], frame, NULL, NULL);
    wmm_ac_t ac = WMM_BEST_EFFORT;
    if (q == TXQ_DATA && frame->payload[0] == 0x88) {
        ac = wmm_class(frame->payload[data_address_end(frame->payload)] & 15);
    }
    bool edca = q == TXQ_DATA;
#ifdef CONFIG_CEDARMAC_UAPSD
    if (q == TXQ_CTRL && frame->payload[0] == 0xc8 && frame->len >= 30) {
        ac = wmm_class(frame->payload[24] & 7);
        edca = true;
    }
#endif
    uint32_t access = tx_ac_access(edca ? link : NULL, ac, attempt, random);
    launch(mac, tx, q, frame, access, link->secondary != 0, frame->len, WMAC_PAIRWISE_SLOT, 0, false);
    return true;
}

static bool ap_valid(wmac_t *mac, const tx_frame_t *f, unsigned iface, unsigned key_slot)
{
    if (!valid(f)) {
        return false;
    }
    bool qos = f->payload[0] == 0x88;
    bool group = f->payload[4] & 1;
    if ((f->payload[1] & 3) == 3 && (!ap_data_direction(f->payload, false) ||
        (!qos && f->payload[0] != 8) || f->len < data_header_size(f->payload) + 4)) {
        return false;
    }
    if ((qos && (group || (f->payload[data_address_end(f->payload)] & ~(7 | WMM_EOSP)))) ||
        (!qos && f->rate >= TX_HT)) {
        return false;
    }
    if (f->payload[1] & 0x40) {
        size_t hdr = data_header_size(f->payload);
        bool mgmt = f->payload[0] == 0xa0 || f->payload[0] == 0xc0 || f->payload[0] == 0xd0;
        if (mgmt) {
            if (group || (f->payload[1] & 3) || f->len < hdr + 22 || f->payload[hdr + 3] != 0x20) {
                return false;
            }
        } else if ((!qos && f->payload[0] != 8) || f->len < hdr + 20 + data_min_body(f->payload) ||
                   !wmac_ap_key_enabled(mac, iface, key_slot) || group != (key_slot < WMAC_GROUP_KEYS) ||
                   (f->payload[hdr + 3] >> 6) != (group ? key_slot : 0)) {
            return false;
        }
    }
    return true;
}

bool tx_dma_ap(wmac_t *mac, tx_dma_t *tx, const tx_frame_t *f,
               unsigned iface, unsigned key_slot, bool wide, unsigned attempt, uint32_t random)
{
    if (tx->busy[TXQ_AP] || !ap_valid(mac, f, iface, key_slot)) {
        return false;
    }
    bool qos = f->payload[0] == 0x88;
    // Unicast QoS sequence numbers belong to the recipient and TID.
    // softap_next_tx assigned one before encryption. Only mark retries.
    if (attempt) {
        tx_sequence(f->payload, &tx->seq, attempt);
    } else if (!qos && !continuation(f->payload)) {
        uint16_t *next = &tx->seq.legacy;
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
        if (!iface) {
            next = &tx->virtual_legacy;
        }
#endif
        tx_assign_sequence(f->payload, next);
    }
    uint32_t access = qos ? wmm_access(f->payload[data_address_end(f->payload)] & 7, attempt, random)
                          : tx_access(NULL, attempt, random);
    describe(&tx->head[TXQ_AP], f, NULL, NULL);
    launch(mac, tx, TXQ_AP, f, access, wide && f->rate >= TX_HT, f->len,
           wmac_ap_index(iface, key_slot), iface, false);
    return true;
}

bool tx_dma_room(tx_packing_t *p, const tx_frame_t *last, const ht_link_t *link,
                 size_t capacity, size_t max_frame)
{
    // The MAC needs scratch space after every DMA payload. On the air
    // the same member needs delimiters and padding instead. Check both
    // limits before removing a packet from the network queue.
    if (last->len > max_frame || max_frame > 2040 || p->wire > DMA_CAPACITY_MASK) {
        return false;
    }
    tx_member_t member = tx_member_layout(last->len, 0, last->rate, link, false);
    size_t used = TX_PREFIX + ((last->len + 3) & ~(size_t)3) + TX_TAILROOM;
    if (!member.span || p->used > capacity || used + TX_PREFIX + max_frame + TX_TAILROOM > capacity - p->used ||
        p->wire + member.span + TX_DELIMITER + max_frame > DMA_CAPACITY_MASK) {
        return false;
    }
    p->used += used;
    p->wire += member.span;
    return true;
}

// Only AP aggregates need a receiver bank and a per-client key slot.
typedef struct {
    unsigned iface, key_slot;
} ap_selector_t;

static bool aggregate(wmac_t *mac, tx_dma_t *tx, mac_desc_t *tail, const tx_frame_t *frames,
                      unsigned count, const ht_link_t *link, bool retry, uint32_t random,
                      const ap_selector_t *ap)
{
    tx_queue_t queue = ap ? TXQ_AP : TXQ_DATA;
    if (!tail || !frames || !link || tx->busy[queue] || count < 2 || count > TX_BA_LIMIT) {
        return false;
    }
    uint32_t prefix[TX_BA_LIMIT][TX_PREFIX / 4];
    uint16_t first = 0;
    uint8_t tid = 0;
    unsigned length = 0;
    for (unsigned i = 0; i < count; ++i) {
        const tx_frame_t *f = &frames[i];
        if (!(ap ? ap_valid(mac, f, ap->iface, ap->key_slot) : valid(f)) || f->rate != frames[0].rate ||
            f->payload[0] != 0x88 || ((f->payload[1] ^ frames[0].payload[1]) & 0x40)) {
            return false;
        }
        if (ap && (!ap_data_direction(f->payload, false) ||
                   memcmp(f->payload + 4, frames[0].payload + 4, 6))) {
            return false;
        }
        // All members share one WMM sequence space. Never nest an
        // A-MSDU in this aggregate or mix TIDs, even in the same AC.
        uint8_t qos = f->payload[data_address_end(f->payload)];
        if (!i) {
            tid = qos & 7;
            // The AP assigns each recipient's sequence before encryption.
            first = ap ? (f->payload[22] >> 4) | ((unsigned)f->payload[23] << 4)
                       : tx->seq.qos[tid] - (retry ? count : 0);
        }
        if ((qos & 0x8f) != tid) {
            return false;
        }
        unsigned seq = (first + i) & 0xfff;
        if ((ap || retry) &&
            (f->payload[22] != (uint8_t)(seq << 4) || f->payload[23] != seq >> 4)) {
            return false;
        }
        tx_member_t member = tx_member_layout(f->len, seq, f->rate, link, i + 1 == count);
        if (!member.span || length + member.span > DMA_CAPACITY_MASK) {
            return false;
        }
        memcpy(prefix[i], member.prefix, TX_PREFIX);
        length += member.span;
    }
    // Assign sequence numbers only after the entire chain is valid.
    for (unsigned i = 0; i < count; ++i) {
        if (!ap) {
            tx_sequence(frames[i].payload, &tx->seq, retry);
        }
        mac_desc_t *d = i ? &tail[i - 1] : &tx->head[queue];
        describe(d, &frames[i], i + 1 == count ? NULL : &tail[i], prefix[i]);
    }
    uint32_t access = ap ? wmm_access(tid, retry, random)
                         : tx_ac_access(link, wmm_class(tid), retry, random);
    launch(mac, tx, queue, frames, access, link->secondary != 0, length,
           ap ? wmac_ap_index(ap->iface, ap->key_slot) : WMAC_PAIRWISE_SLOT, ap ? ap->iface : 0, false);
    return true;
}

bool tx_dma_aggregate(wmac_t *mac, tx_dma_t *tx, mac_desc_t *tail, const tx_frame_t *frames,
                      unsigned count, const ht_link_t *link, bool retry, uint32_t random)
{
    return aggregate(mac, tx, tail, frames, count, link, retry, random, NULL);
}

bool tx_dma_ap_aggregate(wmac_t *mac, tx_dma_t *tx, mac_desc_t *tail, const tx_frame_t *frames,
                         unsigned count, const ht_link_t *link, unsigned iface,
                         unsigned key_slot, uint32_t random)
{
    const ap_selector_t ap = {.iface = iface, .key_slot = key_slot};
    return aggregate(mac, tx, tail, frames, count, link, false, random, &ap);
}

static tx_events_t events(wmac_t *mac, uint32_t mask)
{
    tx_events_t e;
    e.done = WMAC_REG(mac, TX_DONE) & mask;
    e.errors = WMAC_REG(mac, TX_ERROR) & (mask | (mask << 16));
    return e;
}

tx_events_t tx_dma_events(wmac_t *mac)
{
    return events(mac, (1u << slot[TXQ_CTRL]) | (1u << slot[TXQ_DATA]));
}

tx_events_t tx_dma_ap_events(wmac_t *mac)
{
    return events(mac, 1u << slot[TXQ_AP]);
}

#ifdef CONFIG_CEDARMAC_ESPNOW
bool tx_dma_raw(wmac_t *mac, tx_dma_t *tx, const tx_frame_t *f, unsigned iface,
                bool system_sequence, bool no_ack, unsigned attempt, uint32_t random)
{
    if (tx->busy[TXQ_NOW] || !valid(f) || iface > WMAC_AP_INTERFACE ||
        (f->payload[1] & 0x40)) {
        return false;
    }
    if (system_sequence || attempt) {
        tx_sequence(f->payload, &tx->seq, attempt);
    }
    describe(&tx->head[TXQ_NOW], f, NULL, NULL);
    launch(mac, tx, TXQ_NOW, f, tx_access(NULL, attempt, random), false, f->len, 0, iface, no_ack);
    return true;
}

bool tx_dma_now(wmac_t *mac, tx_dma_t *tx, const tx_frame_t *f, unsigned iface,
                unsigned key_slot, unsigned attempt, uint32_t random)
{
    if (tx->busy[TXQ_NOW] || !valid(f) || iface > WMAC_AP_INTERFACE ||
        attempt > TX_NOW_RETRY_LIMIT || (attempt && (f->payload[4] & 1)) ||
        f->payload[0] != 0xd0 || (f->payload[1] & ~0x48)) {
        return false;
    }
    bool encrypted = f->payload[1] & 0x40;
    if (encrypted) {
        if (f->len < 32 || f->payload[27] != 0xe0 ||
            !wmac_now_key_matches(mac, iface, key_slot, f->payload + 4)) {
            return false;
        }
    } else if (key_slot != WMAC_NOW_CLEAR) {
        return false;
    }
    unsigned body = encrypted ? 32 : 24;
    if (f->len < body + 16 + 4 + (encrypted ? 8 : 0) ||
        memcmp(f->payload + body, "\x7f\x18\xfe\x34", 4)) {
        return false;
    }
    tx_sequence(f->payload, &tx->seq, attempt);
    describe(&tx->head[TXQ_NOW], f, NULL, NULL);
    // Preserve the initial access time. A unicast retry needs a fresh,
    // growing contention window instead of repeating a 0–3 slot burst.
    uint32_t access = attempt ? tx_contention(2, 4, 10, attempt, random) :
                                tx_access(NULL, 0, random);
    launch(mac, tx, TXQ_NOW, f, access, false, f->len,
           encrypted ? wmac_now_index(key_slot) : 0, iface, false);
    return true;
}

tx_events_t tx_dma_now_events(wmac_t *mac)
{
    return events(mac, 1u << slot[TXQ_NOW]);
}
#endif

#ifndef WMAC_LAYOUT_ESP32
// The queue keeps these times until its next transmission.
static void read_times(wmac_t *r, unsigned phy, tx_completion_t *out)
{
    uint32_t settings = WMAC_REG(r, phy + RATE);
    uint32_t us = WMAC_REG(r, phy + SENT_US);
    uint32_t split = WMAC_REG(r, phy + SENT_TICK);
    uint32_t ack = WMAC_REG(r, phy + ACKED);
    unsigned tick = split & 127, ack_tick = ack & 127, fine = (ack >> 7) & 0x7ff;
    // DSSS and CCK exchanges leave meaningless fractions. PMD bits 12-15
    // are zero only after a response.
    bool ofdm = (settings & (1u << 25)) || ((settings >> 12) & 31) >= 8;
    if (!ofdm || (out->pmd & 0xf000) || out->collision || out->timeout || tick >= 80 || ack_tick >= 80) {
        return;
    }
    if (fine > 1023) {
        fine = 2048 - fine;
    }
    // The ACK time's upper 18 bits share a register with the departure tick.
    uint32_t ack_us = (split & ~0x3fffu) | (ack >> 18);
    const uint64_t span = CEDARMAC_TIME_SPAN;
    out->sent = ((uint64_t)us * CEDARMAC_TIME_PER_US + tick * 8 + span - 5120) % span;
    out->acked = ((uint64_t)ack_us * CEDARMAC_TIME_PER_US + ack_tick * 8 + fine + span - 13312) % span;
    out->timed = true;
}
#endif

bool tx_dma_finish(wmac_t *r, tx_dma_t *tx, tx_queue_t q, tx_events_t e, tx_completion_t *out)
{
    if ((unsigned)q >= TXQ_COUNT) {
        return false;
    }
    uint32_t bit = 1u << slot[q];
    uint32_t errors = e.errors & (bit | (bit << 16));
    if (!(e.done & bit) && !errors) {
        return false;
    }
    *out = (tx_completion_t){.collision = errors & bit, .timeout = errors & (bit << 16)};
    if (e.done & bit) {
        unsigned phy = PHY - WMAC_TX_PHY_STRIDE * slot[q];
        if (tx->head[q].next) {
            out->ba_info = WMAC_REG(r, phy + BA_INFO);
            out->ba_low = WMAC_REG(r, phy + BA_LOW);
            out->ba_high = WMAC_REG(r, phy + BA_HIGH);
        }
        out->pmd = WMAC_REG(r, phy + PMD);
#ifndef WMAC_LAYOUT_ESP32
        read_times(r, phy, out);
#endif
        WMAC_REG(r, TX_DONE_CLEAR) = bit;
    }
    if (errors) {
        WMAC_REG(r, TX_ERROR_CLEAR) = errors;
        WMAC_REG(r, COMMAND - 8 * slot[q]) &= ~start_bits;
    }
    bool pending = tx->busy[q];
    tx->busy[q] = false;
    return pending;
}
