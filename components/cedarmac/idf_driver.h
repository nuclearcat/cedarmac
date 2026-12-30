// SPDX-License-Identifier: MIT
#pragma once

#include "idf_profile.h"
#ifdef CONFIG_CEDARMAC_MBO
#include "mbo.h"
#endif
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
#include "cedarmac_measurement.h"
#endif
#include "idf_country.h"
#include "idf_tx.h"
#include "idf_offchannel.h"
#include "idf_scan.h"
#include "idf_btm.h"
#include "idf_stats.h"
#ifdef CONFIG_CEDARMAC_STA_RECORDER
#include "cedarmac_recorder.h"
void idf_recorder_clear(void);
void idf_recorder_event(unsigned event, uint8_t reason);
void idf_recorder_poll(void);
esp_err_t idf_recorder_arm(uint32_t freeze_on);
esp_err_t idf_recorder_read(cedarmac_sta_record_t *out, unsigned capacity,
                            cedarmac_sta_history_t *status);
#endif
#include "idf_vendor.h"
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
#include "link_quality.h"
#endif
#ifdef CONFIG_CEDARMAC_IBSS
#include "ibss.h"
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
#include "cedarmac_ap.h"
#endif
#include "esp_bit_defs.h"

// A command and its arguments are borrowed until the radio task replies.
// The task owns all mutable configuration, scan records and association
// state. Blocking scans have a separate completion so stop can cancel one.
typedef enum {
    IDF_INIT, IDF_DEINIT, IDF_START, IDF_STOP, IDF_RESTORE,
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
    IDF_SC_START, IDF_SC_STOP, IDF_SC_TYPE, IDF_SC_FAST, IDF_SC_RESERVED,
    IDF_SC_ACK_START, IDF_SC_ACK_STOP,
#endif
#ifdef CONFIG_CEDARMAC_IBSS
    IDF_IBSS_START, IDF_IBSS_STATUS,
#endif
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    IDF_KEY_SPLIT,
#endif
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    IDF_AP_VIRTUAL, IDF_VIRTUAL_CLIENTS, IDF_VIRTUAL_DEAUTH,
#endif
#ifdef CONFIG_CEDARMAC_WDS
    IDF_WDS_CONFIG, IDF_WDS_TX,
#endif
#ifdef CONFIG_CEDARMAC_AP_WDS
    IDF_AP_WDS_CONFIG,
#endif
    IDF_SET_MODE, IDF_GET_MODE, IDF_STORAGE, IDF_SET_CONFIG, IDF_GET_CONFIG,
    IDF_SET_MAC, IDF_GET_MAC, IDF_SET_PROTOCOL, IDF_GET_PROTOCOL, IDF_SET_11B,
    IDF_SET_WIDTH, IDF_GET_WIDTH, IDF_SET_CHANNEL, IDF_GET_CHANNEL, IDF_GET_HOME, IDF_AP_SWITCH,
    IDF_SET_COUNTRY, IDF_GET_COUNTRY, IDF_SET_COUNTRY_CODE, IDF_GET_COUNTRY_CODE,
    IDF_SET_POWER, IDF_GET_POWER, IDF_DYNAMIC_CS, IDF_DISABLE_PMF,
    IDF_FTM_START, IDF_FTM_END, IDF_FTM_REPORT, IDF_FTM_OFFSET,
    IDF_RAW_TX, IDF_RAW_CALLBACK, IDF_RAW_RATE,
    IDF_ROC, IDF_ACTION_TX, IDF_NOW_CHANNEL,
    IDF_SET_PS, IDF_GET_PS, IDF_CONNECT, IDF_DISCONNECT,
    IDF_ROAM, IDF_ROAMING, IDF_RRM, IDF_BTM, IDF_AP_NEIGHBORS, IDF_AP_BTM, IDF_AP_TRANSITION,
    IDF_AP_DOMAIN, IDF_AP_ISOLATION, IDF_STA_FT, IDF_AP_FT,
#ifdef CONFIG_CEDARMAC_MBO
    IDF_MBO_CHANNELS, IDF_AP_MBO,
#endif
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    IDF_AP_MEASURE,
#endif
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    IDF_STA_QUALITY, IDF_AP_QUALITY,
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
    IDF_AP_PEER_STATS,
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    IDF_VIRTUAL_PEER_STATS,
#endif
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    IDF_AP_PEER_LIMIT,
#endif
#endif
    IDF_SET_TIMES, IDF_GET_TIMES, IDF_SCAN, IDF_CANCEL, IDF_COUNT, IDF_RECORDS, IDF_CLEAR,
    IDF_AP_INFO, IDF_STA_AID, IDF_PHY_MODE, IDF_RSSI, IDF_RSSI_THRESHOLD,
    IDF_CLIENTS, IDF_CLIENT_AID, IDF_DISCONNECT_CLIENT, IDF_SET_INACTIVE, IDF_GET_INACTIVE,
    IDF_WAKE, IDF_RELEASE, IDF_WAKE_INTERVAL, IDF_SET_EVENT_MASK, IDF_GET_EVENT_MASK,
    IDF_SET_VENDOR_IE, IDF_SET_VENDOR_CALLBACK, IDF_GET_STATS,
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    IDF_RECORDER_ARM, IDF_RECORDER_READ,
#endif
    IDF_SET_BAND, IDF_GET_BAND, IDF_SET_BAND_MODE, IDF_GET_BAND_MODE, IDF_GET_TSF,
} idf_op_t;

