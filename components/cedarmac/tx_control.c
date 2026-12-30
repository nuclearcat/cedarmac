// SPDX-License-Identifier: MIT
#include "tx_control.h"
#include "data_header.h"
#include <assert.h>
#include <string.h>

// The IE carries half-Mbps units. Hardware assigns non-monotonic codes
// to OFDM rates, so list the actual codes in increasing speed order.
static const uint8_t legacy_half_mbps[TX_HT] = {
    [0] = 2, [1] = 4, [2] = 11, [3] = 22, // long-preamble DSSS/CCK
    [TX_OFDM_6] = 12, [15] = 18, [10] = 24, [14] = 36,
    [9] = 48, [13] = 72, [8] = 96, [12] = 108,
};

uint8_t tx_half_mbps(uint8_t code)
{
    static const uint8_t ht20[8] = {13, 26, 39, 52, 78, 104, 117, 130};
    if (code >= TX_HT && code < TX_HT + 8) {
        return ht20[code - TX_HT];
    }
    return code < TX_HT ? legacy_half_mbps[code] : 0;
}

uint16_t tx_rate_mask(uint8_t half_mbps)
{
    for (unsigned i = 0; half_mbps && i < TX_HT; ++i) {
        if (legacy_half_mbps[i] == half_mbps) {
            return 1u << i;
        }
    }
    return 0;
}

static unsigned symbol_bits(uint8_t code, bool wide)
{
    static const unsigned bits[][8] = {
        {26, 52, 78, 104, 156, 208, 234, 260},
        {54, 108, 162, 216, 324, 432, 486, 540},
    };
    return bits[wide][code & 7];
}

unsigned tx_tenths_mbps(uint8_t code, bool wide)
{
    // One spatial stream. Data bits per OFDM symbol divided by the
    // symbol duration (4.0 or 3.6 us), rounded to 100 kbit/s.
    if (code < TX_HT) {
        return tx_half_mbps(code) * 5;
    }
    if (code >= 32) {
        return 0;
    }
    unsigned duration = code & 8 ? 36 : 40;
    return (100 * symbol_bits(code, wide) + duration / 2) / duration;
}

uint32_t tx_airtime_us(uint8_t rate, bool wide, uint16_t wire_len)
{
    if (!wire_len || rate >= 32) {
        return 0;
    }
    unsigned bits = 8u * wire_len;
    if (rate < 8) {
        // CedarMAC uses the long DSSS/CCK preamble.
        unsigned half = tx_half_mbps(rate);
        return half ? 192 + (bits * 2 + half - 1) / half : 0;
    }
    bool ht = rate >= TX_HT;
    unsigned per_symbol = ht ? symbol_bits(rate, wide) : 2 * tx_half_mbps(rate);
    // SERVICE, one BCC encoder tail, and complete OFDM symbols.
    unsigned symbols = (16 + bits + 6 + per_symbol - 1) / per_symbol;
    unsigned tenths = ht && (rate & 8) ? 36 : 40;
    return (ht ? 36 : 20) + 6 + (symbols * tenths + 9) / 10;
}

tx_member_t tx_member_layout(uint16_t length, uint16_t seq, uint8_t code,
                             const ht_link_t *link, bool last)
{
    // The length includes the FCS. A final member has no trailing padding.
    if (code < TX_HT || code >= 32 || !(link->mcs & (1u << (code & 7))) ||
        length < 30 || length > 2040) {
        return (tx_member_t){0};
    }
    // Only the low eight sequence number bits belong here.
#ifdef TX_WIDE_PREFIX
    uint32_t prefix = length | ((uint32_t)(seq & 0xff) << 16);
#else
    uint32_t prefix = length | ((uint32_t)seq << 24);
#endif
    if (last) {
        return (tx_member_t){.prefix = {prefix}, .span = 4 + length};
    }
    // Round the peer's minimum MPDU start spacing up to whole delimiters.
    unsigned density = (link->ampdu_params >> 2) & 7;
    unsigned quarters = density ? 1u << (density - 1) : 0;
    unsigned numerator = quarters * 10 * symbol_bits(code, link->secondary != 0);
    unsigned divisor = 4 * 32 * (code & 8 ? 36 : 40);
    unsigned min_words = (numerator + divisor - 1) / divisor;
    unsigned words = 1 + (length + 3) / 4;
    unsigned empty = min_words > words ? min_words - words : 0;
    uint16_t span = 4 * (words + empty);
#ifdef TX_WIDE_PREFIX
    return (tx_member_t){.prefix = {prefix, empty}, .span = span};
#else
    return (tx_member_t){.prefix = {prefix | (empty << 12)}, .span = span};
#endif
}

