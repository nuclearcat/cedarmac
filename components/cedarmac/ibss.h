// SPDX-License-Identifier: MIT
#pragma once

#include "cedarmac_ibss.h"
#include "station.h"
#include "tx_control.h"

enum {
    IBSS_SURVEY_US = 1100000, IBSS_PEER_US = 10000000,
    IBSS_BEACON_TU = 100, IBSS_PEERS = 8,
};

typedef struct {
    uint8_t mac[6];
    int64_t expires_us;
    uint16_t last_seq[17];
} ibss_peer_t;

typedef struct {
    cedarmac_ibss_config_t config;
    cedarmac_ibss_status_t status;
    uint8_t mac[6], candidate[6], probe[6];
    ibss_peer_t peers[IBSS_PEERS];
    uint64_t offset_us;
    int64_t create_us, tbtt_us, beacon_us, probe_limit_us;
    bool last_beacon;
    uint32_t generation;
} ibss_t;

// The caller supplies an independent random seed for an unpinned creator.
bool ibss_init(ibss_t *s, const cedarmac_ibss_config_t *config, const uint8_t mac[6],
               const uint8_t seed[6], int64_t now);
cedarmac_ibss_status_t ibss_status(const ibss_t *s, int64_t now);
void ibss_tick(ibss_t *s, int64_t now, uint32_t random);
int64_t ibss_deadline(const ibss_t *s);

// Lengths include the FCS reservation. Consume a control frame only when
// the DMA slot is free. The caller frees each returned Ethernet allocation.
size_t ibss_control(ibss_t *s, int64_t now, uint8_t out[STA_MAX_TX]);
size_t ibss_encapsulate(const ibss_t *s, const uint8_t *eth, size_t len, uint8_t out[STA_MAX_TX]);
sta_ethernet_t ibss_receive(ibss_t *s, const uint8_t *f, size_t len, int64_t now);
// Only current, unicast data is eligible for retry. Counters describe
// completions reported by the MAC, not frames accepted into the queue.
tx_result_t ibss_tx_complete(ibss_t *s, const uint8_t *frame, uint32_t generation,
                             unsigned attempt, uint32_t pmd, bool error);
