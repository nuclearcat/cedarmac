// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "tx_control.h"

int main(void)
{
    for (unsigned start = 0; start < 4096; ++start) {
        for (unsigned offset = 0; offset < 64; ++offset) {
            unsigned seq = (start + offset) & 4095;
            uint32_t low = offset < 32 ? 1u << offset : 0;
            uint32_t high = offset >= 32 ? 1u << (offset - 32) : 0;
            assert(tx_ba_acked(0, seq, start, low, high));
            assert(!tx_ba_acked(0, seq, start | 0x1000, low, high));
            assert(!tx_ba_acked(0, (seq + 1) & 4095, start, low, high));
            assert(!tx_ba_acked(0, (seq - 1) & 4095, start, low, high));
        }
        assert(!tx_ba_acked(0, (start + 64) & 4095, start, UINT32_MAX, UINT32_MAX));
        assert(!tx_ba_acked(0, (start - 1) & 4095, start, UINT32_MAX, UINT32_MAX));
    }
    puts("PASS  Compressed Block ACK bitmap across all 4096 starting sequences and both words");

    // A completion for the same SSN on a different TID acknowledges
    // nothing, even when the two priorities share an access category.
    for (unsigned tid = 0; tid < 8; ++tid) {
        for (unsigned reported = 0; reported < 16; ++reported) {
            tx_ampdu_t a = {.count = 3, .first_seq = 4095, .tid = tid};
            unsigned n = tx_ampdu_complete(&a, TX_ACKED, (reported << 12) | 4064, 1u << 31, 2);
            assert(n == (tid == reported ? 2 : 0));
            assert(a.retry_mask == (tid == reported ? 2 : 7));
            assert(a.confirmed_tids == (tid == reported ? 1u << tid : 0));
        }
    }
    assert(!tx_ba_acked(8, 0, 0x8000, 1, 0));
    puts("PASS  A-MPDU completion requires the matching TID across sequence and bitmap wrap");

    // Cover every selective retry mask. Cross both the sequence and
    // the hardware bitmap word boundary in the same aggregate.
    for (unsigned width = 2; width <= TX_BA_LIMIT; ++width) {
        for (unsigned bits = 0; bits < (1u << width); ++bits) {
            tx_ampdu_t a = {.count = width, .first_seq = 4095, .in_flight = true};
            unsigned acked = tx_ampdu_complete(&a, TX_ACKED, 4095 - 31, bits << 31, bits >> 1);
            assert(!a.in_flight && acked == (unsigned)__builtin_popcount(bits));
            tx_rates_t rates = {{31, 19, 11, 0}};
            assert(tx_ampdu_repeat_rate(&a, rates, width, 3, 3) == (bits ? 0 : 19));
            assert(!tx_ampdu_repeat_rate(&a, rates, width - 1, 3, 3));
            assert(!tx_ampdu_repeat_rate(&a, rates, width, 3, 4));
            a.repeated = true;
            assert(!tx_ampdu_repeat_rate(&a, rates, width, 3, 3));
            assert(a.acked == acked && a.partial == (acked && acked < width) && a.missed == !acked);
            for (unsigned i = 0; i < width; ++i) {
                if (!(bits & (1u << i))) {
                    assert(tx_ampdu_retry(&a, 3, 3) == i + 1);
                }
            }
            assert(!tx_ampdu_retry(&a, 3, 3));
        }
    }
    tx_ampdu_t loss = {.count = TX_BA_LIMIT};
    for (unsigned i = 1; i <= TX_AMPDU_STOP; ++i) {
        assert(!tx_ampdu_complete(&loss, TX_RETRY, 0, 255, 0)); // stale bitmap after lost BA
        assert(loss.misses == i && tx_ampdu_retry(&loss, 9, 9) == 1);
        assert(!tx_ampdu_retry(&loss, 9, 10) && !loss.retry_mask); // intervening EAPOL
    }
    tx_ampdu_t all = {.count = 8, .retry_mask = 255};
    tx_rates_t slow = {{24, 11, 11, 0}};
    assert(tx_ampdu_repeat_rate(&all, slow, 8, 9, 9) == TX_HT);
    all.misses = TX_AMPDU_STOP;
    assert(!tx_ampdu_repeat_rate(&all, slow, 8, 9, 9));
    all.misses = 1;
    all.in_flight = true;
    assert(!tx_ampdu_repeat_rate(&all, slow, 8, 9, 9));
    all.in_flight = false;
    tx_rates_t legacy_only = {{9, 10, 11, 0}};
    assert(!tx_ampdu_repeat_rate(&all, legacy_only, 8, 9, 9));
    // Lost first bitmap, then a partial response to the one whole retry.
    all.first_seq = 4093;
    all.in_flight = all.repeated = true;
    assert(tx_ampdu_complete(&all, TX_ACKED, 4093, 0x77, 0) == 6);
    assert(!all.misses && all.retry_mask == 0x88);
    assert(!tx_ampdu_repeat_rate(&all, slow, 8, 9, 9));
    assert(tx_ampdu_retry(&all, 9, 9) == 4);
    assert(tx_ampdu_retry(&all, 9, 9) == 8);
    assert(!tx_ampdu_retry(&all, 9, 9));
    assert(tx_ampdu_complete(&loss, TX_ACKED, 0, 255, 0) == TX_BA_LIMIT && !loss.misses);
    assert(!tx_ampdu_complete(&loss, TX_FAILED, 0, 0, 0) && !loss.retry_mask);
    puts("PASS  TX aggregate selective retries for two to eight members, stale bitmap and key rollover");

    ht_link_t link = {.mcs = 255, .secondary = 3};
    tx_member_t first = tx_member_layout(94, 4095, 0x15, &link, false);
    tx_member_t last = tx_member_layout(94, 4096, 0x15, &link, true);
    assert(first.span + last.span == 198 && first.prefix[0] == 0xff00005e && last.prefix[0] == 94);
    assert(!tx_member_layout(94, 1, 9, &link, false).span);
    assert(!tx_member_layout(26, 1, 0x10, &link, false).span);
    assert(!tx_member_layout(2041, 1, 0x10, &link, true).span);
    link.ampdu_params = 7 << 2;
    first = tx_member_layout(94, 256, 0x1f, &link, false); // 16 us at 150 Mbps
    last = tx_member_layout(94, 257, 0x1f, &link, true);
    assert(first.span + last.span == 398 && first.prefix[0] == (50 << 12) + 94);
    assert(last.prefix[0] == 0x0100005e && last.span == 98);
    for (unsigned len = 30; len <= 1556; ++len) {
        for (unsigned density = 0; density < 8; ++density) {
            link.ampdu_params = density << 2;
            unsigned bytes = density ? (150 * (1 << (density - 1)) + 31) / 32 : 0;
            first = tx_member_layout(len, 512, 0x1f, &link, false);
            unsigned start = first.span;
            assert(start >= len + 4 && start >= bytes && !(start & 3));
            assert(start < len + 8 || start < bytes + 4);
            assert((first.prefix[0] & 4095) == len && start + 1560 <= 4095);
            assert(start == 4 * ((len + 3) / 4 + 1 + ((first.prefix[0] >> 12) & 127)));
            last = tx_member_layout(len, 512, 0x1f, &link, true);
            assert(last.span == 4 + len && last.prefix[0] == len);
        }
    }
    assert(tx_ht_duration(0x16, false) == 0x002c002c);
    assert(tx_ht_duration(0x15, true) == 0x00300030);
    assert(tx_ht_duration(0x10, true) == 0x00540054);
    puts("PASS  ESP32 A-MPDU lengths, final padding, sequence wrap, MPDU density and ACK duration");

    // Convert beacon rates in units of 500 kbit/s to the chip's rate codes.
    assert(!tx_rate_mask(0) && !tx_rate_mask(127));
    assert(tx_rate_mask(2) == 1 && tx_rate_mask(12) == (1u << 11));
    assert(tx_rate_mask(48) == (1u << 9) && tx_rate_mask(108) == (1u << 12));
    assert(tx_half_mbps(2) == 11 && tx_half_mbps(12) == 108 && !tx_half_mbps(32));
    assert(tx_basic_rate(0) == 0);
    assert(tx_basic_rate(tx_rate_mask(96) | tx_rate_mask(12)) == 11);

    uint16_t rates = tx_rate_mask(2) | tx_rate_mask(12) | tx_rate_mask(24) |
                     tx_rate_mask(48) | tx_rate_mask(108);
    tx_rates_t tx = tx_select_rates(rates, 0);
    assert(tx.rate[0] == 9 && tx.rate[1] == 10 && tx.rate[2] == 11 && tx.rate[3] == 0);
    tx = tx_select_rates(15, 0); // 11b only
    assert(tx.rate[0] == 3 && tx.rate[1] == 2 && tx.rate[2] == 1 && tx.rate[3] == 0);
    tx = tx_select_rates(rates, 10); // 12 Mbps basic
    assert(tx.rate[0] == 9 && tx.rate[1] == 10 && tx.rate[2] == 10 && tx.rate[3] == 10);
    tx = tx_select_rates(tx_rate_mask(12), UINT8_MAX);
    assert(tx.rate[0] == 11 && tx.rate[3] == 11);
    tx = tx_select_rates(0, 0);
    assert(!tx.rate[0] && !tx.rate[1] && !tx.rate[2] && !tx.rate[3]);

    // Check every combination of advertised legacy rates and basic floor.
    for (unsigned mask = 1; mask < 4096; ++mask) {
        uint16_t supported = (mask & 15) | ((mask & ~15u) << 4);
        for (unsigned basic = 0; basic < 16; ++basic) {
            if (!(supported & (1u << basic))) {
                continue;
            }
            tx = tx_select_rates(supported, basic);
            assert(tx.rate[TX_RETRY_LIMIT] == basic);
            assert(tx_half_mbps(tx.rate[0]) <= 48 || tx.rate[0] == basic);
            for (unsigned j = 0; j <= TX_RETRY_LIMIT; ++j) {
                assert(supported & (1u << tx.rate[j]));
                assert(!j || tx_half_mbps(tx.rate[j]) <= tx_half_mbps(tx.rate[j - 1]));
            }
            tx_feedback_t history = {0};
            for (unsigned step = 0; step < 2 * TX_HT; ++step) {
                unsigned initial = tx_half_mbps(tx.rate[0]);
                bool up = step < TX_HT;
                unsigned nearest = up ? 255 : 0;
                for (unsigned i = 0; i < TX_HT; ++i) {
                    unsigned speed = tx_half_mbps(i);
                    if ((supported & (1u << i)) && speed >= tx_half_mbps(basic) &&
                        (up ? speed > initial && speed < nearest : speed < initial && speed > nearest)) {
                        nearest = speed;
                    }
                }
                for (unsigned n = 0; n < (up ? 32 : 2); ++n) {
                    tx_legacy_feedback(&history, supported, &tx, up ? 0 : 3, up);
                }
                unsigned expected = (nearest && nearest != 255) ? nearest : initial;
                assert(tx_half_mbps(tx.rate[0]) == expected);
                assert(!history.frames && tx.rate[TX_RETRY_LIMIT] == basic);
                for (unsigned j = 0; j <= TX_RETRY_LIMIT; ++j) {
                    assert(supported & (1u << tx.rate[j]));
                    assert(!j || tx_half_mbps(tx.rate[j]) <= tx_half_mbps(tx.rate[j - 1]));
                }
            }
        }
    }
    puts("PASS  Legacy feedback and fallback at every advertised rate set and basic floor");
    assert(tx_result(0x011c0000, false, 0, TX_RETRY_LIMIT, 1, 1) == TX_ACKED);
    assert(tx_result(0x5064, false, 0, TX_RETRY_LIMIT, 1, 1) == TX_RETRY);
    assert(tx_result(0x4002, false, 1, TX_RETRY_LIMIT, 1, 1) == TX_RETRY);
    assert(tx_result(0, true, 2, TX_RETRY_LIMIT, 1, 1) == TX_RETRY);
    assert(tx_result(0x40c0, true, 0, TX_RETRY_LIMIT, 1, 1) == TX_FAILED);
    assert(tx_result(0xf000, false, 0, TX_RETRY_LIMIT, 1, 1) == TX_FAILED);
    assert(tx_result(0x5000, false, TX_RETRY_LIMIT, TX_RETRY_LIMIT, 1, 1) == TX_FAILED);
    assert(tx_result(0x5000, false, 0, TX_RETRY_LIMIT, 1, 2) == TX_FAILED);
    assert(tx_result(0, true, 0, TX_RETRY_LIMIT, UINT32_MAX, 0) == TX_FAILED);
    uint8_t key[40] = {8, 1, [24] = 0xaa, 0xaa, 3, [30] = 0x88, 0x8e, 2, 3};
    for (size_t size = 0; size < sizeof(key); ++size) {
        assert(!tx_clear_key_reply(key, size));
    }
    assert(tx_clear_key_reply(key, sizeof(key)));
    for (unsigned i = 0; i < sizeof(key); ++i) {
        key[i] ^= 0x40;
        bool fixed = i <= 1 || (i >= 24 && i <= 31) || i == 33;
        assert(tx_clear_key_reply(key, sizeof(key)) != fixed);
        key[i] ^= 0x40;
    }
    puts("PASS  MAC retries recognize only unprotected EAPOL-Key replies in the control slot");

    uint8_t frame[100] = {0x08, 0x41}, expected[sizeof(frame)];
    memset(frame + 24, 0xab, sizeof(frame) - 24);
    tx_sequences_t next = {.legacy = 4095};
    tx_sequence(frame, &next, 0);
    assert(next.legacy == 0 && frame[22] == 0xf0 && frame[23] == 0xff);
    memcpy(expected, frame, sizeof(frame));
    expected[1] |= 8;
    for (unsigned retry = 1; retry <= TX_RETRY_LIMIT; ++retry) {
        tx_sequence(frame, &next, retry);
        assert(next.legacy == 0 && !memcmp(frame, expected, sizeof(frame)));
    }
    tx_sequence(frame, &next, 0);
    assert(next.legacy == 1 && frame[1] == 0x41 && !frame[22] && !frame[23]);
    frame[0] = 0x88;
    for (unsigned tid = 0; tid < 16; ++tid) {
        frame[24] = tid;
        tx_sequence(frame, &next, 0);
        tx_sequence(frame, &next, 1);
        assert(!frame[22] && !frame[23] && next.qos[tid] == 1);
        memcpy(expected, frame, sizeof(frame));
        tx_sequence(frame, &next, TX_HT_RETRY_LIMIT);
        assert(next.qos[tid] == 1 && !memcmp(expected, frame, sizeof(frame)));
        tx_sequence(frame, &next, 0);
        assert(frame[22] == 16 && !frame[23] && next.qos[tid] == 2);
    }
    assert(next.legacy == 1);
    ht_link_t be = {0};
    assert(tx_access(NULL, 0, UINT32_MAX) == 0x020033ff);
    assert(tx_access(&be, 0, 0) == 0x030003ff);
    assert(tx_access(&be, 0, UINT32_MAX) == 0x0300f3ff);
    assert(tx_access(&be, 1, UINT32_MAX) == 0x0301f3ff);
    assert(tx_access(&be, UINT32_MAX, UINT32_MAX) == 0x0307f3ff);
    be = (ht_link_t){.mcs = 255, .edca[WMM_BEST_EFFORT] = {5, 5, 6}};
    assert(tx_access(&be, 0, UINT32_MAX) == 0x0501f3ff);
    assert(tx_access(&be, 3, UINT32_MAX) == 0x0503f3ff);
    assert(tx_access(&be, TX_HT_RETRY_LIMIT, UINT32_MAX) == 0x0503f3ff);
    be.edca[WMM_BEST_EFFORT].cw_max = 10;
    assert(tx_access(&be, TX_HT_RETRY_LIMIT, UINT32_MAX) == 0x051ff3ff);
    assert(tx_plcp0_flags(0, false) == 0x00600000);
    assert(tx_plcp0_flags(12, true) == 0x01600000);
    assert(tx_plcp0_flags(16, true) == 0x01200000);
    assert(tx_plcp0_flags(23, false) == 0x00200000);
    assert(tx_half_mbps(16) == 13 && tx_half_mbps(19) == 52 && tx_half_mbps(23) == 130);
    tx_rates_t legacy = tx_select_rates(rates, 0);
    for (unsigned mask = 0; mask < 256; ++mask) {
        for (unsigned target = 0; target < 8; ++target) {
            tx = tx_ht_rates(mask, target, legacy);
            assert((tx.rate[0] >= TX_HT) == !!mask && tx.rate[3] == 0);
            for (unsigned i = 0; i < 4; ++i) {
                unsigned code = tx.rate[i];
                assert(code < TX_HT + 8);
                assert(code >= TX_HT ? mask & (1u << (code - TX_HT)) : rates & (1u << code));
                assert(!i || tx_half_mbps(code) <= tx_half_mbps(tx.rate[i - 1]));
            }
        }
    }
    tx = tx_ht_rates(255, 3, legacy);
    assert(tx.rate[0] == 19 && tx.rate[1] == 17 && tx.rate[2] == 11 && tx.rate[3] == 0);
    puts("PASS  HT20 MCS masks, mixed-rate retries, PLCP0 and WMM contention");
    for (unsigned i = 0; i <= TX_RETRY_LIMIT; ++i) {
        assert(tx_attempt_rate(legacy, i, 1554) == legacy.rate[i]);
        assert(tx_attempt_rate(tx, i, 1023) == tx.rate[i]);
        assert(tx_attempt_rate(tx, i, 1024) == (i == TX_RETRY_LIMIT ? 11 : tx.rate[i]));
        assert(tx_attempt_rate(tx, i, 1554) == (i == TX_RETRY_LIMIT ? 11 : tx.rate[i]));
    }
    tx_rates_t cck = tx_ht_rates(255, 7, tx_select_rates(15, 0));
    assert(tx_attempt_rate(cck, TX_RETRY_LIMIT, 1554) == 0);
    tx_rates_t basic2 = tx_ht_rates(255, 7, tx_select_rates(rates | tx_rate_mask(4), 1));
    assert(tx_attempt_rate(basic2, TX_RETRY_LIMIT, 1554) == 1);
    puts("PASS  Large HT data retries keep 6 Mbps only when selected from advertised rates");
    assert(tx_sta_retry_limit(legacy) == 3 && tx_sta_retry_limit(tx) == 6);
    const uint8_t small[] = {19, 17, 11, 11, 11, 0, 0};
    const uint8_t large[] = {19, 17, 11, 11, 11, 11, 0};
    for (unsigned i = 0; i <= tx_sta_retry_limit(tx); ++i) {
        assert(tx_sta_attempt_rate(tx, i, 1023) == small[i]);
        assert(tx_sta_attempt_rate(tx, i, 1554) == large[i]);
        assert(tx_sta_attempt_rate(cck, i, 1554) != TX_OFDM_6);
        if (i <= tx_sta_retry_limit(legacy)) {
            assert(tx_sta_attempt_rate(legacy, i, 1554) == legacy.rate[i]);
        }
        assert(tx_result(0x5000, false, i, tx_sta_retry_limit(tx), 1, 1) ==
               (i == TX_STA_HT_RETRY_LIMIT ? TX_FAILED : TX_RETRY));
        assert(tx_result(0x5000, false, i, tx_sta_retry_limit(tx), 1, 2) == TX_FAILED);
    }
    assert(tx_access(&be, TX_STA_HT_RETRY_LIMIT, UINT32_MAX) == 0x053ff3ff);
    puts("PASS  Station HT retries extend the negotiated fallback up to the AP's WMM limit");
    assert(tx_retry_limit(legacy) == 3 && tx_retry_limit(tx) == 4);
    assert(tx_attempt_rate(tx, 4, 1554) == 0 && tx_attempt_rate(basic2, 4, 194) == 1);
    assert(tx_result(0x5000, false, 3, tx_retry_limit(legacy), 2, 2) == TX_FAILED);
    assert(tx_result(0x5000, false, 3, tx_retry_limit(tx), 2, 2) == TX_RETRY);
    assert(tx_result(0x5000, false, 3, tx_retry_limit(tx), 2, 3) == TX_FAILED);
    assert(tx_result(0xe000, false, 3, tx_retry_limit(tx), 2, 2) == TX_FAILED);
    assert(tx_result(0x5000, false, 4, tx_retry_limit(tx), 2, 2) == TX_FAILED);
    assert(tx_result(0, false, 4, tx_retry_limit(tx), 2, 2) == TX_ACKED);
    puts("PASS  One extra HT recovery keeps the original sequence and stops at key changes");
    assert(tx_airtime_us(TX_CCK_1, false, 100) == 992);
    assert(tx_airtime_us(3, false, 100) == 265);
    assert(tx_airtime_us(TX_OFDM_6, false, 100) == 166);
    assert(tx_airtime_us(0x17, false, 100) == 58);
    assert(tx_airtime_us(0x1f, false, 100) == 57);
    assert(tx_airtime_us(0x17, true, 100) == 50);
    assert(!tx_airtime_us(5, false, 100) && !tx_airtime_us(32, false, 100));
    assert(!tx_airtime_us(TX_HT, false, 0));
    puts("PASS  Estimated PHY airtime for DSSS, OFDM and mixed HT with both guard intervals");
    assert(tx_tenths_mbps(2, true) == 55 && tx_tenths_mbps(0x17, false) == 650);
    assert(tx_tenths_mbps(0x1f, false) == 722 && tx_tenths_mbps(0x1f, true) == 1500);
    assert(tx_tenths_mbps(0x18, true) == 150 && tx_tenths_mbps(0x10, true) == 135);
    assert(tx_tenths_mbps(0x17, true) == 1350 && !tx_tenths_mbps(0xff, false));
    be.short20 = true;
    tx = tx_link_rates(&be, 7, legacy);
    assert(tx.rate[0] == 0x1f && tx.rate[1] == 0x13);
    be.secondary = 3;
    assert(tx_link_rates(&be, 7, legacy).rate[0] == 0x17);
    be.short40 = true;
    assert(tx_link_rates(&be, 7, legacy).rate[0] == 0x1f);
    puts("PASS  HT20/40 rates, per-bandwidth short guard interval and long GI retries");
    tx_feedback_t feedback = {0};
    for (unsigned first = 0; first <= 32; ++first) {
        for (unsigned i = 0; i < 32; ++i) {
            unsigned next_rate = tx_feedback(&feedback, 0xa9, 3, i >= first, true);
            assert(next_rate == (i < 31 ? 3 : first < 20 ? 0 : first >= 26 ? 5 : 3));
        }
        assert(!feedback.frames);
    }
    assert(tx_feedback(&feedback, 255, 1, 3, false) == 1);
    assert(tx_feedback(&feedback, 255, 1, 3, false) == 0);
    assert(tx_feedback(&feedback, 255, 0, 3, false) == 0);
    assert(tx_feedback(&feedback, 255, 0, 3, false) == 0 && !feedback.exhausted);
    for (unsigned i = 0; i < 32; ++i) {
        assert(tx_feedback(&feedback, 255, 7, 0, true) == 7);
    }
    puts("PASS  MCS changes honor sparse masks, retry thresholds and boundaries");
    assert(noise_period_us(100) == 307200 && noise_period_us(0) == 307200);
    assert(noise_period_us(128) == 393216 && noise_period_us(300) == 307200);
    for (unsigned n = 1; n <= UINT16_MAX; ++n) {
        uint32_t us = noise_period_us(n);
        assert(us > 262144 && us % (n * 1024u) == 0 && us <= 262144 + n * 1024u);
    }
    puts("PASS  Legacy rates, fallback, TX status and beacon-based noise timing");
}