uint32_t tx_ht_duration(uint8_t code, bool block_ack)
{
    // Reserve one SIFS and an ERP-OFDM ACK or compressed Block ACK.
    // MCS 0, 1-2, 3-7 map to 6, 12, 24 Mbps mandatory response rates.
    unsigned mcs = code & 7;
    unsigned bits = !mcs ? 24 : mcs < 3 ? 48 : 96;
    unsigned payload = 16 + (block_ack ? 32 : 14) * 8 + 6;
    unsigned us = 10 + 20 + 6 + 4 * ((payload + bits - 1) / bits);
    return us | us << 16;
}

uint8_t tx_basic_rate(uint16_t mask)
{
    uint8_t best = 0, min = UINT8_MAX;
    for (unsigned i = 0; i < TX_HT; ++i) {
        if ((mask & (1u << i)) && legacy_half_mbps[i] && legacy_half_mbps[i] < min) {
            best = i;
            min = legacy_half_mbps[i];
        }
    }
    return best; // A beacon without recognized rates falls back to 1 Mbps.
}

static uint8_t rate_at_most(uint16_t supported, uint8_t basic, unsigned limit)
{
    uint8_t best = basic;
    for (unsigned i = 0; i < TX_HT; ++i) {
        if ((supported & (1u << i)) && legacy_half_mbps[i] > legacy_half_mbps[best] &&
            legacy_half_mbps[i] <= limit) {
            best = i;
        }
    }
    return best;
}

static tx_rates_t legacy_chain(uint16_t supported, uint8_t basic, uint8_t first)
{
    return (tx_rates_t){.rate = {
        first,
        rate_at_most(supported, basic, legacy_half_mbps[first] / 2),
        rate_at_most(supported, basic, legacy_half_mbps[first] / 4),
        basic,
    }};
}

tx_rates_t tx_select_rates(uint16_t supported, uint8_t basic)
{
    // Start at up to 24 Mbps, with half and quarter speed fallbacks.
    if (basic >= TX_HT || !legacy_half_mbps[basic] || !(supported & (1u << basic))) {
        basic = tx_basic_rate(supported);
    }
    return legacy_chain(supported, basic, rate_at_most(supported, basic, 48));
}

tx_rates_t tx_ht_rates(uint8_t mcs, uint8_t target, tx_rates_t legacy)
{
    if (!mcs) {
        return legacy;
    }
    // Prefer the nearest supported MCS at or below the target. If the
    // AP only offers higher rates, try its lowest MCS. Keep legacy retries.
    unsigned best = 8, lower = 8;
    for (unsigned i = 0; i < 8; ++i) {
        if ((mcs & (1u << i)) && (best == 8 || i <= target)) {
            best = i;
        }
    }
    for (unsigned i = 0; i < best; ++i) {
        if ((mcs & (1u << i)) && (lower == 8 || i <= best / 2)) {
            lower = i;
        }
    }
    legacy.rate[0] = TX_HT + best;
    if (lower < 8) {
        legacy.rate[1] = TX_HT + lower;
    } else if (tx_half_mbps(legacy.rate[1]) > tx_half_mbps(legacy.rate[0])) {
        legacy.rate[1] = legacy.rate[2];
    }
    return legacy;
}

tx_rates_t tx_link_rates(const ht_link_t *link, uint8_t target, tx_rates_t legacy)
{
    tx_rates_t tx = tx_ht_rates(link->mcs, target, legacy);
    if (link->mcs && (link->secondary ? link->short40 : link->short20)) {
        tx.rate[0] |= 8; // MCS0-7 SGI are encoded as 0x18-0x1f
    }
    return tx;
}

unsigned tx_retry_limit(tx_rates_t rates)
{
    // Use the original rate family even while retrying at a legacy rate.
    return rates.rate[0] >= TX_HT ? TX_HT_RETRY_LIMIT : TX_RETRY_LIMIT;
}

uint8_t tx_attempt_rate(tx_rates_t rates, unsigned attempt, size_t wire_len)
{
    assert(attempt <= tx_retry_limit(rates));
    if (attempt == TX_HT_RETRY_LIMIT) {
        return rates.rate[TX_RETRY_LIMIT];
    }
    // A 1 KiB MPDU needs over 8 ms at 1 Mbps before contention and ACK.
    // For large HT data, repeat the AP-supported 6 Mbps fallback if it
    // is already in the retry chain. Other members can be waiting too.
    if (attempt == TX_RETRY_LIMIT && rates.rate[0] >= TX_HT && wire_len >= 1024 &&
        rates.rate[attempt] == TX_CCK_1 && rates.rate[attempt - 1] == TX_OFDM_6) {
        return TX_OFDM_6;
    }
    return rates.rate[attempt];
}

