// SPDX-License-Identifier: MIT
// The same test application runs on CedarMAC and on an isolated IDF
// reference peer. The host test runners provide temporary test data.
#include <stdlib.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#ifndef CONFIG_CEDARMAC_STA_ONLY
#define PAIR_ESPNOW
#include "esp_now.h"
#endif
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
#include "esp_random.h"
#endif
#if CONFIG_PM_PROFILING && CONFIG_FREERTOS_USE_TICKLESS_IDLE
#include "esp_heap_caps.h"
#include "esp_pm.h"
#define PAIR_LIGHT_SLEEP
#endif
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_ap_get_sta_list.h"
#if defined(CONFIG_CEDARMAC_MBO) || defined(CONFIG_ESP_WIFI_MBO_SUPPORT)
#include "esp_mbo.h"
#define PAIR_MBO
#endif
#ifdef CEDARMAC_PAIR_BLE
#include "ble_link.h"
#elif defined(CEDARMAC_PAIR_CLASSIC)
#include "classic_link.h"
#endif
#if defined(CONFIG_CEDARMAC_IDF_API) || defined(CONFIG_ESP_WIFI_WNM_SUPPORT)
#include "esp_wnm.h"
#define PAIR_BTM
#endif
#include "wifi_rate_check.h"
#include "../main/station_sleep.h"
#include "transition_peer.h"
#ifdef CEDARMAC_PAIR_EXTERNAL
#include "external_profile.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "ping/ping_sock.h"
#include "lwip/sockets.h"
#ifndef CONFIG_CEDARMAC_IDF_API
#include "espnow_peer/main/ht_burst.h"
#include "virtual_ap_beacons.h"
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#if defined(CONFIG_CEDARMAC_STICKC_QUIET) || defined(CONFIG_CEDARMAC_PEER_STICKC_QUIET)
#include "../main/m5stickc.h"
#endif

#ifdef CONFIG_CEDARMAC_IDF_API
#include "cedarmac.h"
#include "ap_auth.h"
#include "../components/cedarmac/dot11.h"
#include "profile_key.h"
#define BOARD "cedar"
enum { LOCAL = 4, OTHER = 5 };
static const uint8_t domain[2] = {0x63, 0x6d};
static bool domain_ap;
static bool expect_sae, expect_owe;
enum { FULL_SAE = 1, CACHED_SAE = 2, PSK_AUTH = 4, OWE_AUTH = 8, FT_SAE_AUTH = 16 };
static atomic_uint auth_path, ap_auth_path;

#if defined(CEDARMAC_PAIR_EXTERNAL) && defined(CONFIG_CEDARMAC_MODEM_SLEEP)
#include "../components/cedarmac/power_save.h"
// Test one failed local PM=0 submission when the AP reports waiting
// unicast. No frame is transmitted for this attempt. The radio task
// owns the policy and timestamps, the UART task arms and reads the test.
static atomic_bool withhold_wake;
static atomic_uint wake_retry_us;
extern ps_action_t __real_ps_poll(power_save_t *, int64_t, int64_t *);
ps_action_t __wrap_ps_poll(power_save_t *ps, int64_t now, int64_t *wake_at)
{
    static unsigned previous;
    static int64_t withheld_at;
    ps_action_t action = __real_ps_poll(ps, now, wake_at);
    bool indication = ps->buffered != previous;
    previous = ps->buffered;
    if (action == PS_SEND_WAKE) {
        if (withheld_at) {
            wake_retry_us = (unsigned)(now - withheld_at);
            withheld_at = 0;
        } else if (indication && atomic_exchange(&withhold_wake, false)) {
            withheld_at = now;
            ps_complete(ps, false, now);
            return PS_WAIT;
        }
    }
    return action;
}
#endif

#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
// The normal station join calls sta_probe on every scan dwell, even a
// passive one. A join from a selected scan result must not visit it.
static atomic_uint join_dwells, first_dwell;
static atomic_bool competing_offers;
static atomic_int signal_difference;
extern bool __real_sta_probe(station_t *, int64_t);
bool __wrap_sta_probe(station_t *sta, int64_t now)
{
    if (!join_dwells++) {
        first_dwell = sta->channel;
    }
    const sta_candidates_t *offers = &sta->candidates;
    if (sta->sort_security && offers->confirming && offers->count == 2 &&
        offers->list[0].rank > offers->list[1].rank && sta->retries_left == 2) {
        signal_difference = offers->list[1].rssi - offers->list[0].rssi;
        competing_offers = true;
    }
    return __real_sta_probe(sta, now);
}
#endif

extern size_t __real_sta_request(const station_t *, uint8_t *);
size_t __wrap_sta_request(const station_t *sta, uint8_t *frame)
{
    size_t n = __real_sta_request(sta, frame);
    if (n >= HEADER + 6 && frame[0] == FC_AUTH && personal_uses_sae(sta->security)) {
        // Count the algorithms sent, without retaining any frame contents.
        unsigned algorithm = le16(frame + HEADER);
        auth_path |= algorithm == 3 ? FULL_SAE : algorithm == 2 ? FT_SAE_AUTH : CACHED_SAE;
    }
    return n;
}

extern uint16_t __real_ap_auth_prepare(ap_auth_t *, unsigned, const uint8_t *, unsigned,
                                       const ap_auth_request_t *);

// Observe the authenticator decision separately from the station event.
uint16_t __wrap_ap_auth_prepare(ap_auth_t *auth, unsigned aid, const uint8_t *mac, unsigned channel,
                                const ap_auth_request_t *request)
{
    uint16_t status = __real_ap_auth_prepare(auth, aid, mac, channel, request);
    if (!status) {
        ap_auth_path = request->owe_dh ? OWE_AUTH :
                       !ap_auth_uses_sae(auth, aid) ? PSK_AUTH :
                       request->fast ? FT_SAE_AUTH : request->sae ? FULL_SAE : CACHED_SAE;
    }
    return status;
}
// Optional AP peer fixture, absent from the standard build.
extern void pair_prepare_bss(bool enabled) __attribute__((weak));
extern void pair_advertise_bss(void) __attribute__((weak));
#else
#define BOARD "idf"
enum { LOCAL = 5, OTHER = 4 };
#endif

enum { CHANNEL = 6, PINGS = 5, GOT_IP = 1, LOST = 2, LEASE = 4, DONE = 8, STOPPED = 16 };
static esp_netif_t *station, *ap;
static EventGroupHandle_t events;
static atomic_uint reason, joined, left, probes, replies, client_ip;
static atomic_uint switches, old_channel, new_channel;
static atomic_uint associations, leases;
static uint8_t wake_channel;
static uint8_t profile_channel = CHANNEL;
static atomic_uint associated_auth;
static wifi_auth_mode_t expected_auth, expected_record;
static atomic_uint neighbor_channel;
static uint16_t joined_aid;
enum { LINK_READY = 2048 };
#ifdef PAIR_ESPNOW
static atomic_uint visit_id, visit_channel, visit_status;
static uint8_t expected_id;
static unsigned initial_joins, initial_leases;
enum { VISIT_DONE = 256 };
enum { WINDOW_START = 512, WINDOW_ECHO = 1024, WINDOW_COUNT = 6 };
static uint8_t window_peer[6];
static bool window_responder;
static atomic_uint window_at, echo_at, window_token;
static unsigned window_gaps[WINDOW_COUNT - 1], slowest_echo;
#endif
static atomic_int sense;
static atomic_uint sense_writes;

// Observe the actual PHY interface in both test binaries. Do not
// substitute a software receiver for the over-the-air test.
extern void __real_set_rx_sense(int dbm);
void __wrap_set_rx_sense(int dbm)
{
    __real_set_rx_sense(dbm);
    sense = dbm;
    ++sense_writes;
}
static atomic_uint vendor_seen;
static atomic_uint rates_b, rates_g, sent_b, sent_g, unexpected;
static int disable_b = -1;
static bool running, wide;
static _Atomic(wifi_mode_t) mode;
static uint8_t power_peer[6];
static atomic_uint samples;
enum { POWER_SAMPLES = 12 };
static int8_t signal_dbm[POWER_SAMPLES];
static int8_t power_readback;
static int mean_rssi;

#if defined(CONFIG_CEDARMAC_IDF_API) || defined(CONFIG_ESP_WIFI_RRM_SUPPORT)
#define PAIR_RRM
#include "esp_rrm.h"
enum { REPORT = 128 };
static atomic_uint report_token;
static uint8_t neighbor_bssid[6];
#endif

static void wipe(void *ptr, size_t len)
{
    volatile unsigned char *p = ptr;
    while (len--) {
        *p++ = 0;
    }
}

#ifdef CONFIG_CEDARMAC_IDF_API
ESP_EVENT_DEFINE_BASE(PAIR_BARRIER);
enum { ROLE_SYNC = 4096 };
static atomic_uint role_order;

static void role_event(esp_event_base_t base, int32_t id)
{
    if (base == PAIR_BARRIER) {
        xEventGroupSetBits(events, ROLE_SYNC);
    } else if (base == WIFI_EVENT) {
        unsigned digit = id == WIFI_EVENT_STA_START ? 1 : id == WIFI_EVENT_STA_STOP ? 2 :
                         id == WIFI_EVENT_AP_START ? 3 : id == WIFI_EVENT_AP_STOP ? 4 :
                         id == WIFI_EVENT_HOME_CHANNEL_CHANGE ? 5 : 0;
        if (digit) {
            role_order = role_order * 10 + digit;
        }
    }
}
#endif

static void on_event(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    role_event(base, id);
    if (base == PAIR_BARRIER) {
        return;
    }
#endif
    if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP && ((ip_event_got_ip_t *)data)->esp_netif == station) {
            ++leases;
            xEventGroupSetBits(events, GOT_IP);
        } else if (id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
            ip_event_assigned_ip_to_client_t *lease = data;
            if (lease->esp_netif == ap) {
                client_ip = lease->ip.addr;
                xEventGroupSetBits(events, LEASE);
            }
        }
#ifdef PAIR_RRM
    } else if (id == WIFI_EVENT_STA_NEIGHBOR_REP) {
        const wifi_event_neighbor_report_t *e = data;
        const uint8_t *p = e ? e->n_report : NULL;
        report_token = e ? UINT32_MAX : 0;
        if (e && e->report_len == 19 && p[0] && p[1] == 52 && p[2] == 16 &&
            !memcmp(p + 3, neighbor_bssid, 6) && p[13] == 81 && p[14] == neighbor_channel &&
            p[15] == 7 && p[16] == 3 && p[17] == 1 && p[18] == 200) {
            report_token = p[0];
        }
        xEventGroupSetBits(events, REPORT);
#endif
    } else if (id == WIFI_EVENT_STA_CONNECTED) {
        associated_auth = ((wifi_event_sta_connected_t *)data)->authmode;
        ++associations;
        xEventGroupSetBits(events, LINK_READY);
#ifdef PAIR_ESPNOW
    } else if (id == WIFI_EVENT_CONNECTIONLESS_MODULE_WAKE_INTERVAL_START) {
        window_at = esp_timer_get_time();
        xEventGroupSetBits(events, WINDOW_START);
    } else if (id == WIFI_EVENT_ROC_DONE) {
        const wifi_event_roc_done_t *e = data;
        visit_id = e->op_id;
        visit_channel = e->channel;
        visit_status = e->status;
        xEventGroupSetBits(events, VISIT_DONE);
#endif
    } else if (id == WIFI_EVENT_HOME_CHANNEL_CHANGE) {
        wifi_event_home_channel_change_t *e = data;
        old_channel = e->old_chan;
        new_channel = e->new_chan;
        ++switches;
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        xEventGroupSetBits(events, LOST);
    } else if (id == WIFI_EVENT_AP_STACONNECTED) {
        ++joined;
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        ++left;
    } else if (id == WIFI_EVENT_AP_PROBEREQRECVED) {
        ++probes;
    } else if (id == WIFI_EVENT_STA_STOP && mode != WIFI_MODE_AP) {
        xEventGroupSetBits(events, STOPPED);
    } else if (id == WIFI_EVENT_AP_STOP && mode == WIFI_MODE_AP) {
        xEventGroupSetBits(events, STOPPED);
    }
}

static void ping_done(esp_ping_handle_t session, void *ctx)
{
    uint32_t n = 0;
    esp_ping_get_profile(session, ESP_PING_PROF_REPLY, &n, sizeof(n));
    replies = n;
    esp_ping_delete_session(session);
    xEventGroupSetBits(events, DONE);
}

static bool wait_for(unsigned bits, unsigned ms)
{
    return (xEventGroupWaitBits(events, bits, pdTRUE, pdFALSE, pdMS_TO_TICKS(ms)) & bits) != 0;
}

