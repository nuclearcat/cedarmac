// SPDX-License-Identifier: MIT
// Run the public command state machine with a simulated clock and radio.
#include "idf_driver.h"
#include "dot11.h"
#include "radio_phy.h"
#include "wifi_rate.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

static unsigned events[WIFI_EVENT_MAX], probes, starts, stops, signals, leaves;
static uint8_t channel, failed_channel;
static bool country_error;
static int8_t phy_power;

void radio_phy_limit(uint8_t power, int8_t country_dbm)
{
    assert(country_dbm > 0 && power >= 8 && power <= 84);
    phy_power = power - 2;
}

int8_t radio_phy_power(void) { return phy_power; }
static unsigned reason;
static esp_err_t start_error, join_error, signal_result;
static bool busy;
static unsigned clients, callbacks;
static idf_tx_t last_tx;
static uint8_t sent[IDF_RAW_MAX];
static station_t sta;
static int64_t clock_us;
int64_t idf_clock_us(void) { return clock_us; }
static const uint8_t bssid[6] = {2, 1, 2, 3, 4, 5};

#define call(operation, ...) idf_dispatch(&(idf_command_t){.op = (operation), __VA_ARGS__})

esp_err_t idf_read_mac(wifi_interface_t role, uint8_t mac[6])
{
    memcpy(mac, (const uint8_t[]){2, 0, 0, 0, 1, role}, 6);
    return ESP_OK;
}

void idf_event(wifi_event_t event, const void *p, size_t n)
{
    assert((unsigned)event < WIFI_EVENT_MAX);
    ++events[event];
    if (event == WIFI_EVENT_STA_NEIGHBOR_REP) {
        const wifi_event_neighbor_report_t *e = p;
        if (e) {
            assert(n == sizeof(*e) + 1 && e->report_len == 1 && e->n_report[0] == 7);
        } else {
            assert(!n);
        }
    }
    if (event == WIFI_EVENT_HOME_CHANNEL_CHANGE) {
        const wifi_event_home_channel_change_t *e = p;
        assert(n == sizeof(*e) && e->old_chan == 6 && e->new_chan == 1);
        assert(e->old_snd == WIFI_SECOND_CHAN_NONE && e->new_snd == WIFI_SECOND_CHAN_NONE);
    }
    if (event == WIFI_EVENT_STA_DISCONNECTED) {
        assert(n == sizeof(wifi_event_sta_disconnected_t));
        reason = ((const wifi_event_sta_disconnected_t *)p)->reason;
    }
    if (event == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *e = p;
        assert(n == sizeof(*e) && e->aid == 9 && e->ssid_len == 4);
        assert(!memcmp(e->ssid, "test", 4) && !memcmp(e->bssid, bssid, 6));
    }
}

esp_err_t idf_radio_start(void)
{
    ++starts;
    channel = idf.home;
    return start_error;
}

esp_err_t idf_radio_stop(void)
{
    ++stops;
    return ESP_OK;
}

esp_err_t idf_radio_tune(uint8_t next)
{
    if (next == failed_channel) {
        return ESP_ERR_TIMEOUT;
    }
    channel = next;
    return ESP_OK;
}

esp_err_t idf_radio_country(const wifi_country_t *country)
{
    assert(idf_country_channels(country));
    return country_error ? ESP_FAIL : ESP_OK;
}

void idf_ap_country(void)
{
    assert(idf.started && idf_ap() && sta_in_channels(idf.channels, idf.home));
}

void idf_scan_signal(void *waiter, esp_err_t result)
{
    assert(waiter == &signals);
    ++signals;
    signal_result = result;
}

bool idf_probe(const uint8_t *request, size_t n)
{
    assert(sta_in_channels(idf.probe_channels, channel) && n >= HEADER + STA_FCS &&
           request[0] == FC_PROBE_REQ);
    assert(!memcmp(request + TA, idf.mac[WIFI_IF_STA], 6));
    ++probes;
    return true;
}

static bool visit(uint8_t primary, bool visiting)
{
    assert(visiting || primary == idf.home);
    return idf_radio_tune(primary) == ESP_OK;
}

bool idf_radio_roam(const uint8_t *target, uint8_t primary)
{
    return sta_roam_start(&sta, target, primary ? 1u << primary : 0, clock_us / 1000);
}

bool idf_radio_rrm(bool request)
{
    return sta.rrm.supported && (!request || sta_rrm_request(&sta, clock_us / 1000, false));
}

bool idf_radio_btm(const idf_btm_query_t *q)
{
    return sta.btm.supported && (!q || sta_btm_query(&sta, q->reason, &q->candidates, clock_us / 1000));
}

esp_err_t idf_ap_btm(bool enabled)
{
    return enabled ? ESP_OK : ESP_ERR_WIFI_STATE;
}

esp_err_t idf_ap_ft(unsigned aid, cedarmac_ft_status_t *status)
{
    if (aid != 1) {
        return ESP_ERR_NOT_FOUND;
    }
    *status = CEDARMAC_FT_INITIAL;
    return ESP_OK;
}