typedef struct {
    idf_op_t op;
    wifi_interface_t role;
    union {
        int value;
        unsigned profile_generation;
        bool rate_only;
    };
    const void *input;
    void *out, *extra;
    esp_err_t result;
} idf_command_t;

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
// Allocate only after a valid second profile is supplied. Its settings
// survive stop/start in RAM and never occupy an ESP-IDF role or NVS.
typedef struct {
    idf_profile_t profile;
    int64_t tsf_origin;
} idf_virtual_ap_t;
#endif

typedef struct {
    wifi_mode_t mode;
#ifdef CONFIG_CEDARMAC_MBO
    mbo_config_t mbo;
#endif
    wifi_ps_type_t ps;
    uint32_t event_mask;
    uint8_t mac[2][6], protocol[2], home, current, ap_target;
    uint8_t ap_secondary; // Active HT Operation offset (0, 1 or 3), independent of configured width.
#ifdef CONFIG_CEDARMAC_IDF_AP_START_EVENTS
    bool ap_prefer_below;
#endif
    uint8_t requested_width[2]; // Zero selects the build default, as in NVS.
    wifi_country_t configured, country;
    uint16_t channels, probe_channels;
    uint8_t tx_power;
    wifi_phy_rate_t tx_rate[2];
    esp_wifi_80211_tx_done_cb_t tx_done;
    bool transmitting;
    wifi_scan_default_params_t times;
#ifdef CONFIG_CEDARMAC_STA_ONLY
    idf_profile_t profiles[1];
#else
    idf_profile_t profiles[2];
    struct ap_ft_local *ft_local; // Owned by this AP profile, never written to NVS.
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    idf_virtual_ap_t *virtual_ap;
#endif
#endif
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    cedarmac_link_quality_t quality;
    int64_t noise_time_us;
    int8_t noise_floor_dbm;
#endif
#ifdef CONFIG_CEDARMAC_IBSS
    ibss_t *ibss;
    uint8_t previous_home;
#endif
#ifdef CONFIG_CEDARMAC_WDS
    cedarmac_wds_config_t wds;
#endif
#ifdef CONFIG_CEDARMAC_AP_WDS
    cedarmac_ap_wds_config_t ap_wds;
#endif
    bool started, connecting, connected, scanning, roaming;
#ifdef CONFIG_CEDARMAC_NVS
    bool nvs_enabled, store_flash;
#endif
    bool disconnected_pm;
    bool dynamic_cs;
    uint16_t wake_interval;
    bool disable_11b[2];
    unsigned wake_locks, inactive[2];
} idf_runtime_t;

extern idf_runtime_t idf;

static inline bool idf_event_enabled(wifi_event_t id)
{
    return idf.event_mask != WIFI_EVENT_MASK_ALL &&
           (id != WIFI_EVENT_AP_PROBEREQRECVED || !(idf.event_mask & WIFI_EVENT_MASK_AP_PROBEREQRECVED));
}

static inline wifi_mode_t idf_default_mode(void)
{
#if defined(CONFIG_CEDARMAC_IDF_DEFAULT_AP) && !defined(CONFIG_CEDARMAC_STA_ONLY)
    return WIFI_MODE_AP;
#else
    return WIFI_MODE_STA;
#endif
}

static inline bool mode_sta(wifi_mode_t mode)
{
    return mode == WIFI_MODE_STA || mode == WIFI_MODE_APSTA;
}

static inline bool mode_ap(wifi_mode_t mode)
{
    return mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA;
}

// Apply the same mode transition to RAM and the saved settings. A 20 MHz
// request survives changes of role, even when the build prefers HT40.
static inline void idf_width_after_mode(uint8_t widths[2], wifi_mode_t mode)
{
    if (mode_ap(mode) && widths[WIFI_IF_STA] == WIFI_BW40) {
        widths[WIFI_IF_STA] = 0;
    }
    if (mode != WIFI_MODE_AP && widths[WIFI_IF_AP] == WIFI_BW40) {
        widths[WIFI_IF_AP] = 0;
    }
}

static inline bool idf_station(void)
{
    return mode_sta(idf.mode);
}

static inline bool idf_dual_ap(void)
{
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    return idf.virtual_ap != NULL;
#else
    return false;
#endif
}

static inline bool idf_ap(void)
{
#ifdef CONFIG_CEDARMAC_STA_ONLY
    return false;
#else
    return mode_ap(idf.mode);
#endif
}

