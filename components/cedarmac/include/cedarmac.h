// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"
#ifdef CONFIG_CEDARMAC_ESPNOW
#include "cedarmac_now.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef CONFIG_CEDARMAC_MONITOR
// Start the receive-only radio. Register a callback with esp_wifi.h,
// configure filters and enable delivery with esp_wifi_set_promiscuous().
esp_err_t cedarmac_monitor_start(unsigned channel);
#elif defined(CONFIG_CEDARMAC_NOW_ONLY)
// Start an unassociated ESP-NOW station before calling esp_now_init().
esp_err_t cedarmac_esp_now_start(unsigned channel);
#elif defined(CONFIG_CEDARMAC_SOFTAP)
// Standalone AP builds own the radio and run the local DHCP server.
esp_err_t cedarmac_softap_start(void);
#else

typedef enum {
    CEDARMAC_PS_NONE,      // Continuous reception
    CEDARMAC_PS_MIN_MODEM, // Listen at each DTIM or earlier
    CEDARMAC_PS_MAX_MODEM, // May skip DTIMs and lose group traffic
} cedarmac_ps_t;

#ifndef CONFIG_CEDARMAC_IDF_API
// Start a station after ESP-NETIF and the default event loop are ready.
// CONFIG_CEDARMAC_APSTA also starts a local AP on the same channel.
// Network profiles are selected at build time. A failed start releases
// its resources and can be repeated.
esp_err_t cedarmac_start(void);
// As above, overriding the configured listen interval for this station.
// The AP learns this value (1..65535 beacon periods) at association.
esp_err_t cedarmac_start_with_listen_interval(unsigned beacons);
// Post an asynchronous policy change after startup, in task context.
// Sleep requires CONFIG_CEDARMAC_MODEM_SLEEP. The interval stays fixed.
// NONE also cancels optional delays between scans when disconnected
// sleep is enabled. Security retry restrictions remain in force.
esp_err_t cedarmac_set_power_save(cedarmac_ps_t policy);
// Convenience switch. True selects the policy configured in menuconfig.
esp_err_t cedarmac_set_modem_sleep(bool enabled);
#else
#include "neighbor.h"
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
// Start authentication using a driver-owned scan result, age 1..30000 ms.
// A missing, expired or incompatible result returns ESP_ERR_NOT_FOUND.
// No implicit rescan. esp_wifi_clear_ap_list() discards the saved frames.
esp_err_t cedarmac_connect_scanned(const uint8_t bssid[6], uint32_t max_age_ms);
#endif
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
#include "cedarmac_scan.h"
// Use esp_wifi_scan_get_ap_records() and esp_wifi_scan_stop() as usual.
// The driver copies the targets. Leave config->ssid NULL.
esp_err_t cedarmac_scan_ssids_start(const wifi_scan_config_t *config,
                                    const cedarmac_scan_ssid_t *targets, size_t count, bool block);
#endif
#ifdef CONFIG_CEDARMAC_IBSS
#include "cedarmac_ibss.h"
// Start an open IBSS in place of esp_wifi_start() on a stopped STA.
// Wait for status.active before sending IP traffic. Use esp_wifi_stop()
// to leave the network and discard its configuration.
esp_err_t cedarmac_ibss_start(const cedarmac_ibss_config_t *config);
esp_err_t cedarmac_ibss_get_status(cedarmac_ibss_status_t *status);
#endif
#ifdef CONFIG_CEDARMAC_WDS
#include "cedarmac_wds.h"
// Configure after setting the STA profile and before starting Wi-Fi.
// The driver copies the configuration. Pass NULL while stopped to disable.
esp_err_t cedarmac_wds_configure(const cedarmac_wds_config_t *config);
// Queue a copy of an untagged Ethernet II frame from a registered client.
// Call from task context outside the radio callback. ESP_OK means queued.
esp_err_t cedarmac_wds_transmit(const void *frame, size_t length);
#ifdef CONFIG_CEDARMAC_AP_WDS
// Primary SoftAP only. Set after the AP profile, while stopped. Copies
// the routes into RAM. Pass NULL or replace the AP profile to clear them.
esp_err_t cedarmac_ap_wds_configure(const cedarmac_ap_wds_config_t *config);
#endif
#endif
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
// Choose how many of ten pairwise keys belong to ESP-NOW before Wi-Fi
// starts. The remaining keys belong to protected SoftAP clients.
esp_err_t cedarmac_set_key_split(unsigned espnow_keys);
esp_err_t cedarmac_get_key_split(unsigned *ap_keys, unsigned *espnow_keys);
#endif
// AP profiles start isolated. Set after esp_wifi_set_config and before
// esp_wifi_start. Disabling isolation requires CONFIG_CEDARMAC_AP_RELAY.
esp_err_t cedarmac_ap_set_isolation(bool isolated);
esp_err_t cedarmac_ap_get_isolation(bool *isolated);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
#include "esp_wifi_types.h"
#define CEDARMAC_VIRTUAL_AP_IFKEY "CEDAR_AP_2"
// Configure a second SSID after the primary AP, while stopped in WIFI_MODE_AP.
// Zero channel and beacon interval inherit the primary settings. Zero client
// limit selects one. The first valid profile allocates RAM on demand and
// can return ESP_ERR_NO_MEM. Stop releases the interface and retains the
// profile for restart. Pass NULL while stopped to wipe and free it.
esp_err_t cedarmac_ap_set_virtual(const wifi_config_t *config);
// Standard ESP-IDF AP operations and events refer to the primary BSS only.
esp_err_t cedarmac_ap_get_virtual_sta_list(wifi_sta_list_t *list);
// Disconnect one client by address, or all clients on the second BSS with NULL.
esp_err_t cedarmac_ap_deauth_virtual_sta(const uint8_t mac[6]);
#endif
#ifdef CONFIG_CEDARMAC_STA_RECORDER
#include <stddef.h>
#include "cedarmac_recorder.h"
// Discard existing records. Zero keeps recording until manually rearmed.
// Otherwise freeze after storing the first entry matching any selected bit.
esp_err_t cedarmac_sta_recorder_arm(uint32_t freeze_on);
// Copy the newest entries in chronological order. Pass NULL, 0 for status
// alone. Reading never consumes entries. Stop retains them until deinit.
esp_err_t cedarmac_sta_recorder_read(cedarmac_sta_record_t *out, size_t capacity,
                                     cedarmac_sta_history_t *status);