esp_err_t idf_ap_transition(unsigned aid, cedarmac_transition_t *result)
{
    return aid && !result ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t idf_ap_neighbors(const cedarmac_neighbor_t *entries, size_t count)
{
    return !count && !entries ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t idf_radio_join(void)
{
    assert(sta_init(&sta, idf.mac[0], idf.profiles[0].ssid, 6));
    sta.mobility.tune = visit;
    sta.rrm.enabled = idf.profiles[0].config.sta.rm_enabled;
    sta.btm.enabled = idf.profiles[0].config.sta.btm_enabled;
    sta.rrm.report = idf_neighbor_report;
    sta.submit = idf_probe;
    sta.strongest = idf.profiles[0].config.sta.scan_method == WIFI_ALL_CHANNEL_SCAN;
    return join_error;
}

void idf_radio_leave(void)
{
    ++leaves;
    sta_deinit(&sta);
}

bool idf_now_busy(void) { return busy; }
bool idf_now_detach(void) { return !busy; }

esp_err_t idf_clients(wifi_sta_list_t *list, const uint8_t *mac, uint16_t *aid)
{
    assert(idf_ap() && (list || (mac && aid)));
    if (list) {
        list->num = clients;
    }
    return list ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t idf_radio_send(const idf_tx_t *t)
{
    if (busy) {
        return ESP_ERR_WIFI_STATE;
    }
    last_tx = *t;
    memcpy(sent, t->frame.bytes, t->frame.len);
    last_tx.frame.bytes = sent;
    return ESP_OK;
}

esp_err_t idf_disconnect_client(uint16_t aid)
{
    assert(idf_ap());
    return aid ? ESP_ERR_INVALID_ARG : ESP_OK;
}

void idf_radio_inactive(wifi_interface_t role, unsigned seconds)
{
    assert(seconds == idf.inactive[role]);
}

void idf_radio_stats(idf_stats_t *s)
{
    assert(idf.started && s->ps_policy == (unsigned)idf.ps && s->locks == idf.wake_locks);
    s->rx_pool = 10;
    s->channel = channel;
}

static bool beacon_country(int rssi, const uint8_t *country)
{
    uint8_t f[60] = {FC_BEACON};
    memset(f + RA, 255, 6);
    memcpy(f + TA, bssid, 6);
    memcpy(f + ADDR3, bssid, 6);
    f[32] = 100;
    f[34] = 1;
    const uint8_t tags[] = {0, 4, 't', 'e', 's', 't', 1, 2, 0x82, 12, 3, 1, 6};
    memcpy(f + 36, tags, sizeof(tags));
    size_t n = 36 + sizeof(tags);
    if (country) {
        memcpy(f + n, country, 8);
        n += 8;
    }
    return idf_receive(&sta, f, n, rssi);
}

static bool beacon(int rssi)
{
    return beacon_country(rssi, NULL);
}

static void lifecycle(void)
{
    assert(call(IDF_INIT) == ESP_OK);
    idf_stats_t stats;
    memset(&stats, 0xff, sizeof(stats));
    assert(call(IDF_GET_STATS, .out = &stats) == ESP_OK && !stats.rx_pool && !stats.channel);
    assert(stats.ps_policy == WIFI_PS_MIN_MODEM && !stats.locks && !stats.off_us);
    assert(idf_station() && !idf_ap() && idf.ps == WIFI_PS_MIN_MODEM);
    uint32_t mask;
    assert(call(IDF_GET_EVENT_MASK, .out = &mask) == ESP_OK && mask == WIFI_EVENT_MASK_AP_PROBEREQRECVED);
    assert(!idf_event_enabled(WIFI_EVENT_AP_PROBEREQRECVED) && idf_event_enabled(WIFI_EVENT_STA_START));
    mask = WIFI_EVENT_MASK_ALL;
    assert(call(IDF_SET_EVENT_MASK, .input = &mask) == ESP_OK && !idf_event_enabled(WIFI_EVENT_STA_START));
    mask = WIFI_EVENT_MASK_NONE;
    assert(call(IDF_SET_EVENT_MASK, .input = &mask) == ESP_OK && idf_event_enabled(WIFI_EVENT_AP_PROBEREQRECVED));
    assert(call(IDF_SET_BAND, .value = WIFI_BAND_2G) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_CONNECT) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_STORAGE, .value = WIFI_STORAGE_FLASH) == ESP_ERR_NOT_SUPPORTED);
    assert(call(IDF_SET_MAC, .input = idf.mac[1]) == ESP_ERR_WIFI_MAC);
    assert(!idf.disable_11b[WIFI_IF_STA] && !idf.disable_11b[WIFI_IF_AP]);
    assert(call(IDF_SET_11B, .role = WIFI_IF_MAX, .value = 1) == ESP_ERR_WIFI_IF);
    assert(call(IDF_SET_11B, .role = WIFI_IF_AP, .value = 1) == ESP_OK);
    assert(!idf.disable_11b[WIFI_IF_STA] && idf.disable_11b[WIFI_IF_AP]);
    assert(call(IDF_SET_11B, .role = WIFI_IF_STA, .value = 1) == ESP_OK);
    assert(idf.disable_11b[WIFI_IF_STA] && idf.disable_11b[WIFI_IF_AP]);
    assert(call(IDF_SET_11B, .role = WIFI_IF_AP, .value = 0) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_NULL) == ESP_OK);
    start_error = ESP_ERR_NO_MEM;
    assert(call(IDF_START) == start_error && !idf.started);
    start_error = ESP_OK;
    assert(call(IDF_START) == ESP_OK && call(IDF_START) == ESP_OK && starts == 2);
    assert(call(IDF_GET_STATS, .out = &stats) == ESP_OK && stats.rx_pool == 10 && stats.channel == 1);
    assert(!events[WIFI_EVENT_STA_START] && !events[WIFI_EVENT_AP_START]);
    assert(call(IDF_SET_TIMES) == ESP_ERR_NOT_SUPPORTED);
    wifi_band_t band;
    wifi_band_mode_t mode;
    assert(call(IDF_SET_BAND, .value = WIFI_BAND_2G) == ESP_OK);
    assert(call(IDF_SET_BAND_MODE, .value = WIFI_BAND_MODE_AUTO) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_GET_BAND, .out = &band) == ESP_OK && band == WIFI_BAND_2G);
    assert(call(IDF_GET_BAND_MODE, .out = &mode) == ESP_OK && mode == WIFI_BAND_MODE_2G_ONLY);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_SET_11B, .role = WIFI_IF_STA, .value = 0) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_DEINIT) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_CONNECT) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_DISCONNECT_CLIENT) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_AP_NEIGHBORS) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_AP_BTM, .value = true) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_AP_DOMAIN) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_AP_FT) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_AP_TRANSITION, .value = 1) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_WAKE) == ESP_OK && call(IDF_WAKE) == ESP_OK);
    assert(call(IDF_RELEASE) == ESP_OK && call(IDF_STOP) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_RELEASE) == ESP_OK && call(IDF_RELEASE) == ESP_ERR_WIFI_STATE);
    busy = true;
    assert(call(IDF_STOP) == ESP_ERR_WIFI_STATE && !stops);
    busy = false;
    assert(call(IDF_STOP) == ESP_OK && call(IDF_STOP) == ESP_OK && stops == 1);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    assert(call(IDF_START) == ESP_ERR_WIFI_SSID);
    wifi_config_t ap = {.ap = {.ssid = "ap", .channel = 6}};
    idf_profile_t p;
    assert(idf_profile_prepare(WIFI_IF_AP, &ap, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    idf_profile_clear(&p);
    uint8_t domain[] = {0x12, 0x34};
    assert(call(IDF_AP_DOMAIN, .input = domain) == ESP_ERR_NOT_SUPPORTED);
    assert(call(IDF_START) == ESP_OK && idf.home == 6);
    assert(call(IDF_AP_SWITCH, .value = 1) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_AP_NEIGHBORS) == ESP_OK);
    assert(idf.disable_11b[WIFI_IF_STA] && !idf.disable_11b[WIFI_IF_AP]);
    assert(idf.protocol[WIFI_IF_STA] & WIFI_PROTOCOL_11B);
    int64_t timestamp;
    clock_us = 12345678;
    assert(call(IDF_GET_TSF, .role = WIFI_IF_AP, .out = &timestamp) == ESP_OK && timestamp == clock_us);
    assert(events[WIFI_EVENT_STA_START] == 1 && events[WIFI_EVENT_AP_START] == 1);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SCAN) == ESP_ERR_WIFI_STATE);
    uint16_t unknown;
    assert(call(IDF_CLIENT_AID, .input = bssid, .out = &unknown) == ESP_ERR_NOT_FOUND);
    assert(call(IDF_DISCONNECT_CLIENT, .value = 42) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_DISCONNECT_CLIENT) == ESP_OK);
    assert(call(IDF_SET_INACTIVE, .role = WIFI_IF_AP, .value = 9) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_INACTIVE, .role = WIFI_IF_AP, .value = 10) == ESP_OK);
    assert(call(IDF_STOP) == ESP_OK);
    assert(events[WIFI_EVENT_STA_STOP] == 1 && events[WIFI_EVENT_AP_STOP] == 1);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK && call(IDF_START) == ESP_OK);
    assert(call(IDF_AP_SWITCH, .value = 6) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_AP_NEIGHBORS) == ESP_OK);
    assert(call(IDF_AP_BTM, .value = true) == ESP_OK);
    assert(call(IDF_AP_TRANSITION, .value = 1) == ESP_OK);
    assert(call(IDF_AP_SWITCH, .value = 12) == ESP_ERR_INVALID_ARG);
    busy = true;
    assert(call(IDF_AP_SWITCH, .value = 1) == ESP_ERR_WIFI_STATE);
    busy = false;
    assert(call(IDF_AP_SWITCH, .value = 1) == ESP_OK && idf.ap_target == 1);
    assert(call(IDF_AP_SWITCH, .value = 2) == ESP_ERR_WIFI_STATE && idf.home == 6);
    idf_ap_switched(false);
    assert(!idf.ap_target && idf.home == 6 && !events[WIFI_EVENT_HOME_CHANNEL_CHANGE]);
    assert(call(IDF_AP_SWITCH, .value = 1) == ESP_OK);
    idf_ap_switched(true);
    assert(!idf.ap_target && idf.home == 1 && idf.profiles[WIFI_IF_AP].config.ap.channel == 1);
    assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == 1);
    assert(call(IDF_AP_SWITCH, .value = 6) == ESP_OK);
    assert(call(IDF_STOP) == ESP_OK && !idf.ap_target);
    puts("PASS  SoftAP channel switch rejects concurrent work, handles failures and cancels on stop");
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    memcpy(ap.ap.password, "public-test", 11);
    assert(idf_profile_prepare(WIFI_IF_AP, &ap, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_AP_DOMAIN, .input = domain) == ESP_OK);
    domain[0] = 0;
    assert(idf.profiles[1].ap_ft && idf.profiles[1].domain[0] == 0x12);
    assert(call(IDF_START) == ESP_OK && call(IDF_AP_DOMAIN) == ESP_ERR_WIFI_NOT_STOPPED);
    cedarmac_ft_status_t ft;
    assert(call(IDF_AP_FT, .value = 1, .out = &ft) == ESP_OK && ft == CEDARMAC_FT_INITIAL);
    assert(call(IDF_AP_FT, .value = 2, .out = &ft) == ESP_ERR_NOT_FOUND);
    assert(call(IDF_STOP) == ESP_OK && idf.profiles[1].ap_ft);
    assert(call(IDF_AP_DOMAIN) == ESP_OK && !idf.profiles[1].ap_ft);
    assert(call(IDF_AP_DOMAIN, .input = domain) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK && !idf.profiles[1].ap_ft);
    idf_profile_clear(&p);
    puts("PASS  FT domain requires a stopped WPA2 AP and survives only with its current RAM profile");
    assert(call(IDF_RESTORE) == ESP_OK && !idf.profiles[1].ssid[0] && idf.home == 1);
    assert(!idf.disable_11b[WIFI_IF_STA] && !idf.disable_11b[WIFI_IF_AP]);
    puts("PASS  Independent station and SoftAP 11b rate settings across stop, restart and restore");
    puts("PASS  ESP-IDF role selection, failed start, wake locks, shutdown and RAM reset");
}