unsigned tx_sta_retry_limit(tx_rates_t rates)
{
    return rates.rate[0] >= TX_HT ? TX_STA_HT_RETRY_LIMIT : TX_RETRY_LIMIT;
}

uint8_t tx_sta_attempt_rate(tx_rates_t rates, unsigned attempt, size_t wire_len)
{
    assert(attempt <= tx_sta_retry_limit(rates));
    // Repeat the negotiated legacy fallback (normally 6 Mbps) before
    // the two final attempts. Keep the basic rate as the last resort.
    if (rates.rate[0] >= TX_HT && attempt >= TX_RETRY_LIMIT) {
        unsigned extra = TX_STA_HT_RETRY_LIMIT - TX_HT_RETRY_LIMIT;
        attempt = attempt < TX_RETRY_LIMIT + extra ? TX_RETRY_LIMIT - 1 : attempt - extra;
    }
    return tx_attempt_rate(rates, attempt, wire_len);
}

static int rate_step(tx_feedback_t *f, unsigned retries, bool acked)
{
    // Evaluate completed originals so a many-retry frame gets one vote.
    // Separate up/down thresholds keep isolated missed ACKs from causing
    // a rate change. Two exhausted frames trigger an earlier step down.
    ++f->frames;
    f->first_acks += acked && !retries;
    f->exhausted += !acked;
    if (f->frames < 32 && f->exhausted < 2) {
        return 0;
    }
    int step = f->exhausted >= 2 || f->first_acks < 20 ? -1 : f->first_acks >= 26 ? 1 : 0;
    *f = (tx_feedback_t){0};
    return step;
}

void tx_legacy_feedback(tx_feedback_t *f, uint16_t supported, tx_rates_t *rates,
                        unsigned retries, bool acked)
{
    int step = rate_step(f, retries, acked);
    if (!step) {
        return;
    }
    // Hardware codes are not ordered by speed. Choose the nearest
    // supported rate in the requested direction above the basic floor.
    uint8_t basic = rates->rate[TX_RETRY_LIMIT];
    uint8_t best = rates->rate[0];
    int current = tx_half_mbps(best);
    int nearest = UINT8_MAX;
    for (unsigned i = 0; i < TX_HT; ++i) {
        int speed = legacy_half_mbps[i];
        int delta = step * (speed - current);
        if ((supported & (1u << i)) && speed >= tx_half_mbps(basic) &&
            delta > 0 && delta < nearest) {
            best = i;
            nearest = delta;
        }
    }
    *rates = legacy_chain(supported, basic, best);
}

uint8_t tx_feedback(tx_feedback_t *f, uint8_t mask, uint8_t current,
                    unsigned retries, bool acked)
{
    int step = rate_step(f, retries, acked);
    if (step) {
        for (int mcs = current + step; mcs >= 0 && mcs <= 7; mcs += step) {
            if (mask & (1u << mcs)) {
                return mcs;
            }
        }
    }
    return current;
}

uint32_t tx_plcp0_flags(uint8_t code, bool unicast)
{
    // ESP32 mac_tx_set_plcp0 omits bit 22 for HT. Bit 24 waits for ACK.
    return (code >= TX_HT ? 0x00200000u : 0x00600000u) | (unicast ? 1u << 24 : 0);
}

bool tx_ba_acked(uint8_t tid, uint16_t seq, uint32_t info, uint32_t low, uint32_t high)
{
    // The bitmap starts at the peer's SSN, which may precede the burst.
    // Ignore mismatched TIDs and never infer receipt outside its 64 bits.
    unsigned offset = (seq - info) & 0xfff;
    if (tid >= 8 || ((info >> 12) & 15) != tid || offset >= 64) {
        return false;
    }
    return (offset < 32 ? low : high) & (1u << (offset & 31));
}

unsigned tx_ampdu_complete(tx_ampdu_t *a, tx_result_t result, uint32_t info,
                           uint32_t low, uint32_t high)
{
    _Static_assert(TX_BA_LIMIT <= 8, "one retry bit per A-MPDU member");
    a->in_flight = false;
    a->retry_mask = 0;
    if (result == TX_FAILED) {
        return 0;
    }
    // After an ACK timeout or queue error the bitmap may still describe
    // a previous exchange. Only trust it for a successful completion.
    unsigned count = 0;
    for (unsigned i = 0; i < a->count; ++i) {
        if (result == TX_ACKED && tx_ba_acked(a->tid, a->first_seq + i, info, low, high)) {
            ++count;
        } else {
            a->retry_mask |= 1u << i;
        }
    }
    if (count) {
        a->confirmed_tids |= 1u << a->tid;
    }
    a->acked += count;
    a->partial += count && count < a->count;
    a->missed += !count;
    a->misses = count ? 0 : a->misses + 1;
    return count;
}