#endif
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
#include "cedarmac_link.h"
// Copy current quality for an associated station or one online AP client.
esp_err_t cedarmac_sta_get_link_quality(cedarmac_link_quality_t *out);
esp_err_t cedarmac_ap_get_link_quality(uint16_t aid, cedarmac_link_quality_t *out);
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
#include "cedarmac_ap.h"
// Current unicast counters for an online client. A reused AID starts fresh.
esp_err_t cedarmac_ap_get_peer_stats(uint16_t aid, cedarmac_ap_stats_t *stats);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
// The second AP has its own AID space. Identify its client by MAC address.
esp_err_t cedarmac_ap_get_virtual_peer_stats(const uint8_t mac[6], cedarmac_ap_stats_t *stats);
#endif
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
// Cap Ethernet downlink traffic for one live association, in decimal
// kbit/s. Supply its current stats.association. Zero disables the cap.
esp_err_t cedarmac_ap_set_peer_limit(uint16_t aid, uint32_t association, uint32_t kbps);
#endif
#endif
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
#include "cedarmac_measurement.h"
// One dialog per online client. Starts asynchronously. Read status until
// complete (two-second timeout). A new request replaces the last result.
// A channel change, disconnect or AP stop discards the result.
esp_err_t cedarmac_ap_measure(uint16_t aid, cedarmac_measure_type_t type);
esp_err_t cedarmac_ap_get_measurement(uint16_t aid, cedarmac_measurement_t *result);
#endif
#ifdef CONFIG_CEDARMAC_MBO
#include "cedarmac_mbo.h"
// Change admission on a running open or PMF-required AP. Disabled
// by default. Read an online MBO client's last preference report.
esp_err_t cedarmac_ap_set_mbo(cedarmac_mbo_policy_t policy);
esp_err_t cedarmac_ap_get_mbo(uint16_t aid, cedarmac_mbo_peer_t *peer);
#endif
// Set the current SoftAP's neighbor reports. A count of zero disables
// reporting. A stopped AP discards its list.
esp_err_t cedarmac_ap_set_neighbors(const cedarmac_neighbor_t *entries, size_t count);
// Enable 802.11v after configuring neighbors and before clients join.
// Suggestions are advisory. Query the result by current association ID.
esp_err_t cedarmac_ap_set_btm(bool enabled);
esp_err_t cedarmac_ap_request_transition(uint16_t aid);
esp_err_t cedarmac_ap_get_transition(uint16_t aid, cedarmac_transition_t *result);
// Set the two on-air mobility domain bytes after configuring a stopped
// WPA2 or WPA3-only AP. The latter shares one local holder across two
// BSSIDs. Replacing the profile or resetting the domain clears its cache.
// NULL disables FT. A stop/start with the same profile preserves it.
esp_err_t cedarmac_ap_set_mobility_domain(const uint8_t domain[2]);
// Report what the current connection negotiated. AP clients must be online.
esp_err_t cedarmac_sta_get_ft_status(cedarmac_ft_status_t *status);
esp_err_t cedarmac_ap_get_ft_status(uint16_t aid, cedarmac_ft_status_t *status);
// AP-only, within the country channel range. Announce over csa_count beacons
// (default 3). Wait for WIFI_EVENT_HOME_CHANNEL_CHANGE before using it.
esp_err_t cedarmac_ap_switch_channel(unsigned channel);
// Survey while associated. NULL selects by signal, a specific BSSID
// selects by address. Channel zero visits all permitted primaries.
esp_err_t cedarmac_roam(const uint8_t *bssid, unsigned channel);
esp_err_t cedarmac_roaming(bool *in_progress);
#endif
#endif

#ifdef __cplusplus
}
#endif