esp_err_t idf_dispatch(idf_command_t *cmd);
wifi_bandwidth_t idf_bandwidth(wifi_interface_t role);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
esp_err_t idf_ap_quality(unsigned aid, cedarmac_link_quality_t *out);
#endif
unsigned idf_profile_generation(void);
void idf_event(wifi_event_t id, const void *event, size_t n);
void idf_scan_signal(void *waiter, esp_err_t result);
void idf_scan_tick(int64_t now);
unsigned idf_scan_wait(int64_t now);
void idf_join_dwell(station_t *sta, int64_t now, bool active);
bool idf_receive(station_t *sta, const uint8_t *f, size_t n, int8_t rssi);
void idf_connected(const station_t *sta);
void idf_neighbor_report(const uint8_t *report, size_t len);
void idf_reassociating(const station_t *sta, const uint8_t *f, size_t len, int8_t rssi);
void idf_switched(const station_t *sta);
void idf_ap_switched(bool tuned);
void idf_ap_narrowed(void);
void idf_beacon(uint64_t timestamp, int8_t rssi);
void idf_carrier_reset(void);
void idf_disconnected(unsigned reason);
bool idf_join_tick(const station_t *sta, int64_t now);

#if defined(ESP_PLATFORM) && defined(CONFIG_CEDARMAC_MODEM_SLEEP)
#include "esp_event_base.h"
// Manage the optional serial diagnostics outside the Wi-Fi API mutex.
esp_event_handler_instance_t idf_power_reports_subscribe(void);
void idf_power_reports_unsubscribe(esp_event_handler_instance_t handler);
#endif

// Platform hooks, called on the radio task.
int64_t idf_clock_us(void);
esp_err_t idf_read_mac(wifi_interface_t role, uint8_t mac[6]);
esp_err_t idf_radio_start(uint8_t first);
esp_err_t idf_radio_stop(void);
void idf_radio_step(void);
esp_err_t idf_radio_join(const idf_seen_t *target);
esp_err_t idf_prepare_join(station_t *sta, const idf_seen_t *target);
#ifdef CONFIG_CEDARMAC_WDS
esp_err_t idf_wds_queue(const uint8_t *frame, size_t len);
#endif
bool idf_radio_roam(const uint8_t *target, uint8_t channel);
bool idf_radio_rrm(bool request);
bool idf_radio_btm(const idf_btm_query_t *query);
esp_err_t idf_ap_neighbors(const cedarmac_neighbor_t *entries, size_t count);
esp_err_t idf_ap_btm(bool enabled);
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
esp_err_t idf_ap_measure(unsigned aid, const cedarmac_measure_type_t *type, cedarmac_measurement_t *result);
#endif
#ifdef CONFIG_CEDARMAC_MBO
esp_err_t idf_ap_mbo(unsigned value, cedarmac_mbo_peer_t *peer);
#endif
esp_err_t idf_ap_transition(unsigned aid, cedarmac_transition_t *result);
esp_err_t idf_ap_ft(unsigned aid, cedarmac_ft_status_t *status);
#ifdef CONFIG_CEDARMAC_AP_STATS
esp_err_t idf_ap_peer_stats(unsigned aid, cedarmac_ap_stats_t *out);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
esp_err_t idf_virtual_peer_stats(const uint8_t mac[6], cedarmac_ap_stats_t *out);
#endif
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
typedef struct {
    uint32_t association, kbps;
} idf_ap_limit_t;
esp_err_t idf_ap_peer_limit(unsigned aid, const idf_ap_limit_t *limit);
#endif
#endif
void idf_radio_leave(void);
esp_err_t idf_radio_tune(uint8_t channel);
esp_err_t idf_radio_country(const wifi_country_t *country);
void idf_ap_country(void);
// Reserve added roles before changing the live configuration. Always
// finish a reservation with idf.mode set to the roles we intend to keep.
esp_err_t idf_radio_stage_mode(wifi_mode_t next, uint8_t home);
void idf_radio_finish_mode(wifi_mode_t other, bool applied);
void idf_ap_netif_start(void);
bool idf_probe(const uint8_t *frame, size_t len);
esp_err_t idf_clients(wifi_sta_list_t *list, const uint8_t *mac, uint16_t *aid);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
esp_err_t idf_virtual_clients(wifi_sta_list_t *list, const uint8_t *disconnect);
#endif
esp_err_t idf_disconnect_client(uint16_t aid);
void idf_radio_inactive(wifi_interface_t role, unsigned seconds);
void idf_radio_stats(idf_stats_t *snapshot);
void idf_ap_stats(idf_stats_t *snapshot);
#ifdef CONFIG_CEDARMAC_STA_ONLY
static inline bool idf_now_busy(void) { return false; }
static inline bool idf_now_idle(void) { return true; }
static inline bool idf_now_detach(void) { return true; }
#else
bool idf_now_busy(void);
bool idf_now_idle(void);
// Whether ESP-NOW may use the radio on its tuned channel.
bool idf_now_ready(uint8_t tuned);
bool idf_now_detach(void);
#endif