uint8_t tx_ampdu_repeat_rate(const tx_ampdu_t *a, tx_rates_t rates, unsigned window,
                             uint32_t frame_epoch, uint32_t link_epoch)
{
    if (a->in_flight || a->repeated || frame_epoch != link_epoch || rates.rate[0] < TX_HT ||
        a->count < 2 || a->count > TX_BA_LIMIT || a->count > window ||
        a->misses >= TX_AMPDU_STOP || a->retry_mask != (1u << a->count) - 1u) {
        return 0;
    }
    // At the lowest MCS, the normal first fallback can already be legacy.
    // Stay at that MCS with the long guard interval for this one HT retry.
    return rates.rate[1] >= TX_HT ? rates.rate[1] : rates.rate[0] & ~8u;
}

unsigned tx_ampdu_retry(tx_ampdu_t *a, uint32_t frame_epoch, uint32_t link_epoch)
{
    if (frame_epoch != link_epoch) {
        a->retry_mask = 0;
    }
    if (!a->retry_mask) {
        return 0;
    }
    unsigned index = __builtin_ctz((unsigned)a->retry_mask);
    a->retry_mask &= a->retry_mask - 1;
    return index + 1;
}

tx_result_t tx_result(uint32_t pmd, bool queue_error, unsigned attempt, unsigned retry_limit,
                      uint32_t frame_epoch, uint32_t link_epoch)
{
    // ESP32 libpp lmacProcessTxComplete and lmacProcessTxError.
    unsigned status = (pmd >> 12) & 15;
    unsigned subcode = pmd & 255;
    if (!status && !queue_error) {
        return TX_ACKED;
    }
    // Retry missed ACKs and contention errors. Never replay a frame across a
    // key change, after an unknown hardware error or with an invalid key.
    bool recoverable = !status || status == 5 || (status == 4 && subcode >= 1 && subcode <= 5);
    return recoverable && attempt < retry_limit && frame_epoch == link_epoch
           ? TX_RETRY : TX_FAILED;
}

bool tx_clear_key_reply(const uint8_t *frame, size_t len)
{
    // Unprotected non-QoS data to the AP, LLC/SNAP EAPOL, Key packet.
    // Never fetch a possibly replaced hardware key for a protected retry.
    static const uint8_t eapol[] = {0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e};
    return len >= 24 + sizeof(eapol) + 4 + 4 && frame[0] == 8 && frame[1] == 1 &&
           !memcmp(frame + 24, eapol, sizeof(eapol)) && frame[33] == 3;
}

void tx_sequence(uint8_t *frame, tx_sequences_t *sequences, unsigned attempt)
{
    if (attempt) {
        // The sequence number, protected payload and packet number stay intact.
        frame[1] |= 0x08;
        return;
    }
    uint16_t *next = frame[0] == 0x88 ? &sequences->qos[frame[data_address_end(frame)] & 15]
                                      : &sequences->legacy;
    tx_assign_sequence(frame, next);
}

uint32_t tx_contention(unsigned aifsn, unsigned min, unsigned max,
                       unsigned attempt, uint32_t random)
{
    // ESP32 TX_CONFIG. Use a larger contention window after each miss.
    assert(min <= max && max <= 10);
    unsigned exponent = attempt < max - min ? min + attempt : max;
    unsigned backoff = random & ((1u << exponent) - 1);
    return (aifsn << 24) | (backoff << 12) | 0x3ff;
}

uint32_t tx_ac_access(const ht_link_t *data, wmm_ac_t ac, unsigned attempt, uint32_t random)
{
    if (!data) {
        return tx_contention(2, 2, 2, 0, random);
    }
    unsigned limit = data->mcs ? TX_STA_HT_RETRY_LIMIT : TX_RETRY_LIMIT;
    unsigned retry = attempt < limit ? attempt : limit;
    if (!data->mcs) {
        return tx_contention(3, 4, 10, retry, random);
    }
    // The AP can update contention parameters between attempts.
    wmm_edca_t p = data->edca[ac].aifsn ? data->edca[ac] : data->edca[WMM_BEST_EFFORT];
    return tx_contention(p.aifsn, p.cw_min, p.cw_max, retry, random);
}

uint32_t tx_access(const ht_link_t *data, unsigned attempt, uint32_t random)
{
    return tx_ac_access(data, WMM_BEST_EFFORT, attempt, random);
}

uint32_t noise_period_us(uint16_t beacon_tu)
{
    // Awake station. First whole beacon interval multiple exceeding 256 TU.
    uint32_t interval = (beacon_tu ? beacon_tu : 100u) * 1024u;
    return (262144u / interval + 1u) * interval;
}
