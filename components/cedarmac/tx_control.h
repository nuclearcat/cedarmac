// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ht.h"

// The ESP32 encodes PHY rates out of order. Masks use the hardware codes.
enum { TX_RETRY_LIMIT = 3, TX_HT_RETRY_LIMIT = TX_RETRY_LIMIT + 1, TX_HT = 0x10 };
enum { TX_STA_HT_RETRY_LIMIT = TX_HT_RETRY_LIMIT + 2 };
enum { TX_CCK_1 = 0, TX_OFDM_6 = 11, TX_OFDM_MASK = 0xff00 };
typedef struct {
    // The extra HT data attempt reuses the basic rate in the last slot.
    uint8_t rate[TX_RETRY_LIMIT + 1];
} tx_rates_t;

// Estimate one data PPDU, including PLCP and signal extension but
// excluding contention, interframe spacing and the receiver's response.
uint32_t tx_airtime_us(uint8_t rate, bool wide, uint16_t wire_len);
uint16_t tx_rate_mask(uint8_t half_mbps);
uint8_t tx_half_mbps(uint8_t code);
unsigned tx_tenths_mbps(uint8_t code, bool wide);
uint8_t tx_basic_rate(uint16_t mask);
tx_rates_t tx_select_rates(uint16_t supported, uint8_t basic);
tx_rates_t tx_ht_rates(uint8_t mcs, uint8_t target, tx_rates_t legacy);
tx_rates_t tx_link_rates(const ht_link_t *link, uint8_t target, tx_rates_t legacy);
unsigned tx_retry_limit(tx_rates_t rates);
uint8_t tx_attempt_rate(tx_rates_t rates, unsigned attempt, size_t wire_len);
// Station data can contend with a long train of AP frames after wake.
unsigned tx_sta_retry_limit(tx_rates_t rates);
uint8_t tx_sta_attempt_rate(tx_rates_t rates, unsigned attempt, size_t wire_len);
typedef struct {
    uint8_t frames, first_acks, exhausted;
} tx_feedback_t;
// Adapt a legacy retry chain within the peer's negotiated rate set.
void tx_legacy_feedback(tx_feedback_t *f, uint16_t supported, tx_rates_t *rates,
                        unsigned retries, bool acked);
// Returns the desired MCS for the next original frame.
uint8_t tx_feedback(tx_feedback_t *f, uint8_t mask, uint8_t current,
                    unsigned retries, bool acked);
uint32_t tx_plcp0_flags(uint8_t code, bool unicast);
// Match the ESP32 compressed Block ACK to one TID and sequence.
bool tx_ba_acked(uint8_t tid, uint16_t seq, uint32_t info, uint32_t low, uint32_t high);
// The pending mask has one bit per member of the in-flight aggregate.
enum { TX_BA_LIMIT = 8, TX_AMPDU_SLOW_DOWN = 3, TX_AMPDU_STOP = 8 };
// Each aggregate member starts with metadata that the MAC replaces by a
// delimiter on air. The ESP32-S3 and ESP32-C3 read a second word.
#if defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32C3)
#define TX_WIDE_PREFIX
enum { TX_PREFIX = 8 };
#else
enum { TX_PREFIX = 4 };
#endif
typedef struct {
    uint32_t prefix[TX_PREFIX / 4];
    uint16_t span;   // Member, delimiter and any required spacing
} tx_member_t;
tx_member_t tx_member_layout(uint16_t length, uint16_t seq, uint8_t code,
                             const ht_link_t *link, bool last);
uint32_t tx_ht_duration(uint8_t code, bool block_ack);

typedef enum { TX_ACKED, TX_RETRY, TX_FAILED } tx_result_t;
tx_result_t tx_result(uint32_t pmd, bool queue_error, unsigned attempt, unsigned retry_limit,
                      uint32_t frame_epoch, uint32_t link_epoch);
bool tx_clear_key_reply(const uint8_t *frame, size_t len);
typedef struct {
    bool in_flight, repeated;
    uint8_t tid, count, retry_mask, misses, confirmed_tids;
    uint16_t first_seq;
    unsigned sent, members, acked, partial, missed;
} tx_ampdu_t;
unsigned tx_ampdu_complete(tx_ampdu_t *a, tx_result_t result, uint32_t info,
                           uint32_t low, uint32_t high);
// A first attempt with no acknowledged members may be repeated as one
// aggregate. Return the long-GI HT retry rate or zero for single retries.
uint8_t tx_ampdu_repeat_rate(const tx_ampdu_t *a, tx_rates_t rates, unsigned window,
                             uint32_t frame_epoch, uint32_t link_epoch);
// One-based member index, in sequence order. Zero means nothing to retry.
unsigned tx_ampdu_retry(tx_ampdu_t *a, uint32_t frame_epoch, uint32_t link_epoch);
typedef struct {
    uint16_t legacy, qos[16];
} tx_sequences_t;
static inline void tx_assign_sequence(uint8_t *frame, uint16_t *next)
{
    frame[1] &= ~0x08;
    frame[22] = (*next & 15) << 4;
    frame[23] = *next >> 4;
    *next = (*next + 1) & 0xfff;
}

void tx_sequence(uint8_t *frame, tx_sequences_t *sequences, unsigned attempt);
uint32_t tx_contention(unsigned aifsn, unsigned min, unsigned max,
                       unsigned attempt, uint32_t random);
uint32_t tx_ac_access(const ht_link_t *link, wmm_ac_t ac, unsigned attempt, uint32_t random);
uint32_t tx_access(const ht_link_t *data, unsigned attempt, uint32_t random);
uint32_t noise_period_us(uint16_t beacon_tu);