static void reset_during_config(void)
{
    wifi_config_t config = {.sta.ssid = "unused"};
    idf_profile_t p;
    idf_command_t pending = {.op = IDF_SET_CONFIG, .role = WIFI_IF_STA, .input = &p,
                             .profile_generation = idf_profile_generation()};
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &p) == ESP_OK);
    assert(call(IDF_RESTORE) == ESP_OK);
    assert(idf_dispatch(&pending) == ESP_ERR_WIFI_STATE && !idf.profiles[0].ssid[0]);
    pending.profile_generation = idf_profile_generation();
    assert(call(IDF_DEINIT) == ESP_OK && call(IDF_INIT) == ESP_OK);
    assert(idf_dispatch(&pending) == ESP_ERR_WIFI_STATE && !idf.profiles[0].ssid[0]);
    pending.profile_generation = idf_profile_generation();
    assert(idf_dispatch(&pending) == ESP_OK && idf.profiles[0].ssid[0]);
    idf_profile_clear(&p);
    assert(call(IDF_RESTORE) == ESP_OK && !idf.profiles[0].ssid[0]);
    puts("PASS  ESP-IDF restore and reinitialization invalidate pending profiles");
}

static void scanning(void)
{
    assert(call(IDF_START) == ESP_OK);
    wifi_scan_config_t c = {.channel_bitmap.ghz_2_channels = (1 << 6) | (1 << 13),
                            .scan_time = {.active = {.min = 10, .max = 60}, .passive = 120}};
    assert(call(IDF_SCAN, .input = &c) == ESP_OK);
    assert(call(IDF_SET_TIMES) == ESP_ERR_INVALID_STATE);
    assert(call(IDF_SCAN) == ESP_ERR_WIFI_STATE && call(IDF_CONNECT) == ESP_ERR_WIFI_STATE);
    idf_scan_tick(1000);
    assert(channel == 6 && probes == 1 && idf_scan_wait(1001) == 9);
    assert(!beacon(-40) && idf_scan_wait(1002) == 58);
    idf_scan_tick(1060);
    assert(channel == 13 && probes == 1 && idf_scan_wait(1060) == 120);
    idf_scan_tick(1180);
    assert(channel == 1 && !idf.scanning && idf_scan_wait(1180) == UINT_MAX);
    uint16_t count;
    wifi_ap_record_t ap;
    assert(call(IDF_COUNT, .out = &count) == ESP_OK && count == 1);
    assert(call(IDF_RECORDS, .out = &ap) == ESP_OK && ap.primary == 6 && ap.rssi == -40);
    assert(call(IDF_RECORDS, .out = &ap) == ESP_FAIL);
    assert(call(IDF_SCAN, .input = &c, .out = &signals) == ESP_OK);
    idf_scan_tick(2000);
    idf_scan_tick(2010);
    assert(channel == 13 && idf.scanning);
    assert(call(IDF_CANCEL) == ESP_OK && signals == 1 && signal_result == ESP_ERR_WIFI_STATE);
    assert(channel == 1 && events[WIFI_EVENT_SCAN_DONE] == 1);
    failed_channel = 6;
    assert(call(IDF_SCAN, .input = &c, .out = &signals) == ESP_OK);
    idf_scan_tick(3000);
    assert(signals == 2 && signal_result == ESP_ERR_TIMEOUT && !idf.scanning);
    failed_channel = 0;
    assert(call(IDF_SCAN, .input = &c, .out = &signals) == ESP_OK);
    idf_scan_tick(4000);
    assert(call(IDF_STOP) == ESP_OK && signals == 3 && signal_result == ESP_ERR_WIFI_NOT_STARTED);
    assert(!idf.scanning && events[WIFI_EVENT_SCAN_DONE] == 1);
    // A frame from the interrupted visit to channel 6 may be queued
    // when a new scan starts. Only count frames after the first tune.
    assert(call(IDF_START) == ESP_OK && call(IDF_SCAN, .input = &c) == ESP_OK);
    assert(!beacon(-40) && idf_scan_wait(4999) == 0);
    idf_scan_tick(5000);
    idf_scan_tick(5010);
    assert(channel == 13);
    idf_scan_tick(5130);
    assert(call(IDF_COUNT, .out = &count) == ESP_OK && count == 0);
    assert(call(IDF_RECORDS, .out = &ap) == ESP_FAIL && call(IDF_STOP) == ESP_OK);
    puts("PASS  ESP-IDF shutdown drops pending scan state before a new first visit");
    puts("PASS  ESP-IDF active and passive dwell, results, cancellation, timeout and waiter release");
}

