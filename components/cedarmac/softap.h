// SPDX-License-Identifier: MIT
#pragma once

#include "station.h"
#include "tx_control.h"
#include "wmac.h"
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
#include "link_quality.h"
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
#include "cedarmac_ap.h"
#endif

enum {
    SOFTAP_MAX_CLIENTS = WMAC_AP_CLIENTS,
    SOFTAP_BEACON_TU = 100,
    SOFTAP_BEACON_US = SOFTAP_BEACON_TU * 1024,
};

typedef struct softap softap_t;
typedef enum { AP_AUTHENTICATED, AP_ASSOCIATED, AP_ONLINE, AP_LEFT } softap_event_t;
typedef struct {
    uint8_t mac[6];
    const char *ssid;
    const uint8_t *pmk; // 32 bytes for WPA2-CCMP.
    const uint8_t *password; // NUL-terminated SAE password. Supply both for transition mode.
    cedar_sae_pwe_t pwe;
    cedar_pmf_t pmf;
    bool owe; // No credentials. Require PMF and use group 19 for every association.
    const uint8_t *mobility_domain; // Optional two-byte domain, copied at creation.
    struct ap_ft_local **ft_local; // WPA3 only. Outlives both BSS identities.
    unsigned channel, max_clients;
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    bool virtual_ap; // Use IF0 in place of the station.
#endif
    uint8_t secondary; // IEEE HT offset (1 above, 3 below), zero for a 20 MHz BSS.
    uint16_t channels; // Zero selects the standalone channel range.
    uint16_t beacon_interval, gtk_rekey_interval; // TU and seconds, respectively.
    uint8_t dtim_period; // Zero selects the default of one beacon.
    bool hidden, wmm, ht20, disable_11b, uapsd;
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    uint16_t fragment_threshold;
#endif
#ifdef CONFIG_CEDARMAC_AP_RELAY
    bool relay;
#endif
#ifdef CONFIG_CEDARMAC_AP_WDS
    const cedarmac_ap_wds_config_t *wds; // Immutable while the BSS is running.
#endif
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    int64_t (*clock_us)(void);
#endif
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    rx_ba_config_t configure_ba;
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    bool tx_ampdu;
#endif
    void (*observe)(unsigned aid, const rx_mpdu_t *frame);
    sta_deliver_t deliver;
    void (*event)(softap_event_t event, unsigned aid);
    void (*on_probe)(const uint8_t mac[6]);
} softap_config_t;

typedef struct {
    uint32_t epoch;
    tx_rates_t rates;
    uint8_t aid, key_slot; // Only unicast payloads train a client's rates.
    bool wide; // HT attempts on this link may use both channels.
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    uint8_t tid;
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
    uint16_t tim;
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    uint16_t wire_len;
    uint8_t ac;
#endif
#endif
#if defined(CONFIG_CEDARMAC_AP_STATS) || defined(CONFIG_CEDARMAC_LINK_QUALITY)
    uint32_t association;
#endif
} softap_tx_t;

// One task owns the AP. Times are monotonic microseconds. MPDU lengths
// include space for the hardware FCS. Ethernet input is copied on success.
static inline bool softap_timing_valid(uint16_t interval, uint8_t dtim, uint16_t rekey)
{
    return interval <= 60000 && interval % 100 == 0 && dtim <= 10 && (!rekey || rekey >= 60);
}

softap_t *softap_create(const softap_config_t *config);
int64_t softap_next_beacon(const softap_t *ap);
uint8_t softap_secondary(const softap_t *ap);
void softap_destroy(softap_t *ap);
typedef struct {
    uint8_t mac[6];
    bool associated, online, ht, pmf;
    cedarmac_ft_status_t ft;
    uint16_t rates, leave_reason;
} softap_client_t;

