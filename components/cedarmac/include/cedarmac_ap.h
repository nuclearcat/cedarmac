// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// A snapshot of one live SoftAP association. No addresses or packet data.
typedef struct {
    uint32_t association;
    uint32_t accepted, buffered, deferred, dropped_full, no_memory, source_left;
    uint32_t tim_beacons, polls, poll_releases;
#ifdef CONFIG_CEDARMAC_FRAGMENT
    uint32_t reassembled;
#endif
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    uint32_t uapsd_triggers, uapsd_releases, uapsd_nulls;
    uint8_t uapsd; // Delivery AC mask in WMM QoS Info order.
#endif
    uint32_t attempts, retries, acked, failed, tx_errors;
    uint8_t depth, peak;
    bool asleep, in_flight;
    uint32_t group_generation; // Successful group key changes since AP start. Zero on open APs.
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    uint32_t tx_ampdu, tx_ba_acked; // Aggregate members submitted and confirmed by Block ACK.
    uint8_t tx_ba_active, tx_ba_confirmed;
#endif
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    uint32_t rx_ampdu; // Aggregate members delivered to Ethernet on this association.
    uint8_t rx_ba_active, rx_ba_received; // Current agreements and delivered members by TID.
#endif
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    uint32_t limit_kbps, limited; // Ethernet rate cap (zero = off) and packets dropped at admission.
    uint64_t airtime_us; // Estimated unicast data PPDU time, including retry attempts.
#endif
} cedarmac_ap_stats_t;