static void connection(void)
{
    assert(call(IDF_START) == ESP_OK);
    assert(call(IDF_CONNECT) == ESP_ERR_WIFI_SSID);
    wifi_config_t config = {.sta = {.ssid = "test", .threshold.rssi = -60, .bssid_set = true}};
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    memcpy(config.sta.bssid, bssid, 6);
    idf_profile_t p;
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
    idf_profile_clear(&p);
    join_error = ESP_ERR_NO_MEM;
    assert(call(IDF_CONNECT) == join_error && !idf.connecting);
    join_error = ESP_OK;
    wifi_scan_default_params_t times = {.scan_time = {.active = {.min = 12, .max = 132},
                                                      .passive = 400}};
    assert(call(IDF_SET_TIMES, .input = &times) == ESP_OK);
    assert(call(IDF_CONNECT) == ESP_OK && call(IDF_CONNECT) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_TIMES) == ESP_ERR_INVALID_STATE);
    assert(sta_tick(&sta, 10) == STA_TUNE);
    idf_join_dwell(&sta, 10, true);
    assert(sta.deadline_ms == 22);
    assert(!idf_receive(&sta, (uint8_t[]){FC_BEACON, 0}, 2, -50) && sta.deadline_ms == 22);
    assert(!beacon(-61) && idf_join_tick(&sta, sta.deadline_ms - 1));
    assert(sta.deadline_ms == 142);
    assert(!idf_join_tick(&sta, sta.deadline_ms) && reason == WIFI_REASON_NO_AP_FOUND);
    assert(call(IDF_SET_TIMES) == ESP_OK);
    assert(call(IDF_CONNECT) == ESP_OK && sta_tick(&sta, 200) == STA_TUNE);
    idf_join_dwell(&sta, 200, false);
    assert(sta.deadline_ms == 560);
    idf_join_dwell(&sta, 200, true);
    assert(sta.deadline_ms == 320);
    puts("PASS  ESP-IDF connection scans honor configured active minimum, maximum and passive dwell");
    assert(sta.strongest && beacon(-47));
    sta_rank(&sta.candidates, bssid, sta.channel, -47);
    assert(idf_join_tick(&sta, 320));
    assert(sta_tick(&sta, 320) == STA_TUNE && sta.candidates.confirming);
    assert(!beacon(-62) && idf_join_tick(&sta, sta.deadline_ms - 1));
    puts("PASS  ESP-IDF signal selection gets a confirmation dwell with the RSSI filter still active");
    assert(beacon(-48));
    sta.aid = 9;
    sta.ht.mcs = 255;
    memcpy(sta.bssid, bssid, 6);
    idf_connected(&sta);
    assert(call(IDF_ROAM, .value = 1) == ESP_ERR_NOT_SUPPORTED);
    cedarmac_ft_status_t ft = CEDARMAC_FT_HANDOFF;
    assert(call(IDF_STA_FT, .out = &ft) == ESP_OK && ft == CEDARMAC_FT_NONE);
    bool roaming;
    assert(call(IDF_ROAMING, .out = &roaming) == ESP_OK && !roaming);
    int64_t timestamp;
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    idf_sync_clock(UINT64_MAX);
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    idf_sync_clock(INT64_MAX);
    ++clock_us;
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    idf_sync_clock(1ULL << 34);
    clock_us += 123;
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && timestamp == (1LL << 34) + 123);
    int rssi;
    uint16_t aid;
    wifi_phy_mode_t mode;
    assert(call(IDF_STA_AID, .out = &aid) == ESP_OK && aid == 9);
    assert(call(IDF_PHY_MODE, .out = &mode) == ESP_OK && mode == WIFI_PHY_MODE_HT20);
    assert(call(IDF_RSSI, .out = &rssi) == ESP_OK && rssi == -48);
    assert(call(IDF_RSSI_THRESHOLD, .value = -50) == ESP_OK);
    assert(beacon(-51) && beacon(-52) && events[WIFI_EVENT_STA_BSS_RSSI_LOW] == 1);
    sta.channel = 1;
    idf_switched(&sta);
    assert(idf.connected && events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == 2 && leaves == 1);
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    wifi_ap_record_t info;
    assert(call(IDF_AP_INFO, .out = &info) == ESP_OK && info.primary == 1);
    assert(idf.current == 1 && idf.home == 1 && info.bandwidth == WIFI_BW20);
    assert(call(IDF_STA_AID, .out = &aid) == ESP_OK && aid == 9);
    puts("PASS  ESP-IDF channel event updates AP and home channel, retains AID and resets TSF");
    assert(call(IDF_SCAN) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_DISCONNECT) == ESP_OK && leaves == 2 && reason == WIFI_REASON_ASSOC_LEAVE);
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    puts("PASS  ESP-IDF TSF uses accepted beacons, checks overflow and resets after disconnect");
    assert(call(IDF_DISCONNECT) == ESP_ERR_WIFI_NOT_CONNECT);
    assert(call(IDF_STA_AID, .out = &aid) == ESP_ERR_WIFI_NOT_CONNECT);
    assert(call(IDF_STA_FT, .out = &ft) == ESP_ERR_WIFI_NOT_CONNECT);
    assert(call(IDF_ROAM) == ESP_ERR_WIFI_NOT_CONNECT);
    assert(call(IDF_RRM) == ESP_ERR_WIFI_NOT_CONNECT);
    assert(call(IDF_BTM) == ESP_ERR_WIFI_NOT_CONNECT);
    config.sta.rm_enabled = true;
    config.sta.btm_enabled = true;
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &p) == ESP_ERR_NOT_SUPPORTED);
    config.sta.bssid_set = false;
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
    idf_profile_clear(&p);
    assert(call(IDF_CONNECT) == ESP_OK && sta_tick(&sta, 300) == STA_TUNE);
    sta.phase = STA_ASSOCIATED;
    sta.aid = 9;
    sta.deadline_ms = clock_us / 1000 + 10000;
    memcpy(sta.bssid, bssid, 6);
    sta_roam_signal(&sta, -66);
    idf_connected(&sta);
    assert(sta.rrm.enabled && call(IDF_RRM) == ESP_ERR_NOT_SUPPORTED);
    sta.rrm.supported = true;
    assert(call(IDF_RRM) == ESP_OK && !sta.rrm.queued);
    assert(call(IDF_RRM, .value = 1) == ESP_OK && sta.rrm.queued);
    assert(call(IDF_RRM, .value = 1) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_ROAM) == ESP_ERR_WIFI_STATE);
    sta_rrm_step(&sta, clock_us / 1000 + 1000, false);
    assert(events[WIFI_EVENT_STA_NEIGHBOR_REP] == 1);
    idf_neighbor_report((uint8_t[]){7}, 1);
    assert(events[WIFI_EVENT_STA_NEIGHBOR_REP] == 2);
    puts("PASS  ESP-IDF neighbor query, busy result, timeout and variable length event");
    assert(sta.btm.enabled && call(IDF_BTM) == ESP_ERR_NOT_SUPPORTED);
    sta.btm.supported = true;
    assert(call(IDF_BTM) == ESP_OK && !sta.btm.phase);
    idf_btm_query_t q = {.reason = 5, .include_scan = true};
    assert(call(IDF_BTM, .input = &q) == ESP_OK && sta.btm.phase == BTM_QUERY && idf.roaming);
    assert(call(IDF_BTM, .input = &q) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_RRM, .value = 1) == ESP_ERR_WIFI_STATE);
    sta_btm_step(&sta, clock_us / 1000 + 1000, true, false);
    idf.roaming = sta.btm.phase != BTM_IDLE;
    assert(!idf.roaming);
    puts("PASS  ESP-IDF BTM capabilities, pin protection, asynchronous query and timeout");
    assert(call(IDF_ROAM, .input = bssid) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_ROAM, .value = 14) == ESP_ERR_INVALID_ARG);
    busy = true;
    assert(call(IDF_ROAM) == ESP_ERR_WIFI_STATE);
    busy = false;
    assert(call(IDF_ROAM, .value = 6) == ESP_OK);
    assert(call(IDF_ROAMING, .out = &roaming) == ESP_OK && roaming);
    assert(call(IDF_ROAM) == ESP_ERR_WIFI_STATE);
    wifi_scan_config_t on_home = {.channel = 6};
    assert(call(IDF_SCAN, .input = &on_home) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    assert(!sta.roam.phase && !idf.roaming);
    puts("PASS  ESP-IDF roaming checks BSSID and state, isolates application scans and cancels on stop");
    assert(!memcmp(&idf, &(idf_runtime_t){0}, sizeof(idf)));
    puts("PASS  ESP-IDF association events, one-pass join timeout, live RSSI and explicit disconnect");
}

