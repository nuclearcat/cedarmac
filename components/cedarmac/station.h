// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "data_header.h"
#include "personal.h"
#include "candidates.h"
#include "channel_switch.h"
#include "roam.h"
#include "reports.h"
#ifdef CONFIG_CEDARMAC_MBO
#include "mbo.h"
#endif
#include "transition.h"
#include "ht.h"
#include "rx_ba.h"
#include "tx_ba.h"
#ifdef CONFIG_CEDARMAC_FRAGMENT
#include "fragment.h"
#endif
#ifdef CONFIG_CEDARMAC_WDS
#include "cedarmac_wds.h"
#endif

enum {
    STA_MAX_SSID = 32,
    STA_MAX_NETWORKS = 4,
    STA_SCAN_CHANNELS = 11,
    STA_MAX_CHANNEL = 13,
    STA_DEFAULT_CHANNELS = (1u << (STA_SCAN_CHANNELS + 1)) - 2u,
    STA_PASSIVE_DWELL_MS = 350,
    STA_ACTIVE_DWELL_MS = 120,
    STA_DEFAULT_LISTEN_INTERVAL = 10,
    STA_LINK_TIMEOUT_MS = 10000,
    STA_MAX_AID = 2007,
    STA_MAX_ETHERNET = 1514, // Ethernet II header + 1500-byte MTU
#ifdef CONFIG_CEDARMAC_WDS
    STA_MAX_TX = 32 + 1508 + 16 + 4, // Four addresses, QoS, LLC, CCMP and FCS
#else
    STA_MAX_TX = 1536 + 20,  // header, LLC/SNAP, MTU, FCS and maximum TKIP overhead
#endif
    STA_FCS = 4,
};

typedef enum {
    STA_SCANNING,
    STA_SCAN_WAIT, // No open dwell. The PHY may sleep until deadline_ms.
    STA_AUTHENTICATING,
    STA_ASSOCIATING,
    STA_SECURING,
    STA_ASSOCIATED,
} sta_phase_t;

typedef enum {
    STA_SCAN_PASSIVE,
    STA_SCAN_ACTIVE,   // Wildcard SSID
    STA_SCAN_DIRECTED, // Send the configured SSID
} sta_scan_mode_t;

typedef enum {
    STA_IDLE,
    STA_TUNE,
    STA_SWITCH_CHANNEL,
    STA_PROTECTED,
    STA_INCOMPATIBLE,
    STA_FOUND,
    STA_SEND_REQUEST,
    STA_HANDSHAKE,
    STA_KEY_FAILED,
    STA_REJECTED,
    STA_NO_RESPONSE,
    STA_RETRY_JOIN,
    STA_CONNECTED,
    STA_DISCONNECTED,
    STA_DATA,
} sta_event_t;

typedef bool (*sta_submit_t)(const uint8_t *frame, size_t len);
typedef struct {
    uint8_t *bytes;
    size_t len;
} sta_ethernet_t;
// One MPDU may carry several packets. The consumer owns each allocation.
typedef void (*sta_deliver_t)(sta_ethernet_t packet);
// Called once per accepted MPDU, including delayed releases and A-MSDUs.
typedef void (*sta_observe_t)(const uint8_t *frame, rx_phy_t phy);
#ifdef CONFIG_CEDARMAC_RX_BA_MULTI
enum { STA_RX_AGREEMENTS = 2 };
#else
enum { STA_RX_AGREEMENTS = 1 };
#endif

// Only delivered for a validated beacon from the current AP. A zero
// period means the TIM is missing or cannot be used to schedule sleep.
typedef struct {
    uint16_t interval_tu;
    uint8_t count, period;
    bool unicast, group;
} sta_tim_t;

// Each outbound agreement is independent of the AP's receive-side
// ADDBA request, even when both use the same TID.
#ifdef CONFIG_CEDARMAC_TX_BA_MULTI
enum { STA_TX_TIDS = 8 };
#else
enum { STA_TX_TIDS = 1 };
#endif

// Immutable entries and their strings and PMKs must outlive the station.
typedef struct {
    const char *ssid;
    uint8_t channel;
    personal_mode_t mode;
    const uint8_t *pmk;
} sta_network_t;

#if defined(CONFIG_CEDARMAC_MULTI_SCAN) && !defined(CONFIG_CEDARMAC_IDF_API)
#define CEDARMAC_SAVED_SCAN
#endif
typedef struct {
    const sta_network_t *list;
    uint8_t count, index, tried;
    bool fallback, apsta;
#ifdef CEDARMAC_SAVED_SCAN
    struct {
        sta_candidates_t reserve[STA_MAX_NETWORKS];
        uint16_t channels;
        uint8_t eligible, pending;
    } batch;
#endif
} sta_networks_t;

// A single initial key reply waiting for the control DMA slot.
typedef struct {
    uint8_t *frame;
    size_t len;
    int64_t until_ms;
} sta_key_reply_t;