static esp_err_t ping_host(bool down, uint32_t peer)
{
    esp_netif_ip_info_t ip = {0};
    esp_netif_t *iface = down ? ap : station;
    esp_err_t err = esp_netif_get_ip_info(iface, &ip);
    uint32_t dest = peer ? peer : down ? atomic_load(&client_ip) : ip.gw.addr;
    if (err != ESP_OK || !dest || !ip.ip.addr || ((ip.ip.addr ^ dest) & ip.netmask.addr)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.count = PINGS;
    cfg.interval_ms = down ? 1250 : 240;
    cfg.timeout_ms = 1600;
    cfg.data_size = 960;
    cfg.interface = esp_netif_get_netif_impl_index(iface);
    ip_addr_set_ip4_u32(&cfg.target_addr, dest);
    esp_ping_callbacks_t cb = {.on_ping_end = ping_done};
    esp_ping_handle_t session;
    err = esp_ping_new_session(&cfg, &cb, &session);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_ping_start(session);
    if (err != ESP_OK) {
        esp_ping_delete_session(session);
        return err;
    }
    if (!wait_for(DONE, 15000) || replies != PINGS) {
        return ESP_ERR_TIMEOUT;
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    wifi_interface_t role = down ? WIFI_IF_AP : WIFI_IF_STA;
    int64_t first = esp_wifi_get_tsf_time(role);
    vTaskDelay(pdMS_TO_TICKS(50));
    if (first <= 0 || esp_wifi_get_tsf_time(role) <= first) {
        return ESP_FAIL;
    }
#endif
    return ESP_OK;
}

#ifdef CONFIG_CEDARMAC_IBSS
static bool creator;

static esp_err_t ibss_start(bool create, const char *name)
{
    if (strlen(name) != 16 || strspn(name, "0123456789abcdef") != 16) {
        return ESP_ERR_INVALID_ARG;
    }
    mode = WIFI_MODE_STA;
    creator = create;
    esp_err_t err = esp_netif_dhcpc_stop(station);
    esp_netif_ip_info_t ip = {0};
    ip.ip.addr = ESP_IP4TOADDR(192, 0, 2, (create ? 1 : 2));
    ip.netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0);
    if ((err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) ||
        esp_netif_set_ip_info(station, &ip) != ESP_OK || esp_wifi_set_mode(mode) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    cedarmac_ibss_config_t cfg = {.channel = CHANNEL, .create = create, .ssid_len = 16};
    memcpy(cfg.ssid, name, cfg.ssid_len);
    err = cedarmac_ibss_start(&cfg);
    running = err == ESP_OK;
    return err;
}

static esp_err_t ibss_check(bool departed)
{
    // Allow discovery, or the ten-second peer timeout after the creator stops.
    cedarmac_ibss_status_t s;
    for (unsigned i = 0; i < (departed ? 120 : 60); ++i) {
        if (cedarmac_ibss_get_status(&s) != ESP_OK) {
            return ESP_FAIL;
        }
        if (departed) {
            if (!s.active && !s.peers && !s.tsf_us) {
                return ESP_OK;
            }
        } else if (s.active && s.created == creator && s.channel == CHANNEL &&
                   s.interval_tu == 100 && s.peers == 1 && s.beacons_rx && s.beacons_tx) {
            esp_err_t err = ping_host(false, ESP_IP4TOADDR(192, 0, 2, (creator ? 2 : 1)));
            if (err != ESP_OK) {
                return err;
            }
            if (cedarmac_ibss_get_status(&s) != ESP_OK || s.unicast_acked < PINGS ||
                s.data_rx < PINGS || !s.active || s.peers != 1) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return ESP_ERR_TIMEOUT;
}
#endif

#ifdef CONFIG_CEDARMAC_IDF_API
static bool use_psk(const uint8_t ssid[32], uint8_t password[64])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t key[32];
    bool ok = profile_key((const char *)ssid, password, key);
    for (unsigned i = 0; ok && i < sizeof(key); ++i) {
        password[2 * i] = hex[key[i] >> 4];
        password[2 * i + 1] = hex[key[i] & 15];
    }
    wipe(key, sizeof(key));
    return ok;
}
#endif

static esp_err_t set_profiles(const char *line)
{
    // Eight hexadecimal name characters followed by two independent
    // 24-character passphrases. Do not accept a user-provided SSID.
    if (strlen(line) != 57 || strspn(line + 1, "0123456789abcdef") != 56) {
        return ESP_ERR_INVALID_ARG;
    }
    bool staged = line[0] == 'j';
    bool ft_sae = line[0] == 'F' || line[0] == 'V';
#ifdef CONFIG_CEDARMAC_IDF_API
    if (staged && (!pair_prepare_bss || !pair_advertise_bss)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#else
    if (staged || ft_sae || line[0] == '9') {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif
    mode = strchr("SOK8tigd5679TmpXqVe", line[0]) ? WIFI_MODE_STA :
           line[0] == 'B' ? WIFI_MODE_APSTA : WIFI_MODE_AP;
    neighbor_channel = staged ? CHANNEL : 11;
    esp_err_t err = esp_wifi_set_mode(mode);
    wifi_config_t cfg = {0};
    if (err == ESP_OK && mode != WIFI_MODE_STA) {
        snprintf((char *)cfg.ap.ssid, sizeof(cfg.ap.ssid), "link-%u-%.8s", LOCAL, line + 1);
        memcpy(cfg.ap.password, line + (LOCAL == 4 ? 9 : 33), 24);
#ifdef CONFIG_CEDARMAC_IDF_API
        if (pair_prepare_bss) {
            pair_prepare_bss(staged);
        }
        domain_ap = line[0] == 'f' || staged || ft_sae;
        expect_sae = strchr("123", line[0]) != NULL || ft_sae;
        if (ft_sae) {
            // Both identities are local, so alternating twice returns
            // to the original BSSID without creating a third one.
            uint8_t mac[6];
            err = esp_wifi_get_mac(WIFI_IF_AP, mac);
            if (err == ESP_OK) {
                alternate(mac);
                err = esp_wifi_set_mac(WIFI_IF_AP, mac);
            }
            if (err != ESP_OK) {
                wipe(&cfg, sizeof(cfg));
                return err;
            }
        }
        expect_owe = line[0] == 'y';
        ap_auth_path = 0;
        // A roaming fixture can restart as the second AP during a single dwell.
        if ((line[0] == '0' || (domain_ap && !ft_sae)) && !use_psk(cfg.ap.ssid, cfg.ap.password)) {
            wipe(&cfg, sizeof(cfg));
            return ESP_FAIL;
        }
#endif
        bool pure = line[0] == '1' || line[0] == '2' || ft_sae;
        bool mixed = line[0] == '3' || line[0] == '4';
        cfg.ap.authmode = pure ? WIFI_AUTH_WPA3_PSK :
                          mixed ? WIFI_AUTH_WPA2_WPA3_PSK : WIFI_AUTH_WPA2_PSK;
        cfg.ap.pmf_cfg.required = pure || line[0] == 'G';
        cfg.ap.sae_pwe_h2e = line[0] == '1' ? WPA3_SAE_PWE_HUNT_AND_PECK :
                             line[0] == '2' ? WPA3_SAE_PWE_HASH_TO_ELEMENT : WPA3_SAE_PWE_BOTH;
        if (line[0] == 'y') {
            memset(cfg.ap.password, 0, sizeof(cfg.ap.password));
            cfg.ap.authmode = WIFI_AUTH_OWE;
            cfg.ap.pmf_cfg.required = true;
            cfg.ap.sae_pwe_h2e = WPA3_SAE_PWE_UNSPECIFIED;
        }
        cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
        cfg.ap.channel = line[0] == 'o' ? 1 : profile_channel;
        cfg.ap.csa_count = 5;
        cfg.ap.ssid_hidden = line[0] == 'H';
        bool multiple = line[0] == 'a' || line[0] == 'r';
        cfg.ap.max_connection = multiple ? 2 : 1;
        if (multiple) {
            cfg.ap.beacon_interval = 200;
            cfg.ap.dtim_period = 3;
            cfg.ap.gtk_rekey_interval = 60;
        }
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
        if (line[0] == 'J') {
            cfg.ap.max_connection = 2;
            cfg.ap.gtk_rekey_interval = 60;
        }
#endif
        err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
        if (err == ESP_OK && line[0] == 'J') {
            cfg.ap.ssid[5] = '5';
            memcpy(cfg.ap.password, line + 33, 24);
            cfg.ap.channel = 0;
            cfg.ap.dtim_period = 3;
            err = cedarmac_ap_set_virtual(&cfg);
        }
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
        if (err == ESP_OK && multiple) {
            bool isolated;
            err = cedarmac_ap_set_isolation(line[0] == 'a');
            if (err == ESP_OK && (cedarmac_ap_get_isolation(&isolated) != ESP_OK ||
                                  isolated != (line[0] == 'a'))) {
                err = ESP_ERR_INVALID_RESPONSE;
            }
        }
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
        if (err == ESP_OK && domain_ap) {
            err = cedarmac_ap_set_mobility_domain(domain);
        }
#endif
        wipe(&cfg, sizeof(cfg));
    }
    if (err == ESP_OK && mode != WIFI_MODE_AP) {
        // Two copies of this exact CedarMAC image can also be paired.
        unsigned peer = line[0] == '8' || line[0] == 't' || ft_sae ? LOCAL : OTHER;
#ifdef CONFIG_CEDARMAC_IDF_API
        if (line[0] == 'e') {
            peer = LOCAL;
        }
#endif
        if (line[0] == 'T') {
            // Both station drivers use the stock AP for HT20 bursts
            // with a ten-beacon listen interval.
            peer = 5;
        } else if (line[0] == 'p') {
            // Compare both station drivers on the same physical board
            // against the same stock AP. Only a channel crosses resets.
            peer = 5;
            wake_channel = station_wake_channel();
        }
        snprintf((char *)cfg.sta.ssid, sizeof(cfg.sta.ssid), "link-%u-%.8s", peer, line + 1);
        memcpy(cfg.sta.password, line + (peer == 4 ? 9 : 33), 24);
#ifdef CONFIG_CEDARMAC_IDF_API
        if (line[0] == '9' && !use_psk(cfg.sta.ssid, cfg.sta.password)) {
            wipe(&cfg, sizeof(cfg));
            return ESP_FAIL;
        }
#endif
        bool strict = line[0] == '5' || line[0] == '6' || ft_sae;
#ifndef CONFIG_CEDARMAC_IDF_API
        strict |= line[0] == '7';
#endif
        cfg.sta.disable_wpa3_compatible_mode = line[0] == 'd';
        bool ranked = line[0] == 'X';
        expected_auth = strict || line[0] == '7' || ranked ? WIFI_AUTH_WPA3_PSK : WIFI_AUTH_WPA2_PSK;
        expected_record = line[0] == '7' || line[0] == '9' ?
                          WIFI_AUTH_WPA2_WPA3_PSK : expected_auth;
        cfg.sta.threshold.authmode = strict ? WIFI_AUTH_WPA3_PSK : WIFI_AUTH_WPA2_PSK;
        cfg.sta.pmf_cfg.required = strict || line[0] == 'g';
        cfg.sta.sae_pwe_h2e = line[0] == '5' ? WPA3_SAE_PWE_HUNT_AND_PECK :
                              strict || line[0] == '7' ? WPA3_SAE_PWE_HASH_TO_ELEMENT :
                              WPA3_SAE_PWE_BOTH;
        cfg.sta.scan_method = line[0] == 'O' || ranked ? WIFI_ALL_CHANNEL_SCAN : WIFI_FAST_SCAN;
        cfg.sta.sort_method = ranked ? WIFI_CONNECT_AP_BY_SECURITY : WIFI_CONNECT_AP_BY_SIGNAL;
        cfg.sta.failure_retry_cnt = ranked ? 2 : 0;
        cfg.sta.channel = line[0] == 'p' && profile_channel == CHANNEL ? wake_channel : profile_channel;
        cfg.sta.listen_interval = line[0] == 'T' ? 10 : line[0] == 'm' ? 3 : 8;
        cfg.sta.ft_enabled = line[0] == 't' || line[0] == 'i' || ft_sae;
        cfg.sta.rm_enabled = line[0] == '8' || line[0] == 'K' || line[0] == 't';
        cfg.sta.btm_enabled = cfg.sta.rm_enabled;
        cfg.sta.mbo_enabled = line[0] == 'e'; // Implies RM and BTM.
        if (cfg.sta.mbo_enabled) {
            cfg.sta.pmf_cfg.required = true;
        }
        if (line[0] == 'q') {
            memset(cfg.sta.password, 0, sizeof(cfg.sta.password));
            cfg.sta.owe_enabled = true;
            cfg.sta.threshold.authmode = WIFI_AUTH_OWE;
            cfg.sta.pmf_cfg.required = true;
            cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_UNSPECIFIED;
            expected_record = expected_auth = WIFI_AUTH_OWE;
        }
        err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
        if (err == ESP_OK && strchr("TSp", line[0])) {
            uint16_t interval = cfg.sta.listen_interval;
            cfg.sta.listen_interval = 0;
            err = esp_wifi_get_config(WIFI_IF_STA, &cfg);
            if (err == ESP_OK && cfg.sta.listen_interval != interval) {
                err = ESP_ERR_INVALID_RESPONSE;
            }
        }
        // Model an older WPA2 station on the same mixed SoftAP. The
        // test checks the selected AKM at both ends of the link.
        if (err == ESP_OK && line[0] == 'd') {
            err = esp_wifi_disable_pmf_config(WIFI_IF_STA);
        }
        wipe(&cfg, sizeof(cfg));
    }
    return err;
}

#ifdef CONFIG_CEDARMAC_LINK_QUALITY
static uint32_t quality_generation;
static uint16_t quality_aid;

static esp_err_t check_quality(bool online)
{
    bool sta = mode == WIFI_MODE_STA;
    if (online && !sta) {
        wifi_sta_list_t list;
        if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num != 1 ||
            esp_wifi_ap_get_sta_aid(list.sta[0].mac, &quality_aid) != ESP_OK) {
            return ESP_ERR_NOT_FOUND;
        }
    }
    for (int i = 0; i < 30; ++i) {
        cedarmac_link_quality_t q;
        esp_err_t err = sta ? cedarmac_sta_get_link_quality(&q)
                            : cedarmac_ap_get_link_quality(quality_aid, &q);
        if (!online) {
            return err == (sta ? ESP_ERR_WIFI_NOT_CONNECT : ESP_ERR_NOT_FOUND) ? ESP_OK : ESP_FAIL;
        }
        if (err != ESP_OK || !q.association || q.association == quality_generation ||
            q.channel != CHANNEL || q.rssi_dbm > 0) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        int64_t now = esp_timer_get_time();
        if (q.tx_acked && q.rx_frames && q.tx.rate_100kbps && q.rx.rate_100kbps &&
            q.tx.time_us > 0 && q.tx.time_us <= now && q.rx.time_us > 0 && q.rx.time_us <= now &&
            q.noise_time_us > 0 && q.noise_time_us <= now && q.noise_floor_dbm < 0) {
            quality_generation = q.association;
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return ESP_ERR_TIMEOUT;
}
#endif

#ifdef CONFIG_CEDARMAC_AP_STATS
// The stock board always gets the first lease in the two-client case.
static uint32_t first_client_ip;
static uint16_t first_client_aid;

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
static esp_err_t measure_client(cedarmac_measure_type_t type)
{
    uint16_t aid = first_client_aid;
    uint8_t mac[6];
    esp_err_t err = esp_wifi_get_mac(WIFI_IF_AP, mac);
    if (err != ESP_OK || (err = cedarmac_ap_measure(aid, type)) != ESP_OK) {
        return err;
    }
    cedarmac_measurement_t r;
    int64_t end = esp_timer_get_time() + 2500000;
    do {
        vTaskDelay(1);
        err = cedarmac_ap_get_measurement(aid, &r);
        if (err != ESP_OK) {
            return err;
        }
    } while (r.status == CEDARMAC_MEASURE_PENDING && esp_timer_get_time() < end);
    printf("WIRE RM %u %u %u %u %d %d %u %u\n", r.type, r.status, r.token, r.rcpi,
           r.tx_power_dbm, r.margin_db, r.channel, r.duration_tu);
    if (r.type != type || !r.token || r.status != CEDARMAC_MEASURE_READY ||
        !r.rcpi || r.rcpi > 220 || r.rsni != 255) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (type == CEDARMAC_MEASURE_LINK) {
        return r.margin_db == (int)r.rcpi / 2 - 14 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
    }
    return !memcmp(mac, r.bssid, 6) && r.channel == CHANNEL &&
           !!r.duration_tu == (type == CEDARMAC_MEASURE_PASSIVE) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}
#endif

static esp_err_t member_snapshot(void)
{
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num > 2) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    unsigned occupied = 0;
    cedarmac_ap_stats_t first = {0};
    for (unsigned i = 0; i < list.num; ++i) {
        uint16_t aid;
        cedarmac_ap_stats_t s;
        if (esp_wifi_ap_get_sta_aid(list.sta[i].mac, &aid) != ESP_OK || !aid || aid > 2 ||
            (occupied & (1u << aid)) || cedarmac_ap_get_peer_stats(aid, &s) != ESP_OK ||
            !s.association || !s.group_generation || s.no_memory || s.tx_errors) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        occupied |= 1u << aid;
        if (aid == first_client_aid) {
            first = s;
        }
    }
    printf("WIRE MEMBERS %u %u %u %u %u %u %u %u\n", list.num, (unsigned)first.association,
           (unsigned)first.group_generation, (unsigned)first.asleep, (unsigned)first.buffered,
           (unsigned)first.tim_beacons, (unsigned)first.acked, (unsigned)first.dropped_full);
    return ESP_OK;
}

static esp_err_t peer_snapshot(bool online)
{
    static uint16_t aid;
    cedarmac_ap_stats_t s;
    if (!online) {
        return cedarmac_ap_get_peer_stats(aid, &s) == ESP_ERR_NOT_FOUND ? ESP_OK : ESP_FAIL;
    }
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num != 1 ||
        esp_wifi_ap_get_sta_aid(list.sta[0].mac, &aid) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    for (unsigned i = 0; i < 30; ++i) {
        if (cedarmac_ap_get_peer_stats(aid, &s) != ESP_OK || !s.association ||
            s.poll_releases > s.polls || s.dropped_full || s.no_memory || s.tx_errors) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (!s.depth && !s.in_flight) {
            printf("WIRE PEER %u %u %u %u %u %u %u\n", aid, (unsigned)s.association,
                   (unsigned)s.buffered, (unsigned)s.tim_beacons, (unsigned)s.polls,
                   (unsigned)s.poll_releases, (unsigned)s.acked);
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return ESP_ERR_TIMEOUT;
}
#endif

static bool ht40_home(wifi_interface_t role)
{
    uint8_t home = 0, channel = 0;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE, saved = WIFI_SECOND_CHAN_NONE;
    wifi_bandwidth_t width = WIFI_BW20;
    esp_err_t bw = esp_wifi_get_bandwidth(role, &width);
    esp_err_t ch = esp_wifi_get_channel(&channel, &second);
    esp_err_t hc = esp_wifi_get_home_channel(&home, &saved);
    if (bw == ESP_OK && width == WIFI_BW40 && ch == ESP_OK && channel == CHANNEL &&
        second == WIFI_SECOND_CHAN_ABOVE && hc == ESP_OK && home == channel &&
        saved == WIFI_SECOND_CHAN_ABOVE) {
        return true;
    }
    printf("Pair PHY results %d %d %d width=%u ch=%u/%u home=%u/%u\n",
           bw, ch, hc, width, channel, second, home, saved);
    return false;
}

#ifdef CONFIG_CEDARMAC_AP_HT40
static esp_err_t request_ht20(void)
{
    // IEEE 802.11 20/40 BSS Coexistence, 20 MHz BSS Width Request,
    // sent by our test station to its own associated AP.
    wifi_ap_record_t ap;
    uint8_t request[29] = {0xd0, [24] = 4, 0, 72, 1, 4};
    if (!wide || mode != WIFI_MODE_STA || !ht40_home(WIFI_IF_STA) ||
        esp_wifi_sta_get_ap_info(&ap) != ESP_OK ||
        esp_wifi_get_mac(WIFI_IF_STA, request + 10) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    memcpy(request + 4, ap.bssid, 6);
    memcpy(request + 16, ap.bssid, 6);
    return esp_wifi_80211_tx(WIFI_IF_STA, request, sizeof(request), true);
}

static esp_err_t check_ht20(void)
{
    for (unsigned i = 0; i < 40; ++i) {
        uint8_t home, ch;
        wifi_second_chan_t second;
        if (esp_wifi_get_channel(&ch, &second) == ESP_OK && ch == CHANNEL &&
            second == WIFI_SECOND_CHAN_NONE &&
            esp_wifi_get_home_channel(&home, &second) == ESP_OK && home == ch &&
            second == WIFI_SECOND_CHAN_NONE) {
            if (mode == WIFI_MODE_AP) {
                return joined == 1 && !left ? ESP_OK : ESP_ERR_INVALID_STATE;
            }
            wifi_phy_mode_t phy;
            uint16_t aid;
            if (esp_wifi_sta_get_negotiated_phymode(&phy) == ESP_OK && phy == WIFI_PHY_MODE_HT20 &&
                esp_wifi_sta_get_aid(&aid) == ESP_OK && aid == joined_aid && switches == 1 &&
                old_channel == CHANNEL && new_channel == CHANNEL) {
                return ESP_OK;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return ESP_ERR_TIMEOUT;
}
#endif

#ifdef PAIR_MBO
static esp_err_t preference_test(unsigned step)
{
    if (mode == WIFI_MODE_STA) {
        if (step == 3) {
            return esp_mbo_update_non_pref_chan(NULL) ? ESP_FAIL : ESP_OK;
        }
        struct non_pref_chan_s *list = calloc(1, sizeof(*list) + 2 * sizeof(*list->chan));
        if (!list) {
            return ESP_ERR_NO_MEM;
        }
        list->non_pref_chan_num = step == 1 ? 2 : 1;
        list->chan[0] = (struct non_pref_chan){
            .oper_class = 81, .chan = 1, .preference = step == 1 ? 0 : 1,
            .reason = NON_PREF_CHAN_REASON_EXT_INTERFERENCE,
        };
        list->chan[1] = (struct non_pref_chan){
            .oper_class = 81, .chan = 11, .preference = 1, .reason = NON_PREF_CHAN_REASON_RSSI,
        };
        int err = esp_mbo_update_non_pref_chan(list);
        free(list);
        return err ? ESP_FAIL : ESP_OK;
    }
#if defined(CONFIG_CEDARMAC_MBO) && defined(CONFIG_CEDARMAC_AP_STATS)
    if (mode == WIFI_MODE_AP) {
        if (!step) {
            return cedarmac_ap_set_mbo(CEDARMAC_MBO_ACCEPT);
        }
        static uint8_t last;
        for (int i = 0; i < 50; ++i) {
            cedarmac_mbo_peer_t peer;
            esp_err_t err = cedarmac_ap_get_mbo(first_client_aid, &peer);
            if (err != ESP_OK) {
                return err;
            }
            if (peer.cellular != 3) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            const cedarmac_mbo_channels_t *c = &peer.channels;
            if (step == 1 && !peer.token && c->reported == 0x802 && !c->preference[1] &&
                c->reason[1] == 2 && c->preference[11] == 1 && c->reason[11] == 1) {
                last = 0;
                return cedarmac_ap_set_mbo(CEDARMAC_MBO_DISALLOW_FULL);
            }
            if (step == 2 && peer.token && c->reported == 2 && c->preference[1] == 1 && c->reason[1] == 2) {
                last = peer.token;
                return ESP_OK;
            }
            if (step == 3 && peer.token && peer.token != last && !c->reported) {
                return cedarmac_ap_set_mbo(CEDARMAC_MBO_ACCEPT);
            }
            vTaskDelay(pdMS_TO_TICKS(40));
        }
        return ESP_ERR_TIMEOUT;
    }
#endif
    return ESP_ERR_NOT_SUPPORTED;
}
#endif

#ifdef CEDARMAC_PAIR_EXTERNAL
static uint8_t pinned_ap[6];

static esp_err_t external_profile(char *line)
{
    size_t key_len;
    if (!decode_profile(line, &key_len)) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t *p = (uint8_t *)line;
    profile_channel = p[0];
    mode = WIFI_MODE_STA;
    expected_auth = expected_record = WIFI_AUTH_WPA2_PSK;
    wifi_config_t cfg = {0};
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.sta.channel = profile_channel;
    cfg.sta.listen_interval = p[1];
    cfg.sta.bssid_set = true;
    memcpy(pinned_ap, p + 3, 6);
    memcpy(cfg.sta.bssid, pinned_ap, 6);
    memcpy(cfg.sta.ssid, p + PROFILE_HEADER, p[2]);
    memcpy(cfg.sta.password, p + PROFILE_HEADER + p[2], key_len);
    esp_err_t err = esp_wifi_set_mode(mode);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    }
    wipe(&cfg, sizeof(cfg));
    if (err == ESP_OK) {
        err = esp_wifi_get_config(WIFI_IF_STA, &cfg);
        if (err == ESP_OK && (cfg.sta.listen_interval != p[1] || !cfg.sta.bssid_set ||
                              memcmp(cfg.sta.bssid, pinned_ap, 6))) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
        wipe(&cfg, sizeof(cfg));
    }
    return err;
}
#endif

static esp_err_t start(char *line)
{
    if (running) {
        return ESP_ERR_INVALID_STATE;
    }
    joined = left = reason = probes = replies = client_ip = 0;
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    quality_generation = quality_aid = 0;
#endif
    associations = leases = 0;
    xEventGroupClearBits(events, GOT_IP | LOST | LEASE | DONE | STOPPED);
#ifdef CEDARMAC_PAIR_EXTERNAL
    esp_err_t err = line[0] == '!' ? external_profile(line + 1) : set_profiles(line);
#else
    esp_err_t err = set_profiles(line);
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    if (err == ESP_OK && mode != WIFI_MODE_AP) {
        wifi_protocols_t protocols = {.ghz_2g = WIFI_PROTOCOL_11N};
        wifi_bandwidths_t widths = {.ghz_2g = wide ? WIFI_BW40 : WIFI_BW20};
        err = esp_wifi_set_protocols(WIFI_IF_STA, &protocols);
        if (err == ESP_OK) {
            err = esp_wifi_set_bandwidths(WIFI_IF_STA, &widths);
        }
    }
#else
    // A pair of stock ESP32s can otherwise negotiate HT40.
#ifdef PAIR_LIGHT_SLEEP
    bool narrow = mode == WIFI_MODE_STA;
#else
    bool narrow = line[0] == 'p' || line[0] == 'T' || line[0] == '!';
#endif
    if (err == ESP_OK && (wide || narrow) && mode == WIFI_MODE_STA) {
        err = esp_wifi_set_bandwidth(WIFI_IF_STA, wide ? WIFI_BW40 : WIFI_BW20);
    }
#endif
    if (err == ESP_OK && wide && mode == WIFI_MODE_AP) {
        err = esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW40);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_event_mask(WIFI_EVENT_MASK_NONE);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_ps(WIFI_PS_NONE);
    }
    if (err == ESP_OK && disable_b >= 0) {
        wifi_interface_t role = mode == WIFI_MODE_AP ? WIFI_IF_AP : WIFI_IF_STA;
        err = esp_wifi_config_11b_rate(role, disable_b != 0);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
        running = err == ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    if (mode != WIFI_MODE_AP) {
        wifi_scan_default_params_t times = {.scan_time.active = {.min = 90, .max = 160}};
        if (esp_wifi_set_scan_parameters(&times) != ESP_OK ||
            esp_wifi_get_scan_parameters(&times) != ESP_OK ||
            times.scan_time.active.min != 90 || times.scan_time.active.max != 160 ||
            times.scan_time.passive != 360) {
            return ESP_FAIL;
        }
    }
#endif
    if (wide && mode == WIFI_MODE_AP && !ht40_home(WIFI_IF_AP)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    wifi_band_t band;
    wifi_band_mode_t band_mode;
    if (esp_wifi_get_band(&band) != ESP_OK || band != WIFI_BAND_2G ||
        esp_wifi_get_band_mode(&band_mode) != ESP_OK || band_mode != WIFI_BAND_MODE_2G_ONLY) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t scan(const char *country, bool multiple, uint8_t *selected)
{
    wifi_config_t cfg;
    esp_err_t err = esp_wifi_get_config(WIFI_IF_STA, &cfg);
    if (err != ESP_OK) {
        return err;
    }
    wipe(cfg.sta.password, sizeof(cfg.sta.password));
    wifi_scan_config_t s = {.channel = CHANNEL, .ssid = cfg.sta.ssid, .show_hidden = true,
                            .scan_time.active.max = 260};
    if (multiple) {
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
        cedarmac_scan_ssid_t targets[4] = {0};
        for (unsigned i = 0; i < 4; ++i) {
            memcpy(targets[i].ssid, cfg.sta.ssid, sizeof(cfg.sta.ssid));
            if (i < 3) {
                targets[i].ssid[0] = 'A' + i;
            }
            targets[i].directed = i >= 2;
        }
        s.ssid = NULL;
        err = cedarmac_scan_ssids_start(&s, targets, 4, true);
        wipe(targets, sizeof(targets));
#else
        err = ESP_ERR_NOT_SUPPORTED;
#endif
    } else {
        err = esp_wifi_scan_start(&s, true);
    }
    if (err == ESP_OK) {
        wifi_ap_record_t r;
        err = esp_wifi_scan_get_ap_record(&r);
        if (err == ESP_OK && (memcmp(r.ssid, cfg.sta.ssid, sizeof(cfg.sta.ssid)) ||
                             r.primary != CHANNEL || r.authmode != WIFI_AUTH_WPA2_PSK)) {
            err = ESP_FAIL;
        }
        if (err == ESP_OK && country && memcmp(r.country.cc, country, 2)) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
        if (err == ESP_OK && selected) {
            memcpy(selected, r.bssid, 6);
        } else {
            esp_wifi_clear_ap_list();
        }
    }
    wipe(&cfg, sizeof(cfg));
    return err;
}

static esp_err_t connect_on(const uint8_t *selected, uint8_t channel, bool dhcp)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    auth_path = 0;
#endif
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    competing_offers = false;
#endif
    reason = 0;
    xEventGroupClearBits(events, GOT_IP | LOST | LINK_READY);
    associated_auth = WIFI_AUTH_UNKNOWN;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    unsigned before = join_dwells;
    esp_err_t err = selected ? cedarmac_connect_scanned(selected, 3000) : esp_wifi_connect();
#else
    esp_err_t err = selected ? ESP_ERR_NOT_SUPPORTED : esp_wifi_connect();
#endif
    if (err != ESP_OK) {
        return err;
    }
    EventBits_t ready = dhcp ? GOT_IP : LINK_READY;
    EventBits_t bits = xEventGroupWaitBits(events, ready | LOST, pdTRUE, pdFALSE, pdMS_TO_TICKS(16000));
    if (!bits && associated_auth != WIFI_AUTH_UNKNOWN) {
        return ESP_ERR_WIFI_CONN; // Associated, still waiting for DHCP.
    }
    if ((bits & (ready | LOST)) != ready) {
        return ESP_ERR_TIMEOUT;
    }
    wifi_ap_record_t r;
    uint16_t aid;
    wifi_protocols_t protocols = {0};
    wifi_bandwidths_t widths = {0};
    wifi_phy_mode_t phy;
    if (esp_wifi_sta_get_ap_info(&r) != ESP_OK || r.primary != channel) {
        return ESP_FAIL;
    }
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    if (selected && (memcmp(r.bssid, selected, 6) || join_dwells != before)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
#endif
    if (r.authmode != expected_record || associated_auth != expected_auth) {
        printf("Pair security event %u, record %u, expected %u and %u\n",
               (unsigned)associated_auth, (unsigned)r.authmode, (unsigned)expected_auth,
               (unsigned)expected_record);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (esp_wifi_sta_get_aid(&aid) != ESP_OK || !aid ||
        esp_wifi_sta_get_negotiated_phymode(&phy) != ESP_OK ||
        esp_wifi_get_protocols(WIFI_IF_STA, &protocols) != ESP_OK ||
        !(protocols.ghz_2g & WIFI_PROTOCOL_11N) ||
        esp_wifi_get_bandwidths(WIFI_IF_STA, &widths) != ESP_OK) {
        return ESP_FAIL;
    }
    if (phy != (wide ? WIFI_PHY_MODE_HT40 : WIFI_PHY_MODE_HT20) ||
        (wide && (r.second != WIFI_SECOND_CHAN_ABOVE || !ht40_home(WIFI_IF_STA)))) {
        printf("Pair PHY %u, AP primary %u, secondary %u, width %u\n",
               phy, r.primary, r.second, widths.ghz_2g);
        return ESP_ERR_INVALID_RESPONSE;
    }
    joined_aid = aid;
    switches = 0;
    return ESP_OK;
}

static esp_err_t connect_station(const uint8_t *selected)
{
    return connect_on(selected, profile_channel, true);
}

// One connection per boot. Report terminal events even on failure so the
// host can compare the two drivers without assuming a disconnect reason.
static esp_err_t retry_trial(uint8_t limit)
{
    wifi_config_t cfg = {0};
    esp_err_t err = esp_wifi_get_config(WIFI_IF_STA, &cfg);
    if (err == ESP_OK) {
        cfg.sta.failure_retry_cnt = limit;
        err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    }
    wipe(&cfg, sizeof(cfg));
    if (err == ESP_OK) {
        err = esp_wifi_get_config(WIFI_IF_STA, &cfg);
    }
    unsigned scan = cfg.sta.scan_method, retries = cfg.sta.failure_retry_cnt;
    wipe(&cfg, sizeof(cfg));
    if (err != ESP_OK) {
        return err;
    }
    if (retries != limit || scan != WIFI_FAST_SCAN) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    reason = 0;
    xEventGroupClearBits(events, GOT_IP | LINK_READY | LOST);
    // Expose the stock driver's init -> auth transitions for this trial.
    esp_log_level_set("wifi", ESP_LOG_INFO);
    int64_t start_us = esp_timer_get_time();
    err = esp_wifi_connect();
    if (err == ESP_OK && !wait_for(GOT_IP | LOST, 65000)) {
        err = ESP_ERR_TIMEOUT;
    }
    unsigned elapsed = (esp_timer_get_time() - start_us) / 1000;
    esp_log_level_set("wifi", ESP_LOG_WARN);
    if (err == ESP_OK) {
        printf("WIRE RETRY %u %u %u %u %u %u\n", scan, retries, reason, associations, leases, elapsed);
    }
    return err;
}

static esp_err_t timed_join(uint8_t channel)
{
    unsigned before = associations, initial = leases;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    join_dwells = first_dwell = 0;
#endif
    int64_t start = esp_timer_get_time();
    esp_err_t err = connect_on(NULL, channel, true);
    int64_t elapsed = esp_timer_get_time() - start;
    if (err != ESP_OK) {
        return err;
    }
    if (associations != before + 1 || leases != initial + 1 || reason) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    unsigned first = 0, visits = 0;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    first = first_dwell;
    visits = join_dwells;
#endif
    printf("WIRE JOIN %u %u %u %u %u\n", wake_channel, first, visits, channel, (unsigned)(elapsed / 1000));
    return ESP_OK;
}

#ifdef PAIR_ESPNOW
static esp_err_t visit_result(bool cancelled)
{
    if (!wait_for(VISIT_DONE, 2500) || visit_id != expected_id || visit_channel != 1 ||
        visit_status != (cancelled ? WIFI_ROC_FAIL : WIFI_ROC_DONE)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    uint8_t ch, home;
    uint16_t aid;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
    if (esp_wifi_get_channel(&ch, &second) != ESP_OK || ch != CHANNEL ||
        esp_wifi_get_home_channel(&home, &second) != ESP_OK || home != CHANNEL ||
        esp_wifi_sta_get_aid(&aid) != ESP_OK || aid != joined_aid ||
        reason || switches || initial_joins != associations || initial_leases != leases) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t visit_start(char op)
{
    initial_joins = associations;
    initial_leases = leases;
    xEventGroupClearBits(events, VISIT_DONE);
    wifi_roc_req_t r = {
        .ifx = WIFI_IF_STA, .type = WIFI_ROC_REQ, .channel = 1, .wait_time_ms = 400,
    };
    esp_err_t err;
    if (op == 'x') {
        esp_now_remain_on_channel_t peer = {
            .type = WIFI_ROC_REQ, .channel = r.channel, .wait_time_ms = r.wait_time_ms,
        };
        err = esp_now_remain_on_channel(&peer);
        expected_id = peer.op_id;
    } else {
        err = esp_wifi_remain_on_channel(&r);
        expected_id = r.op_id;
    }
    if (err != ESP_OK) {
        return err;
    }
    uint8_t ch = CHANNEL, home;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
    for (unsigned i = 0; i < 75 && ch != 1; ++i) {
        vTaskDelay(1);
        err = esp_wifi_get_channel(&ch, &second);
        if (err != ESP_OK) {
            return err;
        }
    }
    if (ch != 1 || esp_wifi_get_home_channel(&home, &second) != ESP_OK || home != CHANNEL) {
        return ESP_ERR_TIMEOUT;
    }
    if (op == 'x') {
        return visit_result(false);
    }
    if (op != 'e') {
        return ESP_OK;
    }
    r.type = WIFI_ROC_CANCEL;
    err = esp_wifi_remain_on_channel(&r);
    return err == ESP_OK ? visit_result(true) : err;
}
#endif

static esp_err_t move_channel(uint8_t target)
{
    if (mode == WIFI_MODE_AP) {
#ifdef CONFIG_CEDARMAC_IDF_API
        return cedarmac_ap_switch_channel(target);
#else
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    for (unsigned i = 0; i < 100 && !switches && !reason; ++i) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    wifi_ap_record_t info;
    uint8_t ch, home;
    uint16_t aid;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_ABOVE;
    if (switches != 1 || reason || old_channel != (target == CHANNEL ? 1 : CHANNEL) ||
        new_channel != target || esp_wifi_get_channel(&ch, &second) != ESP_OK || ch != target ||
        second != WIFI_SECOND_CHAN_NONE || esp_wifi_get_home_channel(&home, &second) != ESP_OK ||
        home != target || esp_wifi_sta_get_ap_info(&info) != ESP_OK || info.primary != target ||
        esp_wifi_sta_get_aid(&aid) != ESP_OK || aid != joined_aid) {
        return ESP_FAIL;
    }
    switches = 0;
    return ESP_OK;
}

static esp_err_t client(void)
{
    if (!wait_for(LEASE, 3000) || !client_ip || joined <= left) {
        return ESP_ERR_TIMEOUT;
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    // The ESP-IDF reference station reuses its SAE session on the second join.
    unsigned expected = expect_owe ? OWE_AUTH : !expect_sae ? PSK_AUTH :
                        joined == 1 ? FULL_SAE : CACHED_SAE;
    if (ap_auth_path != expected) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    ap_auth_path = 0;
#endif
    wifi_sta_list_t list;
    wifi_sta_mac_ip_list_t ips;
    uint16_t aid;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num != 1 ||
        !list.sta[0].phy_11n || esp_wifi_ap_get_sta_aid(list.sta[0].mac, &aid) != ESP_OK || !aid ||
        esp_wifi_ap_get_sta_list_with_ip(&list, &ips) != ESP_OK || ips.num != 1 ||
        memcmp(ips.sta[0].mac, list.sta[0].mac, 6) || ips.sta[0].ip.addr != client_ip) {
        return ESP_FAIL;
    }
#ifdef CONFIG_CEDARMAC_AP_STATS
    first_client_aid = aid;
    first_client_ip = client_ip;
#endif
    return ESP_OK;
}

#ifdef PAIR_ESPNOW
// The AP and the associated station are also one another's ESP-NOW peers.
// Only the AP echoes, and only to the client from this test association.
static void window_receive(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (len != 4 || memcmp(data, "win", 3) || memcmp(info->src_addr, window_peer, 6)) {
        return;
    }
    if (window_responder) {
        esp_now_send(window_peer, data, len);
    } else if (data[3] == window_token) {
        echo_at = esp_timer_get_time();
        xEventGroupSetBits(events, WINDOW_ECHO);
    }
}

#ifdef CONFIG_CEDARMAC_KEY_SPLIT
static esp_err_t reserve_keys(unsigned count)
{
    // The station-only round releases the last AP slot. Select STA
    // before requesting all ten entries for ESP-NOW.
    unsigned ap_slots, now_slots;
    if (count == 10 && esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) {
        return ESP_ERR_WIFI_MODE;
    }
    if ((count != 6 && cedarmac_set_key_split(count) != ESP_OK) ||
        cedarmac_get_key_split(&ap_slots, &now_slots) != ESP_OK ||
        now_slots != count || ap_slots != 10 - count) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t occupy_keys(void)
{
    unsigned ap_slots, now_slots;
    if (cedarmac_get_key_split(&ap_slots, &now_slots) != ESP_OK || !now_slots ||
        cedarmac_set_key_split(0) != ESP_ERR_WIFI_NOT_STOPPED) {
        return ESP_ERR_INVALID_STATE;
    }
    // Only the last key will carry traffic. Each dummy peer has a
    // distinct, locally administered address and a throwaway LMK.
    for (unsigned i = 1; i < now_slots; ++i) {
        esp_now_peer_info_t p = {.peer_addr = {2, 0, 0, 0, 2, i},
                                 .ifidx = WIFI_IF_STA, .encrypt = true};
        esp_fill_random(p.lmk, sizeof(p.lmk));
        esp_err_t err = esp_now_add_peer(&p);
        wipe(&p, sizeof(p));
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
#endif

static esp_err_t window_pair(bool responder, const uint8_t *keys)
{
    esp_now_peer_info_t peer = {.channel = CHANNEL};
    if (responder) {
        wifi_sta_list_t list;
        if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num != 1) {
            return ESP_ERR_INVALID_STATE;
        }
        peer.ifidx = WIFI_IF_AP;
        memcpy(window_peer, list.sta[0].mac, 6);
    } else {
        wifi_ap_record_t record;
        if (esp_wifi_sta_get_ap_info(&record) != ESP_OK) {
            return ESP_ERR_INVALID_STATE;
        }
        peer.ifidx = WIFI_IF_STA;
        memcpy(window_peer, record.bssid, 6);
    }
    memcpy(peer.peer_addr, window_peer, 6);
    window_responder = responder;
    esp_err_t err = esp_now_init();
    if (err == ESP_OK && keys) {
        err = esp_now_set_pmk(keys);
        peer.encrypt = true;
        memcpy(peer.lmk, keys + 16, sizeof(peer.lmk));
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
        if (err == ESP_OK) {
            err = occupy_keys();
        }
#endif
    }
    if (err == ESP_OK) {
        err = esp_now_add_peer(&peer);
    }
    wipe(&peer, sizeof(peer));
    return err == ESP_OK ? esp_now_register_recv_cb(window_receive) : err;
}

static esp_err_t pair_encrypted(bool responder, const char *hex)
{
    uint8_t keys[32] = {0};
    if (strlen(hex) != 2 * sizeof(keys) || strspn(hex, "0123456789abcdef") != 2 * sizeof(keys)) {
        return ESP_ERR_INVALID_ARG;
    }
    for (unsigned i = 0; i < 2 * sizeof(keys); ++i) {
        unsigned digit = hex[i] <= '9' ? hex[i] - '0' : hex[i] - 'a' + 10;
        keys[i / 2] = keys[i / 2] * 16 + digit;
    }
    esp_err_t err = window_pair(responder, keys);
    wipe(keys, sizeof(keys));
    return err;
}

static esp_err_t send_echo(void)
{
    uint8_t request[] = {'w', 'i', 'n', ++window_token};
    esp_err_t err = esp_now_send(window_peer, request, sizeof(request));
    if (err != ESP_OK) {
        return err;
    }
    return wait_for(WINDOW_ECHO, 500) ? ESP_OK : ESP_ERR_TIMEOUT;
}

static esp_err_t window_test(unsigned policy)
{
    unsigned width = policy == 1 ? 20 : 60;
    if (mode != WIFI_MODE_STA ||
        esp_wifi_set_ps(policy == 1 ? WIFI_PS_MIN_MODEM : WIFI_PS_MAX_MODEM) != ESP_OK ||
        esp_now_set_wake_window(width) != ESP_OK ||
        esp_wifi_connectionless_module_set_wake_interval(policy * 100) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    // Discard setup events and allow PM=1 and the first TIM to settle.
    vTaskDelay(pdMS_TO_TICKS(1400));
    uint32_t previous = 0;
    slowest_echo = 0;
    for (unsigned i = 0; i < WINDOW_COUNT; ++i) {
        xEventGroupClearBits(events, WINDOW_START | WINDOW_ECHO);
        if (!wait_for(WINDOW_START, 750)) {
            return ESP_ERR_TIMEOUT;
        }
        uint32_t start = window_at;
        if (i) {
            window_gaps[i - 1] = start - previous;
        }
        previous = start;
        esp_err_t err = send_echo();
        if (err != ESP_OK) {
            return err;
        }
        unsigned us = echo_at - start;
        if (us > slowest_echo) {
            slowest_echo = us;
        }
    }
    return associations == 1 && leases == 1 && !reason ? ESP_OK : ESP_ERR_INVALID_STATE;
}
#endif

static esp_err_t stop(void)
{
    if (running) {
        esp_err_t err = esp_wifi_stop();
        if (err != ESP_OK) {
            return err;
        }
        running = false;
        if (!wait_for(STOPPED, 3000)) {
            return ESP_ERR_TIMEOUT;
        }
    }
    return ESP_OK;
}

enum { AP_STARTED = 8192 };
typedef struct {
    wifi_event_home_channel_change_t home[2];
    unsigned changes, before_start, starts;
} startup_trace_t;

static void record_startup(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    startup_trace_t *trace = arg;
    if (id == WIFI_EVENT_HOME_CHANNEL_CHANGE) {
        if (trace->changes < 2) {
            trace->home[trace->changes] = *(const wifi_event_home_channel_change_t *)data;
        }
        ++trace->changes;
    } else if (id == WIFI_EVENT_AP_START) {
        trace->before_start = trace->changes;
        ++trace->starts;
        xEventGroupSetBits(events, AP_STARTED);
    }
}

// The host first starts and stops an idle station on channel 1. Check
// the transition to channel 6 and a restart without changing the profile.
static esp_err_t ap_start_events(const char *profile)
{
    esp_err_t err = set_profiles(profile);
    if (err == ESP_OK) {
        err = esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW20);
    }
    if (err != ESP_OK) {
        return err;
    }
    static startup_trace_t trace;
    esp_event_handler_instance_t handler;
    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, record_startup, &trace, &handler);
    if (err != ESP_OK) {
        return err;
    }
    for (unsigned round = 0; round < 2 && err == ESP_OK; ++round) {
        trace = (startup_trace_t){0};
        xEventGroupClearBits(events, AP_STARTED | STOPPED);
        err = esp_wifi_start();
        if (err != ESP_OK) {
            break;
        }
        running = true;
        uint8_t primary = 0;
        wifi_second_chan_t secondary = WIFI_SECOND_CHAN_NONE;
        err = wait_for(AP_STARTED, 3000) ? esp_wifi_get_home_channel(&primary, &secondary) : ESP_ERR_TIMEOUT;
        // AP_STOP follows all startup callbacks on the same event loop.
        esp_err_t stopped = stop();
        if (err != ESP_OK || stopped != ESP_OK) {
            err = err == ESP_OK ? stopped : err;
            break;
        }
        const wifi_event_home_channel_change_t *first = &trace.home[0], *last = &trace.home[1];
        if (trace.changes != 2 || trace.before_start != 2 || trace.starts != 1 ||
            first->old_chan != (round ? CHANNEL : 1) || first->old_snd != WIFI_SECOND_CHAN_NONE ||
            first->new_chan != CHANNEL || first->new_snd != WIFI_SECOND_CHAN_ABOVE ||
            last->old_chan != CHANNEL || last->old_snd != WIFI_SECOND_CHAN_ABOVE ||
            last->new_chan != CHANNEL || last->new_snd != WIFI_SECOND_CHAN_NONE ||
            primary != CHANNEL || secondary != WIFI_SECOND_CHAN_NONE) {
            printf("Pair AP start %u changes %u before %u starts %u moves %u,%u-%u,%u %u,%u-%u,%u home %u,%u\n",
                   round + 1, trace.changes, trace.before_start, trace.starts,
                   first->old_chan, first->old_snd, first->new_chan, first->new_snd,
                   last->old_chan, last->old_snd, last->new_chan, last->new_snd, primary, secondary);
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    esp_err_t removed = esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, handler);
    return err == ESP_OK ? removed : err;
}

#ifdef PAIR_RRM
static esp_err_t report_test(bool enabled)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    if (mode == WIFI_MODE_AP) {
        cedarmac_neighbor_t entry = {
            .operating_class = 81, .channel = neighbor_channel, .phy_type = 7,
            .has_preference = true, .preference = 200,
        };
        if (esp_wifi_get_mac(WIFI_IF_AP, entry.bssid) != ESP_OK) {
            return ESP_FAIL;
        }
        alternate(entry.bssid);
        return cedarmac_ap_set_neighbors(enabled ? &entry : NULL, enabled);
    }
#endif
    wifi_ap_record_t r;
    if (!esp_rrm_is_rrm_supported_connection() || esp_wifi_sta_get_ap_info(&r) != ESP_OK) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    memcpy(neighbor_bssid, r.bssid, 6);
    alternate(neighbor_bssid);
    unsigned previous = 0;
    for (unsigned i = 0; i < (enabled ? 2 : 1); ++i) {
        xEventGroupClearBits(events, REPORT);
        if (esp_rrm_send_neighbor_report_request() || !wait_for(REPORT, 1800)) {
            return ESP_ERR_TIMEOUT;
        }
        unsigned token = report_token;
        if (enabled ? (!token || token > 255 || token == previous) : token != 0) {
            return ESP_FAIL;
        }
        previous = token;
    }
    return ESP_OK;
}
#endif

#ifdef PAIR_BTM
static esp_err_t transition_query(void)
{
    wifi_ap_record_t r;
    if (!esp_wnm_is_btm_supported_connection() || esp_wifi_sta_get_ap_info(&r) != ESP_OK) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint8_t *m = r.bssid;
    alternate(m);
    char list[80];
    snprintf(list, sizeof(list), " neighbor=%02x:%02x:%02x:%02x:%02x:%02x,0x0000,81,%u,7,0301c8",
             m[0], m[1], m[2], m[3], m[4], m[5], (unsigned)neighbor_channel);
    return esp_wnm_send_bss_transition_mgmt_query(REASON_RSSI, list, 0) ? ESP_FAIL : ESP_OK;
}
#endif

#ifdef CONFIG_CEDARMAC_IDF_API
static esp_err_t check_ft(cedarmac_ft_status_t expected)
{
    cedarmac_ft_status_t status;
    esp_err_t err;
    if (mode == WIFI_MODE_AP) {
        wifi_sta_list_t list;
        uint16_t aid;
        if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num != 1 ||
            esp_wifi_ap_get_sta_aid(list.sta[0].mac, &aid) != ESP_OK || !aid) {
            return ESP_ERR_NOT_FOUND;
        }
        err = cedarmac_ap_get_ft_status(aid, &status);
        if (expect_sae && expected == CEDARMAC_FT_HANDOFF && ap_auth_path != FT_SAE_AUTH) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        ap_auth_path = 0;
    } else {
        if (expected_auth == WIFI_AUTH_WPA3_PSK &&
            (auth_path != (expected == CEDARMAC_FT_HANDOFF ? FT_SAE_AUTH : FULL_SAE) ||
             associated_auth != WIFI_AUTH_WPA3_PSK)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        auth_path = 0;
        err = cedarmac_sta_get_ft_status(&status);
    }
    return err != ESP_OK ? err : status == expected ? ESP_OK : ESP_FAIL;
}

static esp_err_t transition_result(bool query)
{
    wifi_sta_list_t list;
    uint16_t aid;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num != 1 ||
        esp_wifi_ap_get_sta_aid(list.sta[0].mac, &aid) != ESP_OK || !aid) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!query && cedarmac_ap_request_transition(aid) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    cedarmac_transition_t r = {0};
    for (int i = 0; i < 275; ++i) {
        if (cedarmac_ap_get_transition(aid, &r) != ESP_OK) {
            return ESP_ERR_NOT_FOUND;
        }
        if (r.token && r.query == query && r.answered) {
            if (query && (r.reason != REASON_RSSI || r.candidates != 1)) {
                return ESP_ERR_INVALID_ARG;
            }
            if (neighbor_channel == CHANNEL) {
                uint8_t expected[6];
                if (esp_wifi_get_mac(WIFI_IF_AP, expected) != ESP_OK) {
                    return ESP_FAIL;
                }
                alternate(expected);
                return !r.status && !memcmp(r.target, expected, 6) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
            }
            // Channel 11 intentionally has no matching BSS.
            return r.status == 7 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return r.token ? ESP_ERR_TIMEOUT : ESP_ERR_NOT_SUPPORTED;
}

static uint8_t target[6], target_channel;
static uint8_t original[6];
static uint32_t lease;

enum { STREAM_READY = 32, STREAM_DONE = 64, STREAM_COUNT = 40 };
static uint32_t last_old, first_new, received;
static unsigned before_move;
static atomic_bool streaming;

static void stream_reply(esp_ping_handle_t h, void *ctx)
{
    uint32_t now = esp_timer_get_time();
    if (associations == before_move && !reason) {
        last_old = now;
        if (++received == 3) {
            xEventGroupSetBits(events, STREAM_READY);
        }
    } else if (associations == before_move + 1 && !first_new) {
        first_new = now;
    }
}

static void stream_end(esp_ping_handle_t h, void *ctx)
{
    esp_ping_get_profile(h, ESP_PING_PROF_REPLY, &received, sizeof(received));
    esp_ping_delete_session(h);
    streaming = false;
    xEventGroupSetBits(events, STREAM_DONE);
}

static esp_err_t stream_start(void)
{
    esp_netif_ip_info_t ip;
    if (mode != WIFI_MODE_STA || streaming || !associations || reason || leases != 1 ||
        esp_netif_get_ip_info(station, &ip) != ESP_OK || !ip.gw.addr) {
        return ESP_ERR_INVALID_STATE;
    }
    before_move = associations;
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.count = STREAM_COUNT;
    cfg.interval_ms = 50;
    cfg.timeout_ms = 100;
    cfg.data_size = 64;
    cfg.interface = esp_netif_get_netif_impl_index(station);
    ip_addr_set_ip4_u32(&cfg.target_addr, ip.gw.addr);
    esp_ping_callbacks_t cb = {.on_ping_success = stream_reply, .on_ping_end = stream_end};
    esp_ping_handle_t session;
    esp_err_t err = esp_ping_new_session(&cfg, &cb, &session);
    if (err != ESP_OK) {
        return err;
    }
    xEventGroupClearBits(events, STREAM_READY | STREAM_DONE);
    last_old = first_new = received = 0;
    streaming = true;
    err = esp_ping_start(session);
    if (err != ESP_OK) {
        streaming = false;
        esp_ping_delete_session(session);
        return err;
    }
    return wait_for(STREAM_READY, 1000) ? ESP_OK : ESP_ERR_TIMEOUT;
}

static esp_err_t roam_test(char op)
{
    if (op == '4' || op == '9') {
        uint8_t mac[6];
        if (mode != WIFI_MODE_AP || esp_wifi_get_mac(WIFI_IF_AP, mac) != ESP_OK || stop() != ESP_OK) {
            return ESP_FAIL;
        }
        alternate(mac);
        if (op == '9') {
            wifi_config_t cfg = {0};
            esp_err_t err = esp_wifi_get_config(WIFI_IF_AP, &cfg);
            if (err == ESP_OK) {
                cfg.ap.channel = cfg.ap.channel == CHANNEL ? 11 : CHANNEL;
                err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
                if (err == ESP_OK && domain_ap) {
                    err = cedarmac_ap_set_mobility_domain(domain);
                }
            }
            wipe(&cfg, sizeof(cfg));
            if (err != ESP_OK) {
                return err;
            }
        }
        if (esp_wifi_set_mac(WIFI_IF_AP, mac) != ESP_OK || esp_wifi_start() != ESP_OK) {
            return ESP_FAIL;
        }
        running = true;
        return ESP_OK;
    }
    wifi_ap_record_t info;
    esp_netif_ip_info_t ip;
    if (op != '5') {
        if (esp_wifi_sta_get_ap_info(&info) != ESP_OK ||
            esp_netif_get_ip_info(station, &ip) != ESP_OK || !ip.ip.addr) {
            return ESP_FAIL;
        }
        memcpy(target, info.bssid, sizeof(target));
        target_channel = op == '7' ? (info.primary == CHANNEL ? 11 : CHANNEL) : info.primary;
        if (op == '2' || op == 'j') {
            memcpy(original, info.bssid, sizeof(original));
            lease = ip.ip.addr;
        } else if (ip.ip.addr != lease) {
            return ESP_FAIL;
        }
    }
    if (op == 'j') {
        // Record the expected destination. Only the BTM request may
        // trigger a move in this test.
        alternate(target);
        neighbor_channel = CHANNEL;
        return ESP_OK;
    }
    if (op == '3' || op == '7') {
        alternate(target);
        esp_err_t err = cedarmac_roam(target, target_channel);
        if (err != ESP_OK || op == '3') {
            return err;
        }
        // Keep the old AP alive until the station has acknowledged
        // buffering and actually left the home channel.
        for (unsigned i = 0; i < 100; ++i) {
            uint8_t current;
            wifi_second_chan_t second;
            if (esp_wifi_get_channel(&current, &second) == ESP_OK && current == target_channel) {
                return ESP_OK;
            }
            vTaskDelay(1);
        }
        return ESP_ERR_TIMEOUT;
    }
    if (op == '2' && cedarmac_roam(NULL, 0) != ESP_OK) {
        return ESP_FAIL;
    }
    bool away = false;
    for (unsigned i = 0; i < 900; ++i) {
        bool active;
        uint8_t current, home;
        wifi_second_chan_t second;
        if (cedarmac_roaming(&active) != ESP_OK ||
            esp_wifi_get_channel(&current, &second) != ESP_OK ||
            esp_wifi_get_home_channel(&home, &second) != ESP_OK || (op == '2' && home != CHANNEL)) {
            return ESP_FAIL;
        }
        away |= current != home;
        if (!active && (op == '2' || associations == before_move + 1)) {
            if (esp_wifi_sta_get_ap_info(&info) != ESP_OK || memcmp(info.bssid, target, 6) ||
                esp_netif_get_ip_info(station, &ip) != ESP_OK || ip.ip.addr != lease || leases != 1 ||
                current != home || home != target_channel || info.primary != home ||
                info.authmode != expected_record) {
                return ESP_FAIL;
            }
            if (op == '2') {
                return away && !reason && associations == 1 ? ESP_OK : ESP_FAIL;
            }
            if (reason != WIFI_REASON_ROAMING ||
                (associations % 2 && memcmp(info.bssid, original, sizeof(original)))) {
                return ESP_FAIL;
            }
            // Require a fresh disconnect event for each move and the
            // explicit disconnect that ends the test.
            xEventGroupClearBits(events, LOST);
            reason = 0;
            return ESP_OK;
        }
        vTaskDelay(1);
    }
    return ESP_ERR_TIMEOUT;
}
#endif

// The paired test uses two distinct slots for each of the five frame
// types. Count only our fixed test markers. Never log received IE data.
static void vendor_rx(void *ctx, wifi_vendor_ie_type_t type, const uint8_t source[6],
                      const vendor_ie_data_t *ie, int rssi)
{
    if (ctx != &vendor_seen || (unsigned)type > WIFI_VND_IE_TYPE_ASSOC_RESP ||
        !source || (source[0] & 1) || !ie || ie->length != 8 || rssi < -128 || rssi > 10) {
        return;
    }
    for (unsigned i = 0; i < 2; ++i) {
        const uint8_t marker[] = {221, 8, 2, 0, 1, 0x40 + i, 0xce, OTHER, type, i};
        if (!memcmp(ie, marker, sizeof(marker))) {
            atomic_fetch_or(&vendor_seen, 1u << (2 * type + i));
        }
    }
}

static void observe_rates(void *data, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *pkt = data;
    test_rates_t rates;
    if (!pkt || type != WIFI_PKT_MGMT || pkt->rx_ctrl.rx_state || pkt->rx_ctrl.sig_len < 4 ||
        !test_rates(pkt->payload, pkt->rx_ctrl.sig_len - 4, OTHER, &rates)) {
        return;
    }
    unsigned bit = 1u << rates.kind;
    if (rates.legacy) {
        atomic_fetch_or(&rates_b, bit);
    }
    if (rates.ofdm) {
        atomic_fetch_or(&rates_g, bit);
    }
    if (!pkt->rx_ctrl.sig_mode && pkt->rx_ctrl.rate == WIFI_PHY_RATE_1M_L) {
        atomic_fetch_or(&sent_b, bit);
    } else if (!pkt->rx_ctrl.sig_mode && pkt->rx_ctrl.rate == WIFI_PHY_RATE_6M) {
        atomic_fetch_or(&sent_g, bit);
    } else {
        atomic_fetch_or(&unexpected, bit);
    }
}

static esp_err_t rate_check(bool start)
{
    if (!start) {
        esp_err_t err = esp_wifi_set_promiscuous(false);
        return err == ESP_OK ? esp_wifi_set_promiscuous_rx_cb(NULL) : err;
    }
    rates_b = rates_g = sent_b = sent_g = unexpected = 0;
    wifi_promiscuous_filter_t filter = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
    esp_err_t err = esp_wifi_set_promiscuous_filter(&filter);
    if (err == ESP_OK) {
        err = esp_wifi_set_promiscuous_rx_cb(observe_rates);
    }
    return err == ESP_OK ? esp_wifi_set_promiscuous(true) : err;
}

static void sample_beacon(void *data, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *pkt = data;
    unsigned i = samples;
    if (i < POWER_SAMPLES && type == WIFI_PKT_MGMT && pkt && !pkt->rx_ctrl.rx_state &&
        pkt->rx_ctrl.sig_len >= 40 && pkt->payload[0] == 0x80 &&
        !memcmp(pkt->payload + 10, power_peer, 6) && !memcmp(pkt->payload + 16, power_peer, 6)) {
        signal_dbm[i] = pkt->rx_ctrl.rssi;
        samples = i + 1;
    }
}

static esp_err_t sample_signal(void)
{
    wifi_ap_record_t peer;
    esp_err_t err = esp_wifi_sta_get_ap_info(&peer);
    if (err != ESP_OK) {
        return err;
    }
    memcpy(power_peer, peer.bssid, 6);
    samples = 0;
    wifi_promiscuous_filter_t filter = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
    err = esp_wifi_set_promiscuous_filter(&filter);
    if (err == ESP_OK) {
        err = esp_wifi_set_promiscuous_rx_cb(sample_beacon);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_promiscuous(true);
    }
    if (err != ESP_OK) {
        esp_wifi_set_promiscuous_rx_cb(NULL);
        return err;
    }
    // ESP-IDF's driver on an associated ESP32-C3 passes on only about one
    // beacon in ten, whichever driver the access point runs.
    for (unsigned i = 0; i < 340 && samples < POWER_SAMPLES; ++i) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    err = rate_check(false);
    if (err != ESP_OK || samples < POWER_SAMPLES) {
        return err != ESP_OK ? err : ESP_ERR_TIMEOUT;
    }
    int sum = 0;
    for (unsigned i = 0; i < POWER_SAMPLES; ++i) {
        sum += signal_dbm[i];
    }
    mean_rssi = sum / POWER_SAMPLES;
    return ESP_OK;
}

static esp_err_t vendor_test(char op)
{
    if (mode == WIFI_MODE_APSTA) {
        return ESP_ERR_INVALID_STATE;
    }
    // Install both slots, remove only slot 1, then remove slot 0 and
    // unregister after the second connection.
    bool enable = op == 'V';
    esp_err_t err = ESP_OK;
    if (enable) {
        vendor_seen = 0;
        err = esp_wifi_set_vendor_ie_cb(vendor_rx, &vendor_seen);
    } else if (op == 'Y') {
        err = esp_wifi_set_vendor_ie_cb(NULL, NULL);
    }
    for (unsigned type = 0; err == ESP_OK && type <= WIFI_VND_IE_TYPE_ASSOC_RESP; ++type) {
        bool request = type == WIFI_VND_IE_TYPE_PROBE_REQ || type == WIFI_VND_IE_TYPE_ASSOC_REQ;
        if (request != (mode == WIFI_MODE_STA)) {
            continue;
        }
        unsigned first = op == 'J' ? 1 : 0, last = op == 'Y' ? 0 : 1;
        for (unsigned i = first; i <= last && err == ESP_OK; ++i) {
            uint8_t marker[] = {221, 8, 2, 0, 1, 0x40 + i, 0xce, LOCAL, type, i};
            err = esp_wifi_set_vendor_ie(enable, type, i, enable ? marker : NULL);
            wipe(marker, sizeof(marker));
        }
    }
    return err;
}

#ifdef PAIR_LIGHT_SLEEP
static void sleep_snapshot(unsigned step)
{
    // The SDK reports successful esp_light_sleep_start calls separately
    // from idle time and rejected sleep attempts.
    ESP_ERROR_CHECK(esp_pm_dump_locks(stdout));
    if (step == 6) {
        // Static link maps omit the reference driver's dynamic buffers.
        const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        printf("PAIR HEAP %u %u\n", (unsigned)heap_caps_get_free_size(caps),
               (unsigned)heap_caps_get_largest_free_block(caps));
    }
    printf("WIRE SLEEP %u\n", step);
    fflush(stdout);
}

static esp_err_t light_sleep_test(wifi_ps_type_t policy)
{
    esp_pm_config_t config;
    if (mode != WIFI_MODE_STA || esp_pm_get_configuration(&config) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
#ifndef CONFIG_CEDARMAC_IDF_API
    config.light_sleep_enable = true;
    if (esp_pm_configure(&config) != ESP_OK) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif
    if (!config.light_sleep_enable || associations != 1 || leases != 1 || reason) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_netif_ip_info_t ip, after;
    if (esp_netif_get_ip_info(station, &ip) != ESP_OK || !ip.ip.addr) {
        return ESP_ERR_INVALID_STATE;
    }
    // Stop the one-tick console polling loop during the test. The host
    // sends commands only to the AP while this station can be asleep.
    sleep_snapshot(0);
    vTaskDelay(pdMS_TO_TICKS(800)); // WIFI_PS_NONE
    sleep_snapshot(1);
    esp_err_t err = esp_wifi_force_wakeup_acquire();
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_ps(policy);
    vTaskDelay(pdMS_TO_TICKS(1000));
    sleep_snapshot(2);
    esp_err_t release = esp_wifi_force_wakeup_release();
    if (err != ESP_OK || release != ESP_OK) {
        return ESP_FAIL;
    }
    vTaskDelay(pdMS_TO_TICKS(2350));
    sleep_snapshot(3);
    err = ping_host(false, 0); // Locally initiated traffic interrupts a modem nap.
    if (err == ESP_OK) {
        sleep_snapshot(4);
        vTaskDelay(pdMS_TO_TICKS(9100)); // The AP sends five spaced pings.
        sleep_snapshot(5);
    }
    if (esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK || err != ESP_OK) {
        return ESP_FAIL;
    }
    vTaskDelay(pdMS_TO_TICKS(800));
    sleep_snapshot(6);
    uint16_t aid;
    if (esp_wifi_sta_get_aid(&aid) != ESP_OK || aid != joined_aid ||
        esp_netif_get_ip_info(station, &after) != ESP_OK || after.ip.addr != ip.ip.addr ||
        reason || switches || associations != 1 || leases != 1) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}
#endif

#ifdef CONFIG_CEDARMAC_STA_WMM
// Match only the test UDP datagrams. Check the final QoS header after
// encapsulation, independently of how the scheduler classified the frame.
static atomic_uint tx_priorities;
extern size_t __real_sta_encapsulate(station_t *, const uint8_t *, size_t, uint8_t *);
size_t __wrap_sta_encapsulate(station_t *s, const uint8_t *eth, size_t len, uint8_t *out)
{
    size_t n = __real_sta_encapsulate(s, eth, len, out);
    if (n && len == 14 + 20 + 8 + 6 && !memcmp(eth + len - 6, "ac-tx", 5) &&
        eth[len - 1] < 8 && out[0] == 0x88 && out[24] == eth[len - 1]) {
        atomic_fetch_or(&tx_priorities, 1u << eth[len - 1]);
    }
    return n;
}
#endif

static esp_err_t priority_datagrams(bool downlink, int fixed_tid, bool full_mtu, bool paced)
{
    bool sender = downlink ? mode == WIFI_MODE_AP : mode == WIFI_MODE_STA;
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(mode == WIFI_MODE_STA ? station : ap, &ip) != ESP_OK ||
        (ip.gw.addr != ESP_IP4TOADDR(192, 168, 5, 1) &&
         ip.gw.addr != ESP_IP4TOADDR(192, 168, 4, 1))) {
        return ESP_ERR_INVALID_STATE;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return ESP_ERR_NO_MEM;
    }
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(40715)};
    // Leave one extra receive byte to catch oversized datagrams.
    size_t size = full_mtu ? 1472 : 6;
    uint8_t *packet = malloc(size + 1);
    if (!packet) {
        close(fd);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t result = ESP_FAIL;
    if (sender) {
#ifdef CONFIG_CEDARMAC_STA_WMM
        atomic_store(&tx_priorities, 0);
#else
        if (!downlink && fixed_tid < 0) {
            result = ESP_ERR_NOT_SUPPORTED;
            goto done;
        }
#endif
        addr.sin_addr.s_addr = downlink ? atomic_load(&client_ip) : ip.gw.addr;
        if (!addr.sin_addr.s_addr) {
            result = ESP_ERR_INVALID_STATE;
            goto done;
        }
        for (uint8_t i = 0; i < 8; ++i) {
            // A sleeping client has four buffer slots. Leave one listen
            // interval between bursts so each can use two service periods.
            if (paced && i == 4) {
                vTaskDelay(pdMS_TO_TICKS(950));
            }
            memcpy(packet, "ac-tx", 5);
            for (size_t j = 5; j < size; ++j) {
                packet[j] = (uint8_t)(i + j - 5);
            }
            int tos = (fixed_tid < 0 ? i : fixed_tid) << 5;
            if (setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos)) ||
                sendto(fd, packet, size, 0, (struct sockaddr *)&addr, sizeof(addr)) != (ssize_t)size) {
                goto done;
            }
        }
#ifdef CONFIG_CEDARMAC_STA_WMM
        if (fixed_tid < 0) {
            for (int i = 0; i < 100 && atomic_load(&tx_priorities) != 255; ++i) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            printf("WIRE PRIORITY %u\n", atomic_load(&tx_priorities));
        }
#endif
    } else {
        struct timeval timeout = {.tv_sec = 2};
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
            bind(fd, (struct sockaddr *)&addr, sizeof(addr))) {
            goto done;
        }
        unsigned seen = 0;
        for (int i = 0; i < 8; ++i) {
            socklen_t len = sizeof(addr);
            ssize_t n = recvfrom(fd, packet, size + 1, 0, (struct sockaddr *)&addr, &len);
            if (n != (ssize_t)size || memcmp(packet, "ac-tx", 5) || packet[5] >= 8 ||
                ((addr.sin_addr.s_addr ^ ip.gw.addr) & htonl(0xffffff00))) {
                break;
            }
            for (size_t j = 6; j < size; ++j) {
                if (packet[j] != (uint8_t)(packet[5] + j - 5)) {
                    goto done;
                }
            }
            seen |= 1u << packet[5];
        }
        printf("WIRE PRIORITY %u\n", seen);
    }
    result = ESP_OK;
done:
    free(packet);
    close(fd);
    return result;
}

// Keep the rate-limit experiment on the first station in this test BSS.
static esp_err_t downlink_limit(bool sender, bool cap)
{
    enum { COUNT = 16, PAYLOAD = 1200 };
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(sender ? ap : station, &ip) != ESP_OK ||
        ip.gw.addr != ESP_IP4TOADDR(192, 168, 4, 1)) {
        return ESP_ERR_INVALID_STATE;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return ESP_ERR_NO_MEM;
    }
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(40716)};
    uint8_t packet[PAYLOAD] = {0};
    esp_err_t result = ESP_FAIL;
    if (sender) {
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
        cedarmac_ap_stats_t before, after;
        unsigned rate = cap ? 8 : 0;
        if (!first_client_ip || cedarmac_ap_get_peer_stats(first_client_aid, &before) != ESP_OK ||
            cedarmac_ap_set_peer_limit(first_client_aid, before.association + 1, rate) != ESP_ERR_NOT_FOUND ||
            cedarmac_ap_set_peer_limit(first_client_aid, before.association, rate) != ESP_OK) {
            goto done;
        }
        addr.sin_addr.s_addr = first_client_ip;
        memcpy(packet, "cedar-rate", 10);
        for (int i = 0; i < COUNT; ++i) {
            packet[10] = i;
            if (sendto(fd, packet, sizeof(packet), 0, (struct sockaddr *)&addr, sizeof(addr)) != sizeof(packet)) {
                goto done;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (cedarmac_ap_get_peer_stats(first_client_aid, &after) != ESP_OK ||
            after.association != before.association || after.limit_kbps != rate ||
            after.tx_errors != before.tx_errors || after.dropped_full != before.dropped_full) {
            goto done;
        }
        printf("WIRE RATE %u %u %u\n", (unsigned)(after.limited - before.limited),
               (unsigned)(after.acked - before.acked), (unsigned)(after.airtime_us - before.airtime_us));
#else
        result = ESP_ERR_NOT_SUPPORTED;
        goto done;
#endif
    } else {
        struct timeval timeout = {.tv_sec = 1};
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
            bind(fd, (struct sockaddr *)&addr, sizeof(addr))) {
            goto done;
        }
        puts("WIRE LISTENING");
        fflush(stdout);
        unsigned seen = 0;
        int64_t end = esp_timer_get_time() + 2500000;
        while (esp_timer_get_time() < end && seen != (1u << COUNT) - 1) {
            socklen_t len = sizeof(addr);
            int n = recvfrom(fd, packet, sizeof(packet), 0, (struct sockaddr *)&addr, &len);
            if (n == PAYLOAD && addr.sin_addr.s_addr == ip.gw.addr &&
                !memcmp(packet, "cedar-rate", 10) && packet[10] < COUNT) {
                seen |= 1u << packet[10];
            }
        }
        printf("WIRE RECEIVED %u\n", (unsigned)__builtin_popcount(seen));
    }
    result = ESP_OK;
done:
    close(fd);
    return result;
}

// Check that a retained client can still decrypt group traffic. Restrict
// the destination and payload to this fixture's private test network.
static esp_err_t group_datagrams(bool sender, char mode)
{
    enum { COUNT = 8, PORT = 40713 };
    esp_netif_ip_info_t ip;
    esp_netif_t *iface = sender ? ap : station;
    unsigned network = mode == '5' ? 5 : 4;
    if (mode == '5') {
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
        if (sender) {
            iface = esp_netif_get_handle_from_ifkey(CEDARMAC_VIRTUAL_AP_IFKEY);
        }
#endif
        mode = 0;
    }
    if (!iface || esp_netif_get_ip_info(iface, &ip) != ESP_OK ||
        ip.gw.addr != ESP_IP4TOADDR(192, 168, network, 1)) {
        return ESP_ERR_INVALID_STATE;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return ESP_ERR_NO_MEM;
    }
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    struct timeval timeout = {.tv_sec = 1};
    unsigned seen = 0;
    esp_err_t result = ESP_FAIL;
    int enable = 1;
    const uint32_t group = ESP_IP4TOADDR(239, 255, 4, 13);
    if (sender) {
        if (mode == 'r' || (!mode && setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &enable, sizeof(enable)))) {
            goto done;
        }
        addr.sin_addr.s_addr = mode ? group : ESP_IP4TOADDR(192, 168, network, 255);
        for (uint8_t i = 0; i < COUNT; ++i) {
            uint8_t packet[] = {'c','e','d','a','r', i};
            if (sendto(fd, packet, sizeof(packet), 0, (struct sockaddr *)&addr, sizeof(addr)) != sizeof(packet)) {
                goto done;
            }
            vTaskDelay(pdMS_TO_TICKS(225));
        }
    } else {
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
            bind(fd, (struct sockaddr *)&addr, sizeof(addr))) {
            goto done;
        }
        if (mode) {
            struct ip_mreq membership = {
                .imr_multiaddr.s_addr = group, .imr_interface.s_addr = ip.ip.addr,
            };
            if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership))) {
                goto done;
            }
            puts("WIRE LISTENING");
            fflush(stdout);
        }
        int64_t end = esp_timer_get_time() + 5000000;
        while (esp_timer_get_time() < end && seen != (1u << COUNT) - 1) {
            uint8_t packet[8];
            socklen_t len = sizeof(addr);
            int n = recvfrom(fd, packet, sizeof(packet), 0, (struct sockaddr *)&addr, &len);
            uint32_t source = addr.sin_addr.s_addr;
            bool peer = mode == 'r' ? (source & htonl(0xffffff00)) == ESP_IP4TOADDR(192, 168, 4, 0) &&
                        source != ip.gw.addr && source != ip.ip.addr : source == ip.gw.addr;
            if (n == 6 && peer && !memcmp(packet, "cedar", 5) && packet[5] < COUNT) {
                seen |= 1u << packet[5];
            }
        }
        printf("WIRE GROUP %u\n", (unsigned)__builtin_popcount(seen));
    }
    result = ESP_OK;
done:
    close(fd);
    return result;
}

#ifdef CONFIG_CEDARMAC_IDF_API
static bool sync_events(void)
{
    return esp_event_post(PAIR_BARRIER, 0, NULL, 0, pdMS_TO_TICKS(1000)) == ESP_OK &&
           wait_for(ROLE_SYNC, 2000);
}
#endif

// The temporary Linux AP has no DHCP server or upstream connection.
static esp_err_t local_address(void)
{
    esp_err_t err = esp_netif_dhcpc_stop(station);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        return err;
    }
    esp_netif_ip_info_t ip = {0};
    ip.ip.addr = ESP_IP4TOADDR(192, 168, 5, 2);
    ip.gw.addr = ESP_IP4TOADDR(192, 168, 5, 1);
    ip.netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0);
    return esp_netif_set_ip_info(station, &ip);
}

#ifdef CONFIG_CEDARMAC_IDF_API
static esp_err_t change_roles(char op)
{
    if (!sync_events()) {
        return ESP_ERR_TIMEOUT;
    }
    role_order = 0;
    wifi_mode_t next = op == 'B' ? WIFI_MODE_APSTA : op == 'A' ? WIFI_MODE_AP : WIFI_MODE_STA;
    bool blocked = op == 'X';
    esp_err_t err = esp_wifi_set_mode(next);
    if (err != (blocked ? ESP_ERR_WIFI_STATE : ESP_OK)) {
        return err == ESP_OK ? ESP_FAIL : err;
    }
    wifi_mode_t actual;
    uint8_t channel;
    wifi_second_chan_t secondary;
    if (!sync_events() || esp_wifi_get_mode(&actual) != ESP_OK ||
        actual != (blocked ? mode : next) || esp_wifi_get_channel(&channel, &secondary) != ESP_OK ||
        channel != CHANNEL || secondary != WIFI_SECOND_CHAN_NONE) {
        return ESP_ERR_INVALID_STATE;
    }
    // STA -> APSTA tunes before AP_START. Keeping a role must emit
    // neither a stop nor a new start for that role.
    unsigned expected = blocked ? 0 : op == 'A' ? 2 : op == 'S' ? 41 :
                        mode == WIFI_MODE_AP ? 1 : 53;
    if (role_order != expected) {
        printf("Pair role events %u expected %u\n", role_order, expected);
        return ESP_ERR_INVALID_RESPONSE;
    }
    mode = actual;
    xEventGroupClearBits(events, STOPPED);
    return ESP_OK;
}
#endif

#ifdef CONFIG_CEDARMAC_FULL_API
static esp_err_t custom_interfaces(void)
{
    // Replace the station as protocol_examples_common does. Keep and
    // reattach the AP so its address and DHCP configuration must survive.
    if (esp_wifi_clear_default_wifi_driver_and_handlers(station) != ESP_OK ||
        esp_wifi_clear_default_wifi_driver_and_handlers(ap) != ESP_OK ||
        esp_netif_get_io_driver(station) || esp_netif_get_io_driver(ap)) {
        return ESP_FAIL;
    }
    esp_netif_destroy(station);
    esp_netif_inherent_config_t cfg = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    cfg.if_key = "PAIR_STA";
    cfg.if_desc = "example_netif_sta";
    cfg.route_prio = 128;
    station = esp_netif_create_wifi(WIFI_IF_STA, &cfg);
    if (!station || esp_netif_get_handle_from_ifkey(cfg.if_key) != station ||
        esp_netif_get_route_prio(station) != cfg.route_prio ||
        strcmp(esp_netif_get_desc(station), cfg.if_desc) ||
        esp_netif_attach_wifi_ap(ap) != ESP_OK ||
        esp_wifi_set_default_wifi_sta_handlers() != ESP_OK ||
        esp_wifi_set_default_wifi_ap_handlers() != ESP_OK) {
        return ESP_FAIL;
    }
    return ESP_OK;
}
#endif

#ifdef CONFIG_CEDARMAC_STA_RECORDER
static esp_err_t history(void)
{
    cedarmac_sta_history_t status;
    cedarmac_sta_record_t *entries = calloc(CONFIG_CEDARMAC_STA_RECORDS, sizeof(*entries));
    if (!entries) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = cedarmac_sta_recorder_read(entries, CONFIG_CEDARMAC_STA_RECORDS, &status);
    if (err == ESP_OK) {
        printf("WIRE HISTORY %u %u %u %u\n", status.copied, (unsigned)status.overwritten,
               status.frozen, (unsigned)status.freeze_on);
        for (unsigned i = 0; i < status.copied; ++i) {
            const cedarmac_sta_record_t *r = entries + i;
            printf("WIRE RECORD %lld %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
                   (long long)r->time_us, (unsigned)r->join, (unsigned)r->events, r->channel,
                   r->power_save, r->reason, r->queue, (unsigned)r->tx, (unsigned)r->delivered,
                   (unsigned)r->retries, (unsigned)r->unconfirmed, (unsigned)r->tx_timeouts,
                   (unsigned)r->collisions, (unsigned)r->waits, (unsigned)r->wait_timeouts,
                   (unsigned)r->queue_drops, (unsigned)r->netif_drops, (unsigned)r->no_memory,
                   (unsigned)r->rx_skipped, (unsigned)r->naps, (unsigned)r->missed,
                   (unsigned)r->wait_peak_us);
        }
    }
    free(entries);
    return err;
}
#endif

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
// Check the two AP interfaces and client tables without printing addresses.
static esp_err_t virtual_clients(char op)
{
    esp_netif_t *second = esp_netif_get_handle_from_ifkey(CEDARMAC_VIRTUAL_AP_IFKEY);
    wifi_sta_list_t first, other;
    esp_netif_dhcp_status_t status;
    esp_netif_ip_info_t ip;
    uint8_t primary[6], guest[6];
    if (!second || second == ap || esp_netif_get_ip_info(second, &ip) != ESP_OK ||
        ip.ip.addr != ESP_IP4TOADDR(192, 168, 5, 1) ||
        esp_netif_get_mac(ap, primary) != ESP_OK || esp_netif_get_mac(second, guest) != ESP_OK ||
        !memcmp(primary, guest, 6) || esp_netif_dhcps_get_status(second, &status) != ESP_OK ||
        status != ESP_NETIF_DHCP_STARTED || esp_wifi_ap_get_sta_list(&first) != ESP_OK ||
        cedarmac_ap_get_virtual_sta_list(&other) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    if (op == 'D') {
        return other.num == 1 ? cedarmac_ap_deauth_virtual_sta(other.sta[0].mac) : ESP_FAIL;
    }
    if (op == 'K') {
#ifdef CONFIG_CEDARMAC_AP_STATS
        uint16_t aid;
        cedarmac_ap_stats_t a, b;
        if (first.num != 1 || other.num != 1 ||
            esp_wifi_ap_get_sta_aid(first.sta[0].mac, &aid) != ESP_OK ||
            cedarmac_ap_get_peer_stats(aid, &a) != ESP_OK ||
            cedarmac_ap_get_virtual_peer_stats(first.sta[0].mac, &b) != ESP_ERR_NOT_FOUND ||
            cedarmac_ap_get_virtual_peer_stats(other.sta[0].mac, &b) != ESP_OK ||
            !a.association || !b.association || !a.group_generation || !b.group_generation ||
            a.no_memory || b.no_memory || a.tx_errors || b.tx_errors) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        printf("WIRE GENERATIONS %u %u %u %u\n", (unsigned)a.association, (unsigned)b.association,
               (unsigned)a.group_generation, (unsigned)b.group_generation);
        return ESP_OK;
#else
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    if (first.num == 1 && other.num == 1 && !memcmp(first.sta[0].mac, other.sta[0].mac, 6)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    printf("WIRE BSS %u %u\n", first.num, other.num);
    return ESP_OK;
}
#endif

#ifndef CONFIG_CEDARMAC_IDF_API
static esp_err_t scan_both(void)
{
    wifi_config_t cfg;
    if (esp_wifi_get_config(WIFI_IF_STA, &cfg) != ESP_OK) {
        return ESP_FAIL;
    }
    wipe(cfg.sta.password, sizeof(cfg.sta.password));
    wifi_scan_config_t scan = {.channel = profile_channel, .scan_type = WIFI_SCAN_TYPE_PASSIVE,
                               .scan_time.passive = 650};
    uint16_t count;
    if (esp_wifi_scan_start(&scan, true) != ESP_OK || esp_wifi_scan_get_ap_num(&count) != ESP_OK) {
        return ESP_FAIL;
    }
    uint8_t found[2][6] = {0};
    unsigned seen = 0;
    for (unsigned i = 0; i < count; ++i) {
        wifi_ap_record_t item;
        if (esp_wifi_scan_get_ap_record(&item) != ESP_OK) {
            esp_wifi_clear_ap_list();
            return ESP_FAIL;
        }
        for (unsigned j = 0; j < 2; ++j) {
            cfg.sta.ssid[5] = '4' + j;
            if (!memcmp(item.ssid, cfg.sta.ssid, sizeof(cfg.sta.ssid)) &&
                item.primary == profile_channel && item.authmode == WIFI_AUTH_WPA2_PSK) {
                memcpy(found[j], item.bssid, 6);
                seen |= 1u << j;
            }
        }
    }
    esp_wifi_clear_ap_list();
    if (seen != 3 || !memcmp(found[0], found[1], 6)) {
        return ESP_ERR_NOT_FOUND;
    }
    return measure_pair(profile_channel, found);
}

static esp_err_t verify_subnet(unsigned network)
{
    esp_netif_ip_info_t ip;
    if (associations != 1 || leases != 1 || reason || esp_netif_get_ip_info(station, &ip) != ESP_OK ||
        ip.gw.addr != ESP_IP4TOADDR(192, 168, network, 1) ||
        ((ip.gw.addr ^ ip.ip.addr) & ip.netmask.addr)) {
        return ESP_ERR_INVALID_STATE;
    }
    // Reach the other gateway only via the current AP. An unfiltered
    // weak-host IP stack could answer packets for either local address.
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.interface = esp_netif_get_netif_impl_index(station);
    cfg.count = 3;
    cfg.timeout_ms = cfg.interval_ms = 350;
    ip_addr_set_ip4_u32(&cfg.target_addr, ESP_IP4TOADDR(192, 168, (9 - network), 1));
    esp_ping_callbacks_t cb = {.on_ping_end = ping_done};
    esp_ping_handle_t session;
    if (esp_ping_new_session(&cfg, &cb, &session) != ESP_OK) {
        return ESP_FAIL;
    }
    if (esp_ping_start(session) != ESP_OK) {
        esp_ping_delete_session(session);
        return ESP_FAIL;
    }
    return wait_for(DONE, 4000) && !replies ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}
#endif

static esp_err_t command(char *line)
{
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (strlen(line) == 57 && line[0] == 'J') {
        return start(line);
    }
    if (running && (!strcmp(line, "VL") || !strcmp(line, "VD") || !strcmp(line, "VK"))) {
        return virtual_clients(line[1]);
    }
    if (!running && !strcmp(line, "VR")) {
        if (esp_netif_get_handle_from_ifkey(CEDARMAC_VIRTUAL_AP_IFKEY)) {
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t err = esp_wifi_start();
        running = err == ESP_OK;
        return err;
    }
    if (!running && !strcmp(line, "V0")) {
        return cedarmac_ap_set_virtual(NULL);
    }
#endif
#ifndef CONFIG_CEDARMAC_IDF_API
    if (running && mode == WIFI_MODE_STA && !strcmp(line, "VS")) {
        return scan_both();
    }
    if (running && mode == WIFI_MODE_STA && (!strcmp(line, "V4") || !strcmp(line, "V5"))) {
        return verify_subnet(line[1] - '0');
    }
#endif
#ifdef CEDARMAC_PAIR_EXTERNAL
    if (line[0] == '!') {
        return start(line);
    }
#if defined(CONFIG_CEDARMAC_IDF_API) && defined(CONFIG_CEDARMAC_MODEM_SLEEP)
    if (running && !strcmp(line, "TWK")) {
        wake_retry_us = 0;
        withhold_wake = true;
        return ESP_OK;
    }
    if (running && !strcmp(line, "TWD")) {
        withhold_wake = false;
        printf("WIRE WAKE %u\n", (unsigned)wake_retry_us);
        return ESP_OK;
    }
#endif
    if (running && !strcmp(line, "HI")) {
        wifi_ap_record_t record;
        esp_netif_ip_info_t ip;
        uint8_t mac[6];
        if (esp_wifi_sta_get_ap_info(&record) != ESP_OK || memcmp(record.bssid, pinned_ap, 6) ||
            esp_netif_get_ip_info(station, &ip) != ESP_OK || !ip.ip.addr ||
            esp_wifi_get_mac(WIFI_IF_STA, mac) != ESP_OK) {
            return ESP_ERR_INVALID_STATE;
        }
        printf("WIRE LEASE %u %d %02x%02x%02x%02x%02x%02x\n", (unsigned)ntohl(ip.ip.addr),
               record.rssi, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return ESP_OK;
    }
    // This image is only a station. Keep AP, roaming and other pair
    // operations unavailable even after the station stops.
    static const char *const allowed[] = {
        "s", "C", "U", "M", "M0", "T6", "TK", "TV0", "TV2", "TRF", "TR", "D", "Q"
    };
    bool ok = line[0] == '@';
    for (size_t i = 0; !ok && i < sizeof(allowed) / sizeof(*allowed); ++i) {
        ok = !strcmp(line, allowed[i]);
    }
    if (!ok) {
        return ESP_ERR_INVALID_ARG;
    }
#endif
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    if (!strcmp(line, "TRD")) {
        return cedarmac_sta_recorder_arm(CEDARMAC_RECORD_DISCONNECTED);
    }
    if (!strcmp(line, "TRF")) {
        return cedarmac_sta_recorder_arm(CEDARMAC_RECORD_UNCONFIRMED | CEDARMAC_RECORD_QUEUE_DROP |
                                         CEDARMAC_RECORD_NETIF_DROP | CEDARMAC_RECORD_NO_MEMORY |
                                         CEDARMAC_RECORD_RX_SKIP);
    }
    if (!strcmp(line, "TR0")) {
        return cedarmac_sta_recorder_arm(0);
    }
    if (!strcmp(line, "TR")) {
        return history();
    }
#endif
#ifdef CONFIG_CEDARMAC_FULL_API
    if (!running && !strcmp(line, "NI")) {
        return custom_interfaces();
    }
#endif
    if (!running && !strncmp(line, "20A", 3)) {
        return ap_start_events(line + 2);
    }
#ifdef CEDARMAC_PAIR_BLE
    if (line[0] == '@') {
        return ble_link_command(line + 1);
    }
#elif defined(CEDARMAC_PAIR_CLASSIC)
    if (line[0] == '@') {
        return classic_link_command(line + 1);
    }
#endif
#ifdef PAIR_MBO
    if (running && !strncmp(line, "TM", 2) && strlen(line) == 3 && strchr("0123", line[2])) {
        return preference_test(line[2] - '0');
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_HT40
    if (running && !strcmp(line, "WN")) {
        return request_ht20();
    }
    if (running && !strcmp(line, "WC")) {
        return check_ht20();
    }
#endif
    if (running && mode == WIFI_MODE_STA && !strcmp(line, "TK")) {
        return associations == 1 && !reason && leases == 1 ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    if (running && mode == WIFI_MODE_STA && !strcmp(line, "TL")) {
        return local_address();
    }
#ifndef CONFIG_CEDARMAC_IDF_API
    // Stock firmware lacks the CedarMAC station counters. Check the
    // requested power policy and the live channel after each trial.
    if (running && mode == WIFI_MODE_STA && (!strcmp(line, "TV0") || !strcmp(line, "TV2"))) {
        wifi_ps_type_t policy = WIFI_PS_MIN_MODEM;
        // On the original ESP32, stock v6.1.1 writes only the low byte
        // of this enum. Initialize the high bytes, retaining a non-HT20
        // value if the getter ever fails to write the low byte.
        wifi_second_chan_t secondary = WIFI_SECOND_CHAN_ABOVE;
        uint8_t channel = 0;
        esp_err_t err = esp_wifi_get_ps(&policy);
        if (err == ESP_OK) {
            err = esp_wifi_get_channel(&channel, &secondary);
        }
        if (err != ESP_OK) {
            return err;
        }
        if (policy != (line[2] == '2' ? WIFI_PS_MAX_MODEM : WIFI_PS_NONE) ||
            channel != profile_channel || secondary != WIFI_SECOND_CHAN_NONE) {
            wifi_phy_mode_t phy;
            esp_err_t status = esp_wifi_sta_get_negotiated_phymode(&phy);
            printf("Pair policy %d channel %u secondary %d PHY %d expected %c channel %u\n",
                   policy, channel, secondary, status == ESP_OK ? (int)phy : -1, line[2], profile_channel);
            return ESP_ERR_INVALID_STATE;
        }
        return ESP_OK;
    }
#else
    if (running && line[0] == 'R' && line[1] && !line[2] && strchr("BASX", line[1])) {
        return change_roles(line[1]);
    }
#endif
    if (running && mode == WIFI_MODE_STA) {
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
        if (!strcmp(line, "SR")) {
            // The Linux test AP is deliberately isolated and has no DHCP server.
            return connect_on(NULL, CHANNEL, false);
        }
        if (!strcmp(line, "SX")) {
            if (!competing_offers || associated_auth != WIFI_AUTH_WPA3_PSK) {
                return ESP_ERR_NOT_FOUND;
            }
            printf("WIRE DIFFERENCE %d\n", signal_difference);
            return ESP_OK;
        }
#endif
        if (!strcmp(line, "SL")) {
            xEventGroupClearBits(events, STOPPED);
            int64_t start = esp_timer_get_time();
            esp_err_t err = station_light_sleep(1500000);
            if (err != ESP_OK) {
                return err;
            }
            if (!wait_for(STOPPED, 3000) || esp_timer_get_time() - start < 1400000) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            return ESP_OK;
        }
        if (!strcmp(line, "SD")) {
            puts("WIRE SLEEP");
            fflush(stdout);
            return station_deep_sleep(2000000);
        }
        if (!strcmp(line, "SJ1") || !strcmp(line, "SJ6")) {
            return timed_join(line[2] - '0');
        }
    }
#ifdef CONFIG_CEDARMAC_IBSS
    if (!running && line[0] == 'I' && (line[1] == '+' || line[1] == '-')) {
        return ibss_start(line[1] == '+', line + 2);
    }
    if (running && (!strcmp(line, "IP") || !strcmp(line, "I0"))) {
        return ibss_check(line[1] == '0');
    }
#endif
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    if (!running && line[0] == 'K' && line[1] && !line[2] && strchr("689A", line[1])) {
        return reserve_keys(line[1] == 'A' ? 10 : line[1] - '0');
    }
#endif
#ifdef PAIR_ESPNOW
    if (running && line[0] == 'N' && (line[1] == 'A' || line[1] == 'S')) {
        return pair_encrypted(line[1] == 'A', line + 2);
    }
#endif
#ifndef CONFIG_CEDARMAC_IDF_API
    if (running && mode == WIFI_MODE_AP && !strncmp(line, "PB", 2)) {
        if (joined != 1 || left || !client_ip) {
            return ESP_ERR_INVALID_STATE;
        }
        size_t digits = strlen(line + 2);
        if (digits > 4 || strspn(line + 2, "0123456789") != digits) {
            return ESP_ERR_INVALID_ARG;
        }
        unsigned requests = digits ? strtoul(line + 2, NULL, 10) : 120;
        unsigned count;
        esp_err_t err = ht_burst(client_ip, requests, &count);
        replies = count;
        return err;
    }
#endif
    if (running && !strcmp(line, "M0")) {
        return esp_wifi_set_ps(WIFI_PS_NONE);
    }
    if (running && mode == WIFI_MODE_STA && (!strcmp(line, "CS1") || !strcmp(line, "CS0"))) {
        bool enable = line[2] == '1';
        unsigned before = sense_writes;
        if (esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK || esp_wifi_set_dynamic_cs(enable) != ESP_OK) {
            return ESP_FAIL;
        }
        vTaskDelay(pdMS_TO_TICKS(2200));
        if (enable) {
            return sense_writes > before && sense >= -99 && sense <= -65 ? ESP_OK : ESP_FAIL;
        }
        return sense == -99 && associations == 1 && leases == 1 && !reason ? ESP_OK : ESP_FAIL;
    }
    if (running && line[0] == 'N' && line[1] && !line[2]) {
        switch (line[1]) {
#ifdef PAIR_ESPNOW
        case '0': return window_pair(mode == WIFI_MODE_AP, NULL);
        case 'E': return send_echo();
        case '1': case '2': return window_test(line[1] - '0');
        case '3':
            if (mode == WIFI_MODE_STA &&
                (esp_wifi_connectionless_module_set_wake_interval(0) != ESP_OK ||
                 esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK ||
                 associations != 1 || leases != 1 || reason)) {
                return ESP_ERR_INVALID_STATE;
            }
            return esp_now_deinit();
#endif
#ifdef PAIR_LIGHT_SLEEP
        case '4':
            sleep_snapshot(7);
            return ESP_OK;
#endif
        }
    }
#ifdef PAIR_LIGHT_SLEEP
    if (running && !strcmp(line, "L0")) {
        // Model an application which permits modem naps but needs the
        // CPU awake for another peripheral throughout the exchange.
        esp_pm_lock_handle_t lock;
        ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "peripheral", &lock));
        ESP_ERROR_CHECK(esp_pm_lock_acquire(lock));
        esp_err_t err = light_sleep_test(WIFI_PS_MIN_MODEM);
        ESP_ERROR_CHECK(esp_pm_lock_release(lock));
        ESP_ERROR_CHECK(esp_pm_lock_delete(lock));
        return err;
    }
    if (running && (!strcmp(line, "L1") || !strcmp(line, "L2"))) {
        return light_sleep_test(line[1] == '1' ? WIFI_PS_MIN_MODEM : WIFI_PS_MAX_MODEM);
    }
#endif
    if (strlen(line) == 3 && strchr("cgp", line[0])) {
        if (line[0] == 'c') {
            return esp_wifi_set_country_code(line + 1, !strcmp(line + 1, "01"));
        }
        if (line[0] == 'p') {
            return scan(line + 1, false, NULL);
        }
        char code[3];
        wifi_country_t info;
        return esp_wifi_get_country_code(code) == ESP_OK && esp_wifi_get_country(&info) == ESP_OK &&
               !memcmp(code, line + 1, 2) && !memcmp(info.cc, code, 3) && info.schan <= CHANNEL &&
               info.schan + info.nchan > CHANNEL ? ESP_OK : ESP_FAIL;
    }
    // The HT20 burst runner sets both endpoints before starting Wi-Fi.
    // Other tests boot with the original channel and sleep hints.
    if (!running && (!strcmp(line, "HC1") || !strcmp(line, "HC6") || !strcmp(line, "HC11"))) {
        profile_channel = line[3] ? 11 : line[2] - '0';
        return ESP_OK;
    }
    if (!running && (!strcmp(line, "W4") || !strcmp(line, "W2"))) {
        wide = line[1] == '4';
        return ESP_OK;
    }
    if (!running && (!strcmp(line, "G1") || !strcmp(line, "G0"))) {
        disable_b = line[1] - '0';
        return ESP_OK;
    }
    if (strlen(line) == 57 && strchr("STHABOK80ftijGgd12345679armopXqyFVe", line[0])) {
        return start(line);
    }
    if (running && mode == WIFI_MODE_STA && !strncmp(line, "RT", 2) &&
        line[2] >= '0' && line[2] <= '2' && !line[3]) {
        return retry_trial(line[2] - '0');
    }
    if (!strcmp(line, "Z")) {
        return esp_wifi_clear_fast_connect();
    }
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    if (running && (!strcmp(line, "TQ") || !strcmp(line, "Tq"))) {
        return check_quality(line[1] == 'Q');
    }
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    if (running && !strcmp(line, "TFT")) {
        printf("WIRE THRESHOLD %d\n", CONFIG_CEDARMAC_FRAGMENT_THRESHOLD);
        return ESP_OK;
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    if (running && mode == WIFI_MODE_AP && !strncmp(line, "TK", 2) && strlen(line) == 3 &&
        strchr("LPT", line[2])) {
        return measure_client(line[2] == 'L' ? CEDARMAC_MEASURE_LINK :
                              line[2] == 'P' ? CEDARMAC_MEASURE_PASSIVE : CEDARMAC_MEASURE_TABLE);
    }
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT
    if (running && mode == WIFI_MODE_AP && !strcmp(line, "TF")) {
        cedarmac_ap_stats_t s;
        esp_err_t err = cedarmac_ap_get_peer_stats(first_client_aid, &s);
        if (err == ESP_OK) {
            printf("WIRE FRAG %u\n", (unsigned)s.reassembled);
        }
        return err;
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    if (running && mode == WIFI_MODE_AP && !strcmp(line, "TU")) {
        cedarmac_ap_stats_t s;
        esp_err_t err = cedarmac_ap_get_peer_stats(first_client_aid, &s);
        if (err == ESP_OK) {
            printf("WIRE UAPSD %u %u %u %u %u\n", s.uapsd, (unsigned)s.uapsd_triggers,
                   (unsigned)s.uapsd_releases, (unsigned)s.uapsd_nulls, s.depth);
        }
        return err;
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    if (running && mode == WIFI_MODE_AP && !strcmp(line, "TBT")) {
        cedarmac_ap_stats_t s;
        esp_err_t err = cedarmac_ap_get_peer_stats(first_client_aid, &s);
        if (err == ESP_OK) {
            printf("WIRE APTX %u %u %u %u\n", s.tx_ba_active, s.tx_ba_confirmed,
                   (unsigned)s.tx_ba_acked, (unsigned)s.tx_ampdu);
        }
        return err;
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    if (running && mode == WIFI_MODE_AP && !strcmp(line, "TBA")) {
        cedarmac_ap_stats_t s;
        esp_err_t err = cedarmac_ap_get_peer_stats(first_client_aid, &s);
        if (err == ESP_OK) {
            printf("WIRE APBA %u %u %u\n", s.rx_ba_active, s.rx_ba_received, (unsigned)s.rx_ampdu);
        }
        return err;
    }
#endif
    if (running && !strcmp(line, "TM")) {
        return member_snapshot();
    }
    if (running && !strcmp(line, "PT")) {
        return first_client_ip ? ping_host(true, first_client_ip) : ESP_ERR_INVALID_STATE;
    }
#endif
    if (running && (mode == WIFI_MODE_STA || mode == WIFI_MODE_AP)) {
        if (!strcmp(line, "TW") || !strcmp(line, "TD")) {
            return priority_datagrams(false, line[1] == 'D' ? 5 : -1, false, false);
        }
        if (line[0] == 'T' && (line[1] == 'B' || line[1] == 'R') &&
            line[2] >= '0' && line[2] <= '7' && (!line[3] || !strcmp(line + 3, "L") ||
            (line[1] == 'R' && !strcmp(line + 3, "S")))) {
            return priority_datagrams(line[1] == 'R', line[2] - '0', line[3] == 'L', line[3] == 'S');
        }
    }
    if (running && (!strcmp(line, "TL0") || !strcmp(line, "TL1"))) {
        return downlink_limit(mode == WIFI_MODE_AP, line[2] == '1');
    }
    if (running && (!strcmp(line, "TG") || !strcmp(line, "TG5") || !strcmp(line, "TGm") || !strcmp(line, "TGr"))) {
        return group_datagrams(mode == WIFI_MODE_AP, line[2]);
    }
    if (running && !strcmp(line, "TI") && mode == WIFI_MODE_STA) {
        esp_netif_ip_info_t ip;
        if (associations != 1 || leases != 1 || reason ||
            esp_netif_get_ip_info(station, &ip) != ESP_OK ||
            ip.gw.addr != ESP_IP4TOADDR(192, 168, 4, 1)) {
            return ESP_ERR_INVALID_STATE;
        }
        printf("WIRE HOST %u\n", (unsigned)(ntohl(ip.ip.addr) & 255));
        return ESP_OK;
    }
#ifdef CONFIG_CEDARMAC_AP_STATS
    if (running && (!strcmp(line, "TA") || !strcmp(line, "Ta"))) {
        return peer_snapshot(line[1] == 'A');
    }
#endif
    if (line[0] == 'T' && line[1] >= '0' && line[1] <= '7' && !line[2]) {
        static const uint32_t masks[] = {
            0, WIFI_STATIS_BUFFER, WIFI_STATIS_RXTX, WIFI_STATIS_HW,
            WIFI_STATIS_DIAG, WIFI_STATIS_PS, WIFI_STATIS_ALL, 1u << 30,
        };
        return esp_wifi_statis_dump(masks[line[1] - '0']);
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    if (running && (!strcmp(line, "SAE") || !strcmp(line, "PMKSA") || !strcmp(line, "RENEW"))) {
        unsigned expected = !strcmp(line, "SAE") ? FULL_SAE :
                            !strcmp(line, "PMKSA") ? CACHED_SAE : FULL_SAE | CACHED_SAE;
        return auth_path == expected && associated_auth == WIFI_AUTH_WPA3_PSK ?
               ESP_OK : ESP_ERR_INVALID_RESPONSE;
    }
#endif
    if (running && !strcmp(line, "FM")) {
        return scan(NULL, true, NULL);
    }
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    if (running && !strcmp(line, "CC")) {
        uint8_t selected[6];
        esp_err_t err = scan(NULL, false, selected);
        if (err == ESP_OK) {
            err = connect_station(selected);
        }
        esp_wifi_clear_ap_list();
        return err;
    }
#endif
    if (!running || line[1]) {
        return ESP_ERR_INVALID_STATE;
    }
    switch (line[0]) {
#ifdef PAIR_RRM
    case 'k': case 'z': return report_test(line[0] == 'k');
#endif
#ifdef PAIR_BTM
    case 'v': return transition_query();
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    case 'b': return cedarmac_ap_set_btm(true);
    case 'j': return roam_test('j');
    case 'd':
        if (mode != WIFI_MODE_AP || !pair_advertise_bss || neighbor_channel != CHANNEL) {
            return ESP_ERR_INVALID_STATE;
        }
        pair_advertise_bss();
        return ESP_OK;
    case 'u': return check_ft(CEDARMAC_FT_INITIAL);
    case 'h': return check_ft(CEDARMAC_FT_HANDOFF);
    case 'o': return check_ft(CEDARMAC_FT_NONE);
    case 'r': case 'a': return transition_result(line[0] == 'r');
    case '2': case '3': case '4': case '5': case '7': case '9': return roam_test(line[0]);
    case '+': return stream_start();
    case '-': return wait_for(STREAM_DONE, 6000) && last_old && first_new ? ESP_OK : ESP_FAIL;
#endif
    case '1': case '6': return move_channel(line[0] - '0');
    case 'l': case 'm': case 'n': {
        int8_t limit = line[0] == 'l' ? 8 : line[0] == 'm' ? 44 : 80;
        esp_err_t err = esp_wifi_set_max_tx_power(limit);
        return err == ESP_OK ? esp_wifi_get_max_tx_power(&power_readback) : err;
    }
    case 'q': return sample_signal();
    case 'N': return rate_check(true);
    case 'I': return rate_check(false);
    case 'V': case 'J': case 'Y': return vendor_test(line[0]);
    case 'R': vendor_seen = 0; return ESP_OK;
    case 'W': return ESP_OK;
#ifdef PAIR_ESPNOW
    case 'w': case 'e': return visit_start(line[0]);
    case 'y': return visit_result(false);
    case 'x': {
        esp_err_t err = esp_now_init();
        if (err != ESP_OK) {
            return err;
        }
        err = visit_start('x');
        esp_err_t closed = esp_now_deinit();
        return err == ESP_OK ? closed : err;
    }
#endif
    case 'F': return scan(NULL, false, NULL);
    case 's': {
        // The disconnect stress case needs at least two beacon periods
        // for discovery even when the probe response is lost.
        wifi_scan_default_params_t times = {.scan_time.active.max = 260};
        return esp_wifi_set_scan_parameters(&times);
    }
    case 'C': return connect_station(NULL);
    case 'L': return client();
    case 'U': return ping_host(false, 0);
    case 'P': return ping_host(true, 0);
    case 'M': return esp_wifi_set_ps(WIFI_PS_MAX_MODEM);
    case 'D': {
        esp_err_t err = esp_wifi_disconnect();
        if (err != ESP_OK) {
            return err;
        }
#ifdef CONFIG_CEDARMAC_IDF_API
        if (esp_wifi_get_tsf_time(WIFI_IF_STA) != 0) {
            return ESP_FAIL;
        }
#endif
        return wait_for(LOST, 3000) ? ESP_OK : ESP_ERR_TIMEOUT;
    }
    case 'K': {
        wifi_sta_list_t list;
        uint16_t aid;
        if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num != 1 ||
            esp_wifi_ap_get_sta_aid(list.sta[0].mac, &aid) != ESP_OK || !aid) {
            return ESP_ERR_INVALID_STATE;
        }
        return esp_wifi_deauth_sta(aid);
    }
    case 'X':
        if (!wait_for(LOST, 3000)) {
            return ESP_ERR_TIMEOUT;
        }
#ifdef CONFIG_CEDARMAC_IDF_API
        // The IDF AP first disassociates with reason 2, then deauthenticates.
        if (reason == WIFI_REASON_AUTH_EXPIRE) {
            return ESP_OK;
        }
#endif
        return reason == WIFI_REASON_AUTH_LEAVE ? ESP_OK : ESP_FAIL;
    case 'E': {
        for (unsigned i = 0; i < 60; ++i) {
            wifi_sta_list_t list;
            if (esp_wifi_ap_get_sta_list(&list) == ESP_OK && !list.num && left && left == joined) {
                return ESP_OK;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        return ESP_ERR_TIMEOUT;
    }
    case 'Q': return stop();
    default: return ESP_ERR_INVALID_ARG;
    }
}

void app_main(void)
{
#if defined(CONFIG_CEDARMAC_STICKC_QUIET) || defined(CONFIG_CEDARMAC_PEER_STICKC_QUIET)
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
#ifdef CEDARMAC_PAIR_EXTERNAL
    esp_log_level_set("*", ESP_LOG_NONE);
#else
    esp_log_level_set("wifi", ESP_LOG_WARN);
#endif
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    events = xEventGroupCreate();
    ESP_ERROR_CHECK(events ? ESP_OK : ESP_ERR_NO_MEM);
    station = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(station ? ESP_OK : ESP_ERR_NO_MEM);
#ifndef CONFIG_CEDARMAC_STA_ONLY
    ap = esp_netif_create_default_wifi_ap();
    ESP_ERROR_CHECK(ap ? ESP_OK : ESP_ERR_NO_MEM);
    // Distinct subnets let both boards use both roles at once.
    esp_netif_ip_info_t info = {0};
    info.ip.addr = ESP_IP4TOADDR(192, 168, LOCAL, 1);
    info.gw = info.ip;
    info.netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0);
    ESP_ERROR_CHECK(esp_netif_dhcps_stop(ap));
    ESP_ERROR_CHECK(esp_netif_set_ip_info(ap, &info));
    ESP_ERROR_CHECK(esp_netif_dhcps_start(ap));
#endif
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
#ifdef CONFIG_CEDARMAC_IDF_API
    ESP_ERROR_CHECK(esp_event_handler_register(PAIR_BARRIER, 0, on_event, NULL));
#endif
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
#ifdef CEDARMAC_PAIR_EXTERNAL
    puts("WIRE READY " BOARD " EXTERNAL HT20 RAM 1");
    char line[PROFILE_LINE];
#else
    puts("WIRE READY " BOARD);
    char line[68];
#endif
    size_t used = 0;
    int64_t last = esp_timer_get_time();
    while (esp_timer_get_time() - last < 90000000) {
        char c;
        while (read(STDIN_FILENO, &c, 1) == 1) {
            if (c != '\n' && c != '\r') {
                if (used < sizeof(line)) {
                    line[used++] = c;
                }
            } else if (used) {
                esp_err_t err = ESP_ERR_INVALID_SIZE;
                if (used < sizeof(line) && !memchr(line, 0, used)) {
                    line[used] = 0;
                    err = command(line);
                }
                char report = used == 1 && err == ESP_OK ? line[0] : 0;
#ifdef PAIR_ESPNOW
                if (used == 2 && err == ESP_OK && line[0] == 'N' &&
                    (line[1] == '1' || line[1] == '2')) {
                    printf("WIRE WINDOWS %u", slowest_echo);
                    for (unsigned i = 0; i < WINDOW_COUNT - 1; ++i) {
                        printf(" %u", window_gaps[i]);
                    }
                    puts("");
                }
#endif
                wipe(line, sizeof(line));
                used = 0;
#ifdef CONFIG_CEDARMAC_IDF_API
                if (report == '-') {
                    printf("WIRE GAP %u %u %u\n", (unsigned)(first_new - last_old),
                           (unsigned)received, STREAM_COUNT);
                } else
#endif
                if (report == 'W') {
                    printf("WIRE VENDOR %u\n", vendor_seen);
                } else if (report == 'l' || report == 'm' || report == 'n') {
                    printf("WIRE POWER %d\n", power_readback);
                } else if (report == 'q') {
                    printf("WIRE SIGNAL %d\n", mean_rssi);
                } else if (report == 'I') {
                    printf("WIRE RATES %u %u %u %u %u\n", rates_b, rates_g, sent_b, sent_g, unexpected);
                } else {
                    printf("WIRE RESULT %u %u %u %u %u %u\n", (unsigned)err, reason, joined, left, probes, replies);
                }
                last = esp_timer_get_time();
            }
        }
        fflush(stdout);
        vTaskDelay(1);
    }
    wipe(line, sizeof(line));
    stop();
    ESP_ERROR_CHECK(esp_wifi_deinit());
    esp_netif_destroy_default_wifi(station);
    if (ap) {
        esp_netif_destroy_default_wifi(ap);
    }
}