static unsigned markers;

static void on_vendor(void *ctx, wifi_vendor_ie_type_t type, const uint8_t *sender,
                      const vendor_ie_data_t *ie, int rssi)
{
    assert(ctx == &markers && type == WIFI_VND_IE_TYPE_BEACON && same(sender, bssid));
    assert(ie->length == 4 && ie->vendor_oui_type == 42 && rssi == -33);
    ++markers;
}

static void vendor_lifetime(void)
{
    assert(call(IDF_INIT) == ESP_OK);
    uint8_t tag[] = {221, 4, 2, 0, 1, 42};
    idf_vendor_request_t slot = {.type = WIFI_VND_IE_TYPE_BEACON, .data = tag, .enable = true};
    idf_vendor_hook_t hook = {.callback = on_vendor, .context = &markers};
    uint8_t f[64] = {FC_BEACON};
    memset(f + RA, 255, 6);
    memcpy(f + TA, bssid, 6);
    memcpy(f + ADDR3, bssid, 6);
    for (unsigned i = 0; i < 2; ++i) {
        assert(call(IDF_SET_VENDOR_IE, .input = &slot) == ESP_OK);
        assert(call(IDF_SET_VENDOR_CALLBACK, .input = &hook) == ESP_OK);
        assert(call(IDF_START) == ESP_OK && call(IDF_STOP) == ESP_OK);
        assert(call(IDF_START) == ESP_OK);
        assert(idf_vendor_append(f, 40, sizeof(f)) == 46);
        idf_vendor_receive(f, 42, 1, -33);
        assert(markers == i + 1);
        assert(call(IDF_STOP) == ESP_OK);
        assert(call(i ? IDF_DEINIT : IDF_RESTORE) == ESP_OK);
        if (i) {
            assert(call(IDF_INIT) == ESP_OK);
        }
        assert(call(IDF_START) == ESP_OK);
        idf_vendor_receive(f, 42, 1, -33);
        assert(markers == i + 1 && idf_vendor_append(f, 40, sizeof(f)) == 40);
        assert(call(IDF_STOP) == ESP_OK);
    }
    assert(call(IDF_DEINIT) == ESP_OK);
    puts("PASS  Vendor slots and callbacks survive stop and clear on restore and deinit");
}