typedef struct {
    uint8_t mac[6], bssid[6];
    bool reassociating, ft_enabled, fast_transition;
    uint8_t previous_ap[6];
    uint8_t ssid[STA_MAX_SSID];
    uint8_t ssid_len, configured_channel, channel, next_channel, rate;
    // A zero domain keeps the standalone profile's channel rules.
    uint16_t channels, probe_channels;
    uint8_t attempts;
    uint16_t reason;
    uint16_t supported_rates; // One bit per ESP32 legacy PHY code
    sta_scan_mode_t scan_mode;
    uint8_t scan_first_channel;
    bool strongest, sort_security, try_candidates, confirm_pending;
    uint8_t failure_retry_cnt, retries_left;
    sta_candidates_t candidates;
    sta_networks_t networks;
    bool shared_channel;
    channel_switch_t csa;
    roam_policy_t mobility;
    roam_scan_t roam;
    sta_rrm_t rrm;
    sta_btm_t btm;
#ifdef CONFIG_CEDARMAC_MBO
    sta_mbo_t mbo;
#endif
    bool scan_sleep;
    uint16_t scan_backoff_ms;
    bool probe_sent, joined_by_probe, retrying_sae;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    bool directed_result;
#endif
    bool scan_fallback, ht_enabled, allow_ht40, allow_sgi, disable_11b;
    uint8_t uapsd; // Requested WMM AC mask. Zero keeps legacy power saving.
    ht_link_t ht; // AP offer while joining, confirmed settings after association
    int64_t legacy_until_ms, ht20_until_ms;
    uint16_t listen_interval; // Beacon periods, fixed before association.
    uint32_t inactive_ms;
    uint16_t beacon_interval_tu, aid;
    uint32_t tx_epoch; // Invalidate pending retries across EAPOL and link loss
    unsigned ethernet_nomem; // Received MSDUs lost before the ESP-NETIF handoff
#ifdef CONFIG_CEDARMAC_FRAGMENT
    fragment_rx_t *fragment;
    unsigned reassembled;
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    uint16_t fragment_threshold;
    fragment_tx_t *tx_fragment;
#endif
    uint16_t last_seq[17]; // sixteen QoS TIDs and one non-QoS stream
    int64_t deadline_ms, retry_after_ms;
    personal_t *security;
    sa_query_t sa_query;
    uint64_t ap_clock; // Timestamp of the last validated beacon
    int64_t ap_check_ms; // Without PMF, data must arrive by then to keep the link
    sta_key_reply_t key_reply;
    sta_submit_t submit;
    sta_deliver_t deliver;
#ifdef CONFIG_CEDARMAC_WDS
    const cedarmac_wds_config_t *wds;
#endif
    sta_observe_t observe;
    void (*on_beacon)(sta_tim_t tim);
    void (*sync_clock)(uint64_t timestamp, int8_t rssi);
    rx_ba_config_t configure_ba;
    rx_ba_t ba[STA_RX_AGREEMENTS];
    tx_ba_t tx_ba[STA_TX_TIDS];
    sta_phase_t phase;
} station_t;

static inline bool sta_in_channels(uint16_t channels, unsigned channel)
{
    return channel && channel <= STA_MAX_CHANNEL && (channels & (1u << channel));
}

bool sta_init(station_t *sta, const uint8_t mac[6], const char *ssid, unsigned channel);
// Restrict all future station attempts to the active SoftAP channel.
bool sta_share_channel(station_t *sta, uint8_t channel);
bool sta_secure(station_t *sta, personal_mode_t mode, const uint8_t pmk[32], sta_submit_t submit);
// Configure an ordered list of Personal networks before the first scan.
bool sta_saved(station_t *sta, const sta_network_t *list, size_t count, bool fallback, bool apsta);
void sta_deinit(station_t *sta);
void sta_set_inactive(station_t *sta, uint16_t seconds);
// The radio task may cancel an optional scan wait. This never clears the
// security deadline enforced by probe generation and offer selection.
void sta_set_scan_sleep(station_t *sta, bool enabled);
// Includes the final confirmation dwell for signal-ranked joins.
bool sta_pass_complete(const station_t *sta, int64_t now_ms);
bool sta_channel_allowed(const station_t *sta, uint8_t channel);
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
bool sta_join_scanned(station_t *sta, const uint8_t *frame, size_t len, int8_t rssi, int64_t now);
#endif
// Only after a fresh matching offer on the target channel, with TX idle.
// As in join_offer, the frame excludes the FCS.
sta_event_t sta_reassociate(station_t *sta, const uint8_t *frame, size_t len,
                            uint8_t channel, int64_t now_ms);