bool softap_client(const softap_t *ap, unsigned aid, softap_client_t *out);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
// Borrowed by the radio task until the next AP event.
cedarmac_link_quality_t *softap_quality(softap_t *ap, unsigned aid);
void softap_quality_tx(softap_t *ap, const softap_tx_t *meta, uint8_t rate,
                       unsigned retries, bool acked, int64_t now);
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
bool softap_peer_stats(const softap_t *ap, unsigned aid, cedarmac_ap_stats_t *out);
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
bool softap_peer_limit(softap_t *ap, unsigned aid, uint32_t association, uint32_t kbps);
#endif
void softap_tx_submission(softap_t *ap, const softap_tx_t *meta, unsigned attempt, bool started);
#endif
// Operates only on current members of this BSS. Zero selects all members.
bool softap_disconnect(softap_t *ap, unsigned aid);
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
bool softap_measure(softap_t *ap, unsigned aid, cedarmac_measure_type_t type,
                    int8_t power_dbm, int64_t now);
bool softap_measurement(softap_t *ap, unsigned aid, cedarmac_measurement_t *result, int64_t now);
#endif
#ifdef CONFIG_CEDARMAC_MBO
bool softap_set_mbo(softap_t *ap, cedarmac_mbo_policy_t policy);
bool softap_get_mbo(softap_t *ap, unsigned aid, cedarmac_mbo_peer_t *peer);
#endif
bool softap_set_neighbors(softap_t *ap, const cedarmac_neighbor_t *entries, size_t count);
bool softap_set_btm(softap_t *ap, bool enabled);
bool softap_transition(softap_t *ap, unsigned aid, int64_t now);
bool softap_transition_result(softap_t *ap, unsigned aid, cedarmac_transition_t *result);
void softap_set_inactive(softap_t *ap, uint16_t seconds);
void softap_set_country(softap_t *ap, uint16_t channels, const uint8_t *country_ie);
void softap_tick(softap_t *ap, int64_t now);
// Schedule once, then poll until the requested TBTT. Retune while
// the transmit slot is idle and confirm the result before pumping TX.
bool softap_switch_due(softap_t *ap, uint8_t channel, uint8_t count, int64_t now);
void softap_switched(softap_t *ap, bool tuned);
// Returns the client AID for a delivered data frame, zero otherwise.
unsigned softap_receive_phy(softap_t *ap, const uint8_t *frame, size_t len, size_t stripped,
                            rx_phy_t phy, int64_t now);
// Keep the original network packet only on SOFTAP_TX_DEFERRED.
typedef enum { SOFTAP_TX_DROPPED, SOFTAP_TX_QUEUED, SOFTAP_TX_DEFERRED } softap_tx_result_t;
softap_tx_result_t softap_ethernet(softap_t *ap, const uint8_t *ethernet, size_t len);
size_t softap_next_tx(softap_t *ap, int64_t now, uint8_t out[STA_MAX_TX], softap_tx_t *meta);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
// Start both clocks together, then share one DMA queue. Keep the selected
// owner through completion, including retries, fragments and aggregates.
bool softap_pair_start(softap_t *first, softap_t *second, int64_t now);
size_t softap_pair_next(softap_t *first, softap_t *second, softap_t **owner,
                        int64_t now, uint8_t out[STA_MAX_TX], softap_tx_t *meta);
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
// Advance the current packet on ACK. Cancel it after a failed launch or
// final missed ACK. Keep the same frame and metadata until this returns 0.
size_t softap_next_fragment(softap_t *ap, softap_tx_t *meta, uint8_t out[STA_MAX_TX], bool acked);
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
// Take a second payload only when it is the scheduler's next choice on
// the same receiver and TID. Both calls use the same service timestamp.
size_t softap_next_member(softap_t *ap, const softap_tx_t *first, int64_t now,
                          uint8_t out[STA_MAX_TX], softap_tx_t *second, ht_link_t *link);
void softap_block_ack_result(softap_t *ap, const softap_tx_t *meta, unsigned acked);
#endif
void softap_tx_complete(softap_t *ap, const softap_tx_t *meta, unsigned retries, bool acked);
uint32_t softap_epoch(const softap_t *ap);