static void transition_list(void)
{
    neighbor_list_t list;
    assert(idf_btm_parse(&list, NULL) && !list.count);
    const char *bad[] = {
        "neighbors=x", "neighbor=", "neighbor=12:34", "neighbor=12:34:56:78:90:ab,1,81",
        "neighbor=12:34:56:78:90:ab,0x100000000,81,6,7",
        "neighbor=12:34:56:78:90:ab,1,81,256,7",
        "neighbor=12:34:56:78:90:ab,0x,81,6,7",
        "neighbor=13:34:56:78:90:ab,1,81,6,7",
        "neighbor=12:34:56:78:90:ab,1,81,6,7,0301f",
        "neighbor=12:34:56:78:90:ab,1,81,6,7,0301ff00",
        "neighbor=12:34:56:78:90:ab,1,81,6,7,0301ff neighbor=12:34:56:78:90:ab,1,81,1,7",
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        assert(!idf_btm_parse(&list, bad[i]));
    }
    assert(idf_btm_parse(&list, " neighbor=12:34:56:78:90:AB,0xFFFFFFFF,81,6,7,0301ff "
                                "neighbor=12:34:56:78:90:ac,4,84,11,6"));
    assert(list.count == 2 && list.entries[0].bssid_info == UINT32_MAX);
    assert(list.entries[0].has_preference && list.entries[0].preference == 255);
    assert(!list.entries[1].has_preference && list.entries[1].channel == 11);
    wifi_ap_record_t home = {.ssid = "site", .bssid = {2,0,0,0,1,1}, .primary = 1,
                             .authmode = WIFI_AUTH_WPA2_PSK, .phy_11n = true};
    wifi_ap_record_t items[5] = {home, home, home, home, home};
    for (int i = 0; i < 5; ++i) {
        items[i].bssid[5] += i;
    }
    items[1].ssid[1] = 'a';
    items[2].authmode = WIFI_AUTH_OPEN;
    memcpy(items[3].bssid, list.entries[0].bssid, 6);
    idf_scan_t scan = {.list = items, .count = 5};
    idf_btm_append(&list, &scan, &home);
    assert(list.count == 3 && same(list.entries[2].bssid, items[4].bssid));
    assert(scan.count == 5 && scan.list == items && list.entries[2].phy_type == 7);
    puts("PASS  ESP-IDF BTM candidate text, numeric bounds and non-destructive scan merge");
}