// Zero channels means every primary permitted by the station profile.
bool sta_roam_start(station_t *sta, const uint8_t *target, uint16_t channels, int64_t now);
void sta_roam_reset(station_t *sta);
void sta_roam_signal(station_t *sta, int8_t rssi);
bool sta_roam_automatic(const station_t *sta, int64_t now);
void sta_roam_receive(station_t *sta, const uint8_t *f, size_t len, int8_t rssi, int64_t now);
sta_event_t sta_roam_step(station_t *sta, int64_t now, bool ready);
void sta_roam_ack(station_t *sta, bool acked, int64_t now);
bool sta_roam_null(const station_t *sta);
sta_event_t sta_roam_commit(station_t *sta, roam_scan_t *visit, int64_t now);
void sta_rrm_reset(station_t *sta);
static inline bool sta_mbo_pending(const station_t *s)
{
#ifdef CONFIG_CEDARMAC_MBO
    return s->phase == STA_ASSOCIATED && s->mbo.capable && s->mbo.config &&
           s->mbo.reported != s->mbo.config->revision;
#else
    (void)s;
    return false;
#endif
}
#ifdef CONFIG_CEDARMAC_MBO
void sta_mbo_step(station_t *s);
#endif
bool sta_rrm_request(station_t *sta, int64_t now, bool automatic);
void sta_rrm_step(station_t *sta, int64_t now, bool ready);
void sta_rrm_response(station_t *sta, const uint8_t *body, size_t len, int64_t now, int8_t rssi);
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
void sta_rrm_beacon(station_t *sta, uint64_t tsf, int8_t rssi, int64_t now);
#endif
void sta_btm_reset(station_t *sta);
bool sta_btm_query(station_t *sta, unsigned reason, const neighbor_list_t *list, int64_t now);
void sta_btm_request(station_t *sta, const uint8_t *body, size_t len, int64_t now);
sta_event_t sta_btm_step(station_t *sta, int64_t now, bool available, bool ready);
void sta_btm_ack(station_t *sta, bool acked);
sta_event_t sta_link_lost(station_t *sta, int64_t now_ms);
// Retune outside RX processing, with all DMA transmit slots idle.
sta_event_t sta_switched(station_t *sta, bool tuned, int64_t now_ms);
bool sta_tx_paused(const station_t *sta, int64_t now_ms);
sta_event_t sta_tick(station_t *sta, int64_t now_ms);
// Call once after STA_TUNE, with RX ready on the new channel. If the
// control queue is busy, keep listening for beacons for the full dwell.
bool sta_probe(station_t *sta, int64_t now_ms);
// Start during an idle gap. Hold new data until the response or timeout.
bool sta_start_tx_ba(station_t *sta, uint8_t tid, uint16_t next_seq, int64_t now_ms);
void sta_stop_tx_ba(station_t *sta, uint8_t tid);

static inline bool sta_rx_pending(const station_t *sta)
{
#ifdef CONFIG_CEDARMAC_FRAGMENT
    if (sta->fragment) {
        return true;
    }
#endif
    for (unsigned i = 0; i < STA_RX_AGREEMENTS; ++i) {
        if (sta->ba[i].window.queued) {
            return true;
        }
    }
    return false;
}

static inline uint8_t sta_tx_ba_active(const station_t *sta)
{
    uint8_t active = 0;
    for (unsigned tid = 0; tid < STA_TX_TIDS; ++tid) {
        if (sta->tx_ba[tid].state == BA_ACTIVE) {
            active |= 1u << tid;
        }
    }
    return active;
}

static inline bool sta_tx_ba_waiting(const station_t *sta)
{
    for (unsigned tid = 0; tid < STA_TX_TIDS; ++tid) {
        if (sta->tx_ba[tid].state == BA_WAIT) {
            return true;
        }
    }
    return false;
}

// RX and TX lengths include four FCS bytes. Hardware supplies the CRC.
// STA_DATA means at least one frame was passed to the delivery callback.
sta_event_t sta_receive(station_t *sta, const uint8_t *frame, size_t len, int64_t now_ms);
// RX hardware may have already verified and removed the CCMP MIC or TKIP ICV.
// Only call after a successful MAC integrity check and exact DMA length check.
sta_event_t sta_receive_hw(station_t *sta, const uint8_t *frame, size_t len,
                           int64_t now_ms, size_t stripped, rx_phy_t phy);
size_t sta_request(const station_t *sta, uint8_t out[STA_MAX_TX]);
size_t sta_null_data(const station_t *sta, uint8_t *out, bool power_save);
size_t sta_trigger(const station_t *sta, uint8_t *out);
// Return zero without consuming the second packet when the pair cannot
// share a single station MPDU.
size_t sta_amsdu_pair(const station_t *sta, const uint8_t *first, size_t a,
                      const uint8_t *second, size_t b, uint8_t out[STA_MAX_TX]);
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
size_t sta_next_fragment(station_t *sta, uint8_t out[STA_MAX_TX]);
#endif
size_t sta_encapsulate(station_t *sta, const uint8_t *ethernet, size_t len,
                       uint8_t out[STA_MAX_TX]);