static void country(void)
{
    assert(call(IDF_INIT) == ESP_OK);
    int8_t power;
    assert(call(IDF_GET_POWER, .out = &power) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_SET_POWER, .value = 20) == ESP_ERR_WIFI_NOT_STARTED);
    char code[4] = {0, 0, 0, '.'};
    wifi_country_t c;
    assert(call(IDF_GET_COUNTRY, .out = &c) == ESP_OK);
    assert(!memcmp(c.cc, "01 ", 3) && c.schan == 1 && c.nchan == 11 &&
           c.policy == WIFI_COUNTRY_POLICY_AUTO && c.max_tx_power == 20);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "ZZ") == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "DEI") == ESP_OK);
    assert(call(IDF_GET_COUNTRY_CODE, .out = code) == ESP_OK && !memcmp(code, "DEI.", 4));
    assert(call(IDF_START) == ESP_OK);
    for (int i = -128; i <= 127; ++i) {
        unsigned prev = idf.tx_power;
        bool valid = i >= 8 && i <= 84;
        assert(call(IDF_SET_POWER, .value = i) == (valid ? ESP_OK : ESP_ERR_INVALID_ARG));
        assert(idf.tx_power == (valid ? (unsigned)i : prev));
        assert(call(IDF_GET_POWER, .out = &power) == ESP_OK && power == phy_power);
        assert(!valid || power == i - 2);
    }
    puts("PASS  Transmit power validates every signed byte and returns hardware readback");
    wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
    assert(call(IDF_SET_CHANNEL, .value = 13, .input = &second) == ESP_OK && channel == 13);
    wifi_scan_config_t scan = {.channel = 13};
    unsigned count = probes;
    assert(call(IDF_SCAN, .input = &scan) == ESP_OK);
    idf_scan_tick(0);
    assert(probes == count + 1);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_ERR_WIFI_STATE);
    assert(call(IDF_CANCEL) == ESP_OK);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "DE", .value = 1) == ESP_OK);
    assert(call(IDF_SCAN, .input = &scan) == ESP_OK);
    idf_scan_tick(10);
    assert(probes == count + 1);
    assert(call(IDF_CANCEL) == ESP_OK);
    country_error = true;
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_FAIL && idf.home == 13);
    country_error = false;
    failed_channel = 1;
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_ERR_TIMEOUT && idf.home == 13);
    assert(call(IDF_GET_COUNTRY, .out = &c) == ESP_OK && c.nchan == 13);
    failed_channel = 0;
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_OK && idf.home == 1 && channel == 1);
    assert(call(IDF_SCAN, .input = &scan) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_CHANNEL, .value = 13, .input = &second) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_CHANNEL, .value = -1, .input = &second) == ESP_ERR_INVALID_ARG);
    c = (wifi_country_t){.cc = "DE", .schan = 4, .nchan = 3, .max_tx_power = 99};
    assert(call(IDF_SET_COUNTRY, .input = &c) == ESP_OK && idf.home == 4);
    assert(idf.country.max_tx_power == 20 && idf.channels == 0x70);
    assert(call(IDF_SCAN) == ESP_OK);
    for (unsigned i = 0; i < 3; ++i) {
        idf_scan_tick(1000 * i);
        assert(channel == i + 4 && idf.home == 4);
    }
    idf_scan_tick(3000);
    assert(!idf.scanning && channel == 4 && idf.current == 4);
    puts("PASS  Country API channel plan, manual probes, automatic passive visits and rollback");

    wifi_config_t config = {.sta = {.ssid = "test"}};
    idf_profile_t p;
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_CONNECT) == ESP_OK && sta_tick(&sta, 1) == STA_TUNE);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_ERR_WIFI_STATE);
    uint8_t ie[] = {7, 6, 'U', 'S', ' ', 6, 6, 17};
    assert(beacon_country(-44, ie) && !memcmp(idf.country.cc, "DE ", 3));
    sta.aid = 9;
    memcpy(sta.bssid, bssid, 6);
    idf_connected(&sta);
    assert(idf.connected && !memcmp(idf.country.cc, "US ", 3));
    assert(idf.country.max_tx_power == 17 && idf.channels == (1u << 6));
    c.schan = 7;
    assert(call(IDF_SET_COUNTRY, .input = &c) == ESP_ERR_WIFI_STATE && idf.home == 6);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "DE") == ESP_OK && idf.channels == 0x3ffe);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "DE", .value = 1) == ESP_OK);
    assert(idf.channels == 0x0fc0 && idf.country.max_tx_power == 17);
    assert(call(IDF_DISCONNECT) == ESP_OK && idf.channels == 0x3ffe);
    assert(!memcmp(idf.country.cc, "DE ", 3));
    assert(call(IDF_STOP) == ESP_OK && call(IDF_RESTORE) == ESP_OK);
    assert(!memcmp(idf.country.cc, "01 ", 3) && idf.channels == STA_DEFAULT_CHANNELS && !idf.tx_power);
    assert(call(IDF_DEINIT) == ESP_OK);
    puts("PASS  Associated AP may narrow automatic country, manual override and disconnect restore");
}

static void sent_callback(const esp_80211_tx_info_t *info)
{
    assert(info->data == sent && info->src_addr == sent + TA && info->des_addr == sent + RA);
    assert(info->ifidx == last_tx.role && info->rate == last_tx.rate);
    assert(info->data_len == (uint8_t)(last_tx.frame.len - HEADER));
    assert(info->tx_status == (callbacks ? WIFI_SEND_FAIL : WIFI_SEND_SUCCESS));
    ++callbacks;
}

static void finish_frame(bool acked)
{
    assert(idf.transmitting);
    idf_tx_complete(last_tx.role, last_tx.rate, sent, last_tx.frame.len, acked);
    assert(!idf.transmitting);
}

static void raw_frames(void)
{
    assert(call(IDF_INIT) == ESP_OK);
    assert(call(IDF_RAW_TX) == ESP_ERR_WIFI_NOT_STARTED);
    wifi_tx_rate_config_t rate = {.phymode = WIFI_PHY_MODE_11B, .rate = WIFI_PHY_RATE_6M};
    assert(call(IDF_RAW_RATE, .input = &rate) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_RAW_RATE, .role = WIFI_IF_MAX, .input = &rate) == ESP_ERR_WIFI_IF);
    rate.phymode = WIFI_PHY_MODE_11G;
    assert(call(IDF_RAW_RATE, .input = &rate) == ESP_OK);
    rate.phymode = WIFI_PHY_MODE_HT20;
    rate.rate = WIFI_PHY_RATE_MCS7_SGI;
    assert(call(IDF_RAW_RATE, .role = WIFI_IF_AP, .input = &rate) == ESP_OK);
    assert(wifi_rate_hardware(rate.rate) == 31 && wifi_rate_mode(4) < 0);
    rate.ersu = true;
    assert(call(IDF_RAW_RATE, .input = &rate) == ESP_ERR_INVALID_ARG);
    rate.ersu = false;
    rate.dcm = true;
    assert(call(IDF_RAW_RATE, .input = &rate) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_START) == ESP_OK);
    assert(call(IDF_RAW_RATE, .input = &rate) == ESP_ERR_WIFI_NOT_STOPPED);
    esp_wifi_80211_tx_done_cb_t cb = sent_callback;
    assert(call(IDF_RAW_CALLBACK, .input = &cb) == ESP_OK);
    uint8_t bytes[IDF_RAW_MAX + 1] = {0};
    uint8_t *p = bytes + 1;
    p[0] = FC_ACTION;
    memcpy(p + TA, idf.mac[0], 6);
    memcpy(p + RA, bssid, 6);
    memset(p + ADDR3, 255, 6);
    p[HEADER] = 127;
    idf_frame_t f = {.bytes = p, .len = IDF_RAW_MAX};
    assert(call(IDF_RAW_TX, .role = WIFI_IF_AP, .input = &f) == ESP_ERR_WIFI_IF);
    assert(call(IDF_RAW_TX, .input = &f) == ESP_OK);
    p[HEADER] = 42;
    assert(sent[HEADER] == 127 && !last_tx.frame.system_sequence && last_tx.rate == WIFI_PHY_RATE_6M);
    assert(call(IDF_RAW_TX, .input = &f) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SCAN) == ESP_ERR_WIFI_STATE);
    finish_frame(true);
    for (int n = -1; n <= HEADER; ++n) {
        f.len = n;
        assert(call(IDF_RAW_TX, .input = &f) == ESP_ERR_INVALID_ARG);
    }
    f.len = IDF_RAW_MAX + 1;
    assert(call(IDF_RAW_TX, .input = &f) == ESP_ERR_INVALID_ARG);
    f.len = 28;
    f.bytes = NULL;
    assert(call(IDF_RAW_TX, .input = &f) == ESP_ERR_INVALID_ARG);
    f.bytes = p;
    for (unsigned flag = 1; flag <= 128; flag <<= 1) {
        p[1] = flag;
        assert(call(IDF_RAW_TX, .input = &f) == ESP_ERR_INVALID_ARG);
    }
    p[1] = 0;
    p[TA + 1] ^= 1;
    assert(call(IDF_RAW_TX, .input = &f) == ESP_ERR_INVALID_ARG);
    p[TA + 1] ^= 1;
    p[SEQUENCE] = 1;
    assert(call(IDF_RAW_TX, .input = &f) == ESP_ERR_INVALID_ARG);
    p[SEQUENCE] = 0;
    f.system_sequence = true;
    assert(call(IDF_RAW_TX, .input = &f) == ESP_OK);
    finish_frame(false);
    assert(callbacks == 2);
    cb = NULL;
    assert(call(IDF_RAW_CALLBACK, .input = &cb) == ESP_OK);
    for (unsigned fc = 0; fc < 256; ++fc) {
        p[0] = fc;
        f.len = fc == FC_ACTION ? 28 : HEADER;
        bool permitted = fc == FC_PROBE_REQ || fc == FC_ACTION || fc == FC_DATA;
        assert(call(IDF_RAW_TX, .input = &f) == (permitted ? ESP_OK : ESP_ERR_INVALID_ARG));
        if (permitted) {
            finish_frame(true);
        }
    }
    assert(callbacks == 2);
    puts("PASS  Raw length and type boundaries, interface ownership, rates, callback and unregister");
    p[0] = FC_DATA;
    p[1] = TO_DS;
    f.system_sequence = false;
    assert(idf_tx_submit(WIFI_IF_STA, &f, bssid) == ESP_ERR_INVALID_ARG);
    f.system_sequence = true;
    assert(idf_tx_submit(WIFI_IF_STA, &f, bssid) == ESP_OK);
    finish_frame(true);
    p[1] = 0;
    assert(idf_tx_submit(WIFI_IF_STA, &f, bssid) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    wifi_config_t config = {.ap = {.ssid = "test", .channel = 6}};
    idf_profile_t profile;
    assert(idf_profile_prepare(WIFI_IF_AP, &config, &profile) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &profile,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_START) == ESP_OK);
    memset(p, 0, 40);
    p[0] = FC_BEACON;
    memcpy(p + TA, idf.mac[1], 6);
    memcpy(p + ADDR3, idf.mac[1], 6);
    memset(p + RA, 255, 6);
    memcpy(p + 36, (uint8_t[]){3, 1, 6}, 3);
    f.len = 39;
    assert(call(IDF_RAW_TX, .role = WIFI_IF_AP, .input = &f) == ESP_OK);
    assert(last_tx.rate == WIFI_PHY_RATE_MCS7_SGI);
    finish_frame(true);
    p[0] = FC_PROBE_RESP;
    assert(call(IDF_RAW_TX, .role = WIFI_IF_AP, .input = &f) == ESP_OK);
    finish_frame(true);
    p[38] = 1;
    assert(call(IDF_RAW_TX, .role = WIFI_IF_AP, .input = &f) == ESP_ERR_INVALID_ARG);
    f.len = 38;
    assert(call(IDF_RAW_TX, .role = WIFI_IF_AP, .input = &f) == ESP_ERR_INVALID_ARG);
    p[38] = 6;
    f.len = 39;
    clients = 1;
    f.system_sequence = false;
    assert(call(IDF_RAW_TX, .role = WIFI_IF_AP, .input = &f) == ESP_ERR_INVALID_ARG);
    clients = 0;
    assert(call(IDF_STOP) == ESP_OK && call(IDF_RESTORE) == ESP_OK);
    assert(idf.tx_rate[1] == WIFI_PHY_RATE_MAX && !idf.tx_done);
    assert(call(IDF_DEINIT) == ESP_OK);
    puts("PASS  Connected raw sequence and DS checks, discovery IEs and AP rate isolation");
}

int main(void)
{
    lifecycle();
    reset_during_config();
    scanning();
    connection();
    vendor_lifetime();
    transition_list();
    country();
    raw_frames();
}
