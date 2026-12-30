// SPDX-License-Identifier: MIT
// Run the public command state machine with a simulated clock and radio.
#include "idf_driver.h"
#include "ap_auth.h"
#include "dot11.h"
#include "radio_phy.h"
#include "wifi_rate.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned events[WIFI_EVENT_MAX], probes, starts, stops, signals, leaves;
static bool trace_roles;
struct ap_ft_local { bool active; };
static ap_ft_local_t holder;

void ap_ft_local_clear(ap_ft_local_t **slot)
{
    if (*slot) {
        assert(*slot == &holder && holder.active);
        holder.active = false;
        *slot = NULL;
    }
}

static wifi_event_t role_events[12];
static size_t role_count;
static wifi_mode_t staged;
static esp_err_t stage_error;
static uint8_t channel, failed_channel;
static wifi_second_chan_t tuned_second;
static bool country_error;
static int8_t phy_power;
static int8_t sense_dbm;
static unsigned sense_updates;

void radio_phy_sense(int8_t dbm)
{
    assert(dbm >= -99 && dbm <= -65);
    sense_dbm = dbm;
    ++sense_updates;
}

void radio_phy_limit(uint8_t power, int8_t country_dbm)
{
    assert(country_dbm > 0 && power >= 8 && power <= 84);
    phy_power = power - 2;
}

int8_t radio_phy_power(void) { return phy_power; }
static unsigned reason;
static wifi_auth_mode_t negotiated;
static esp_err_t start_error, join_error, signal_result;
static bool busy;
static unsigned clients, callbacks;
static idf_tx_t last_tx;
static uint8_t sent[IDF_RAW_MAX];
static wifi_event_roc_done_t roc;
static wifi_event_action_tx_status_t action;
static unsigned pm_sleep, pm_wake, action_rx, roc_callbacks;
static bool listening;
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

static wifi_event_home_channel_change_t last_home;

void idf_event(wifi_event_t event, const void *p, size_t n)
{
    assert((unsigned)event < WIFI_EVENT_MAX);
    ++events[event];
    if (trace_roles) {
        assert(role_count < sizeof(role_events) / sizeof(*role_events));
        role_events[role_count++] = event;
    }
    if (event == WIFI_EVENT_ROC_DONE) {
        assert(n == sizeof(roc));
        memcpy(&roc, p, n);
    }
    if (event == WIFI_EVENT_ACTION_TX_STATUS) {
        assert(n == sizeof(action));
        memcpy(&action, p, n);
    }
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
        assert(n == sizeof(*e) && idf.started);
        assert(e->old_chan == last_home.new_chan && e->old_snd == last_home.new_snd);
        assert(e->new_chan == idf.home ||
               (idf.mode == WIFI_MODE_APSTA && e->new_chan == idf.country.schan));
        assert(e->old_chan != e->new_chan || e->old_snd != e->new_snd);
        last_home = *e;
    }
    if (event == WIFI_EVENT_STA_DISCONNECTED) {
        assert(n == sizeof(wifi_event_sta_disconnected_t));
        reason = ((const wifi_event_sta_disconnected_t *)p)->reason;
    }
    if (event == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *e = p;
        negotiated = e->authmode;
        assert(n == sizeof(*e) && e->aid == 9 && e->ssid_len == 4);
        assert(!memcmp(e->ssid, "test", 4) && !memcmp(e->bssid, bssid, 6));
    }
}

void idf_ap_netif_start(void)
{
    assert(idf_ap() && events[WIFI_EVENT_AP_START] > events[WIFI_EVENT_AP_STOP]);
}

esp_err_t idf_radio_start(uint8_t first)
{
    assert(first == (idf.mode == WIFI_MODE_APSTA ? idf.country.schan : idf.home));
    ++starts;
    channel = idf.home;
    return start_error;
}

esp_err_t idf_radio_stage_mode(wifi_mode_t next, uint8_t home)
{
    assert(!staged && idf.started && idf.mode != next && home);
    staged = next;
    return stage_error;
}

void idf_radio_finish_mode(wifi_mode_t other, bool applied)
{
    assert(idf.started && idf.current == channel && idf.home == channel);
    assert(other != idf.mode && staged == (applied ? idf.mode : other));
    staged = WIFI_MODE_NULL;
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

esp_err_t idf_radio_visit(uint8_t next, wifi_second_chan_t second, bool home)
{
    assert(!idf.transmitting && !idf_visit_null() && home == (next == idf.home));
    tuned_second = second;
    return idf_radio_tune(next);
}

void idf_radio_listen(bool enabled)
{
    assert(enabled != listening);
    listening = enabled;
}

bool idf_radio_pm(bool buffer)
{
    assert(idf.connected && channel == idf.home);
    if (buffer) {
        ++pm_sleep;
    } else {
        ++pm_wake;
    }
    return true;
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

#ifdef CONFIG_CEDARMAC_MULTI_SCAN
static bool probe_busy;
static char probe_name[33];
#endif

bool idf_probe(const uint8_t *request, size_t n)
{
    assert(sta_in_channels(idf.probe_channels, channel) && n >= HEADER + STA_FCS &&
           request[0] == FC_PROBE_REQ);
    assert(!memcmp(request + TA, idf.mac[WIFI_IF_STA], 6));
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    if (probe_busy) {
        return false;
    }
    assert(request[HEADER] == 0 && request[HEADER + 1] <= 32);
    memcpy(probe_name, request + HEADER + 2, request[HEADER + 1]);
    probe_name[request[HEADER + 1]] = 0;
#endif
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

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
esp_err_t idf_ap_measure(unsigned aid, const cedarmac_measure_type_t *type, cedarmac_measurement_t *result)
{
    if (result) {
        *result = (cedarmac_measurement_t){.type = CEDARMAC_MEASURE_LINK, .status = CEDARMAC_MEASURE_PENDING};
        return aid == 1 ? ESP_OK : ESP_ERR_NOT_FOUND;
    }
    return aid == 1 && *type == CEDARMAC_MEASURE_LINK ? ESP_OK : ESP_ERR_WIFI_STATE;
}
#endif

#ifdef CONFIG_CEDARMAC_MBO
esp_err_t idf_ap_mbo(unsigned value, cedarmac_mbo_peer_t *peer)
{
    if (peer) {
        *peer = (cedarmac_mbo_peer_t){.cellular = 3};
        return value == 1 ? ESP_OK : ESP_ERR_NOT_FOUND;
    }
    return value == CEDARMAC_MBO_ACCEPT ? ESP_OK : ESP_ERR_WIFI_STATE;
}
#endif

esp_err_t idf_ap_ft(unsigned aid, cedarmac_ft_status_t *status)
{
    if (aid != 1) {
        return ESP_ERR_NOT_FOUND;
    }
    *status = CEDARMAC_FT_INITIAL;
    return ESP_OK;
}

#ifdef CONFIG_CEDARMAC_LINK_QUALITY
esp_err_t idf_ap_quality(unsigned aid, cedarmac_link_quality_t *quality)
{
    if (aid != 1) {
        return ESP_ERR_NOT_FOUND;
    }
    *quality = (cedarmac_link_quality_t){.tx_acked = 5, .rssi_dbm = -65};
    return ESP_OK;
}
#endif

#ifdef CONFIG_CEDARMAC_AP_STATS
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
esp_err_t idf_ap_peer_limit(unsigned aid, const idf_ap_limit_t *limit)
{
    assert(limit->kbps == 128);
    return aid == 1 && limit->association == 17 ? ESP_OK : ESP_ERR_NOT_FOUND;
}
#endif

esp_err_t idf_ap_peer_stats(unsigned aid, cedarmac_ap_stats_t *stats)
{
    if (aid != 1) {
        return ESP_ERR_NOT_FOUND;
    }
    *stats = (cedarmac_ap_stats_t){.depth = 2, .asleep = true};
    return ESP_OK;
}
#endif

esp_err_t idf_ap_transition(unsigned aid, cedarmac_transition_t *result)
{
    return aid && !result ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t idf_ap_neighbors(const cedarmac_neighbor_t *entries, size_t count)
{
    return !count && !entries ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t idf_radio_join(const idf_seen_t *target)
{
    assert(sta_init(&sta, idf.mac[0], idf.profiles[0].ssid, 6));
    sta.mobility.tune = visit;
    sta.rrm.enabled = idf.profiles[0].config.sta.rm_enabled;
    sta.btm.enabled = idf.profiles[0].config.sta.btm_enabled;
    sta.rrm.report = idf_neighbor_report;
    sta.submit = idf_probe;
    sta.channels = idf.channels;
    sta.disable_11b = idf.disable_11b[WIFI_IF_STA];
    sta.strongest = idf.profiles[0].config.sta.scan_method == WIFI_ALL_CHANNEL_SCAN;
    if (target && !join_error) {
        sta.scan_mode = STA_SCAN_ACTIVE;
        esp_err_t err = idf_prepare_join(&sta, target);
        if (err != ESP_OK) {
            sta_deinit(&sta);
        }
        return err;
    }
    return join_error;
}

void idf_radio_leave(void)
{
    ++leaves;
    sta_deinit(&sta);
}

bool idf_now_busy(void) { return busy || now_active(); }
bool idf_now_idle(void) { return !busy && now_idle(); }
bool idf_now_detach(void) { return !busy && now_detach(); }

esp_err_t idf_now_channel(const now_channel_request_t *request)
{
    return call(IDF_NOW_CHANNEL, .input = request);
}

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
    assert(call(IDF_DYNAMIC_CS, .value = true) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_FTM_START) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_FTM_END) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_FTM_REPORT) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_FTM_OFFSET) == ESP_ERR_WIFI_NOT_STARTED);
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
    wifi_band_t initial_band;
    uint8_t primary = UINT8_MAX, protocol;
    wifi_second_chan_t second = WIFI_SECOND_CHAN_ABOVE;
    uint16_t no_aid = UINT16_MAX;
    wifi_config_t inactive;
    wifi_scan_default_params_t defaults;
    assert(call(IDF_GET_BAND, .out = &initial_band) == ESP_OK && initial_band == WIFI_BAND_2G);
    assert(call(IDF_GET_CHANNEL, .out = &primary, .extra = &second) == ESP_OK &&
           primary == 0 && second == WIFI_SECOND_CHAN_NONE);
    assert(call(IDF_GET_HOME, .out = &primary, .extra = &second) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_STA_AID, .out = &no_aid) == ESP_OK && !no_aid);
    assert(call(IDF_RSSI_THRESHOLD, .value = -65) == ESP_OK);
    assert(call(IDF_RSSI_THRESHOLD, .value = -101) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_MAX) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_GET_PROTOCOL, .role = WIFI_IF_AP, .out = &protocol) == ESP_OK && protocol == 7);
    assert(call(IDF_GET_CONFIG, .role = WIFI_IF_AP, .out = &inactive) == ESP_OK);
    wifi_bandwidth_t width = 0;
    assert(call(IDF_SET_WIDTH, .role = WIFI_IF_MAX, .value = WIFI_BW20) == ESP_ERR_WIFI_IF);
    assert(call(IDF_SET_WIDTH, .role = WIFI_IF_AP, .value = WIFI_BW20) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_GET_WIDTH, .role = WIFI_IF_AP, .out = &width) == ESP_OK && width == WIFI_BW20);
    assert(call(IDF_SET_PROTOCOL, .role = WIFI_IF_AP, .value = protocol) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_TIMES) == ESP_ERR_WIFI_NOT_STARTED);
    assert(call(IDF_GET_TIMES, .out = &defaults) == ESP_ERR_WIFI_CONN);
    assert(call(IDF_CLIENTS) == ESP_ERR_WIFI_MODE && call(IDF_AP_INFO) == ESP_ERR_WIFI_CONN);
    assert(call(IDF_CONNECT) == ESP_ERR_WIFI_NOT_STARTED);
#ifdef CONFIG_CEDARMAC_NVS
    assert(call(IDF_STORAGE, .value = WIFI_STORAGE_FLASH) == ESP_OK && !idf.store_flash);
#else
    assert(call(IDF_STORAGE, .value = WIFI_STORAGE_FLASH) == ESP_ERR_NOT_SUPPORTED);
#endif
    assert(call(IDF_SET_MAC, .input = idf.mac[1]) == ESP_ERR_WIFI_MAC);
    assert(!idf.disable_11b[WIFI_IF_STA] && !idf.disable_11b[WIFI_IF_AP]);
    assert(call(IDF_SET_11B, .role = WIFI_IF_MAX, .value = 1) == ESP_ERR_WIFI_IF);
    assert(call(IDF_SET_11B, .role = WIFI_IF_AP, .value = 1) == ESP_OK);
    assert(!idf.disable_11b[WIFI_IF_STA] && idf.disable_11b[WIFI_IF_AP]);
    assert(call(IDF_SET_11B, .role = WIFI_IF_STA, .value = 1) == ESP_OK);
    assert(idf.disable_11b[WIFI_IF_STA] && idf.disable_11b[WIFI_IF_AP]);
    assert(call(IDF_SET_11B, .role = WIFI_IF_AP, .value = 0) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_NULL) == ESP_OK);
    assert(call(IDF_SET_WIDTH, .role = WIFI_IF_STA, .value = WIFI_BW20) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_WIDTH, .role = WIFI_IF_AP, .value = WIFI_BW20) == ESP_ERR_INVALID_ARG);
    start_error = ESP_ERR_NO_MEM;
    assert(call(IDF_START) == start_error && !idf.started);
    start_error = ESP_OK;
    assert(call(IDF_START) == ESP_OK && call(IDF_START) == ESP_OK && starts == 2);
    assert(call(IDF_GET_STATS, .out = &stats) == ESP_OK && stats.rx_pool == 10 && stats.channel == 1);
    assert(!events[WIFI_EVENT_STA_START] && !events[WIFI_EVENT_AP_START]);
    assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == 1 && !last_home.old_chan && last_home.new_chan == 1);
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
    assert(call(IDF_AP_ISOLATION, .value = true) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_AP_FT) == ESP_ERR_WIFI_MODE);
#ifdef CONFIG_CEDARMAC_MBO
    assert(call(IDF_AP_MBO) == ESP_ERR_WIFI_MODE);
    cedarmac_mbo_channels_t channels = {0};
    assert(mbo_add(&channels, 81, 6, 1, 2));
    assert(call(IDF_MBO_CHANNELS, .input = &channels) == ESP_OK && idf.mbo.revision == 1);
    assert(call(IDF_MBO_CHANNELS, .input = &channels) == ESP_OK && idf.mbo.revision == 1);
    assert(mbo_add(&channels, 81, 11, 0, 1) && idf.mbo.channels.reported == 64);
    assert(call(IDF_MBO_CHANNELS, .input = &channels) == ESP_OK && idf.mbo.revision == 2);
#endif
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    assert(call(IDF_AP_MEASURE) == ESP_ERR_WIFI_MODE);
#endif
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    assert(call(IDF_STA_QUALITY) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_AP_QUALITY) == ESP_ERR_WIFI_MODE);
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
    assert(call(IDF_AP_PEER_STATS) == ESP_ERR_WIFI_MODE);
#endif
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
    wifi_ftm_initiator_cfg_t ftm = {.channel = 6};
    wifi_ftm_report_entry_t report[2], saved[2];
    memset(saved, 0xa5, sizeof(saved));
    memcpy(report, saved, sizeof(report));
    assert(call(IDF_FTM_START, .input = &ftm) == ESP_ERR_NOT_SUPPORTED);
    assert(call(IDF_FTM_START) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_FTM_END) == ESP_OK && call(IDF_FTM_END) == ESP_OK);
    assert(call(IDF_FTM_OFFSET, .value = -12) == ESP_ERR_NOT_SUPPORTED);
    assert(call(IDF_FTM_REPORT) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_FTM_REPORT, .out = report) == ESP_OK);
    assert(call(IDF_FTM_REPORT, .out = report, .value = 2) == ESP_OK);
    assert(!memcmp(report, saved, sizeof(report)) && !events[WIFI_EVENT_FTM_REPORT]);
    puts("PASS  Original ESP32 FTM return values preserve report storage and emit no ranging event");
    assert(call(IDF_DYNAMIC_CS, .value = true) == ESP_OK && !idf.dynamic_cs);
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
    assert(call(IDF_SET_WIDTH, .role = WIFI_IF_STA, .value = WIFI_BW20) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_DYNAMIC_CS, .value = true) == ESP_OK && !idf.dynamic_cs);
    assert(call(IDF_AP_SWITCH, .value = 6) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_AP_NEIGHBORS) == ESP_OK);
    assert(call(IDF_AP_BTM, .value = true) == ESP_OK);
    assert(call(IDF_AP_TRANSITION, .value = 1) == ESP_OK);
#ifdef CONFIG_CEDARMAC_MBO
    cedarmac_mbo_peer_t mbo;
    assert(call(IDF_AP_MBO, .value = CEDARMAC_MBO_ACCEPT) == ESP_OK);
    assert(call(IDF_AP_MBO, .value = 1, .out = &mbo) == ESP_OK && mbo.cellular == 3);
    assert(call(IDF_AP_MBO, .value = 2, .out = &mbo) == ESP_ERR_NOT_FOUND);
#endif
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    cedarmac_measure_type_t measurement = CEDARMAC_MEASURE_LINK;
    cedarmac_measurement_t sample;
    assert(call(IDF_AP_MEASURE, .value = 1, .input = &measurement) == ESP_OK);
    assert(call(IDF_AP_MEASURE, .value = 1, .out = &sample) == ESP_OK);
    assert(sample.type == measurement && sample.status == CEDARMAC_MEASURE_PENDING);
    assert(call(IDF_AP_MEASURE, .value = 2, .out = &sample) == ESP_ERR_NOT_FOUND);
#endif
    assert(call(IDF_AP_SWITCH, .value = 12) == ESP_ERR_INVALID_ARG);
    busy = true;
    assert(call(IDF_AP_SWITCH, .value = 1) == ESP_ERR_WIFI_STATE);
    busy = false;
    assert(call(IDF_AP_SWITCH, .value = 1) == ESP_OK && idf.ap_target == 1);
    assert(call(IDF_AP_SWITCH, .value = 2) == ESP_ERR_WIFI_STATE && idf.home == 6);
    idf_ap_switched(false);
    assert(!idf.ap_target && idf.home == 6 && last_home.new_chan == 6);
    unsigned changes = events[WIFI_EVENT_HOME_CHANNEL_CHANGE];
    assert(call(IDF_AP_SWITCH, .value = 1) == ESP_OK);
    idf_ap_switched(true);
    assert(!idf.ap_target && idf.home == 1 && idf.profiles[WIFI_IF_AP].config.ap.channel == 1);
    assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == changes + 1);
    assert(last_home.old_chan == 6 && last_home.new_chan == 1);
    assert(last_home.old_snd == WIFI_SECOND_CHAN_NONE && last_home.new_snd == WIFI_SECOND_CHAN_NONE);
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
    bool isolated = false;
    assert(call(IDF_AP_ISOLATION, .out = &isolated) == ESP_OK && isolated);
    assert(call(IDF_AP_ISOLATION, .value = true) == ESP_OK);
#ifdef CONFIG_CEDARMAC_AP_RELAY
    assert(call(IDF_AP_ISOLATION, .value = false) == ESP_OK);
    assert(call(IDF_AP_ISOLATION, .out = &isolated) == ESP_OK && !isolated);
#else
    assert(call(IDF_AP_ISOLATION, .value = false) == ESP_ERR_NOT_SUPPORTED);
#endif
    assert(call(IDF_START) == ESP_OK && call(IDF_AP_DOMAIN) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_AP_ISOLATION, .value = true) == ESP_ERR_WIFI_NOT_STOPPED);
    bool active_policy;
    assert(call(IDF_AP_ISOLATION, .out = &active_policy) == ESP_OK && active_policy == isolated);
    cedarmac_ft_status_t ft;
    assert(call(IDF_AP_FT, .value = 1, .out = &ft) == ESP_OK && ft == CEDARMAC_FT_INITIAL);
    assert(call(IDF_AP_FT, .value = 2, .out = &ft) == ESP_ERR_NOT_FOUND);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    cedarmac_link_quality_t link;
    assert(call(IDF_AP_QUALITY, .value = 1, .out = &link) == ESP_OK);
    assert(link.tx_acked == 5 && link.rssi_dbm == -65 && link.channel == idf.home);
    assert(call(IDF_AP_QUALITY, .value = 2, .out = &link) == ESP_ERR_NOT_FOUND);
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
    cedarmac_ap_stats_t peer_stats;
    assert(call(IDF_AP_PEER_STATS, .value = 1, .out = &peer_stats) == ESP_OK);
    assert(peer_stats.asleep && peer_stats.depth == 2);
    assert(call(IDF_AP_PEER_STATS, .value = 2, .out = &peer_stats) == ESP_ERR_NOT_FOUND);
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    idf_ap_limit_t limit = {.kbps = 128, .association = 17};
    assert(call(IDF_AP_PEER_LIMIT, .value = 1, .input = &limit) == ESP_OK);
    ++limit.association;
    assert(call(IDF_AP_PEER_LIMIT, .value = 1, .input = &limit) == ESP_ERR_NOT_FOUND);
#endif
#endif
    assert(call(IDF_STOP) == ESP_OK && idf.profiles[1].ap_ft);
    assert(call(IDF_AP_ISOLATION, .out = &active_policy) == ESP_OK && active_policy == isolated);
    assert(call(IDF_AP_DOMAIN) == ESP_OK && !idf.profiles[1].ap_ft);
    assert(call(IDF_AP_DOMAIN, .input = domain) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK && !idf.profiles[1].ap_ft);
    assert(call(IDF_AP_ISOLATION, .out = &isolated) == ESP_OK && isolated);
    puts("PASS  SoftAP isolation starts enabled, stays fixed while active and resets with the profile");
    idf_profile_clear(&p);
    puts("PASS  FT-PSK requires a stopped WPA2 AP and survives only with its current RAM profile");
    assert(call(IDF_RESTORE) == ESP_OK && !idf.profiles[1].ssid[0] && idf.home == 1);
    assert(!idf.disable_11b[WIFI_IF_STA] && !idf.disable_11b[WIFI_IF_AP]);
    puts("PASS  Independent station and SoftAP 11b rate settings across stop, restart and restore");
    puts("PASS  ESP-IDF role selection, failed start, wake locks, shutdown and RAM reset");
}

static void switch_roles(void)
{
    assert(!idf.started && idf.mode == WIFI_MODE_STA);
    assert(call(IDF_START) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_ERR_WIFI_SSID);
    assert(idf.started && idf.mode == WIFI_MODE_STA && call(IDF_STOP) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    wifi_config_t ap = {.ap = {.ssid = "ap", .channel = 6}};
    idf_profile_t p;
    assert(idf_profile_prepare(WIFI_IF_AP, &ap, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    idf_profile_clear(&p);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    assert(call(IDF_START) == ESP_OK && channel == 1);
    unsigned initial = starts;
    trace_roles = true;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_NULL) == ESP_ERR_WIFI_NOT_STOPPED);
    busy = true;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_ERR_WIFI_STATE);
    busy = false;
    idf.scanning = true;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_ERR_WIFI_STATE);
    idf.scanning = false;
    idf.connected = true;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_ERR_WIFI_STATE);
    idf.connected = false;
    stage_error = ESP_ERR_NO_MEM;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == stage_error && !staged);
    stage_error = ESP_OK;
    failed_channel = 6;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_ERR_TIMEOUT && !staged);
    failed_channel = 0;
    assert(!role_count && idf.mode == WIFI_MODE_STA && idf.started && channel == 1);

    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK && channel == 6);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK && role_count == 2);
    clients = 1;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK && !idf_station());
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_ERR_WIFI_STATE && role_count == 3);
    clients = 0;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK && channel == 6);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK && idf_ap());
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK && idf_station());
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK && !idf_ap());
    trace_roles = false;
    const wifi_event_t expected[] = {
        WIFI_EVENT_HOME_CHANNEL_CHANGE, WIFI_EVENT_AP_START, WIFI_EVENT_STA_STOP,
        WIFI_EVENT_AP_STOP, WIFI_EVENT_STA_START, WIFI_EVENT_STA_STOP, WIFI_EVENT_AP_START,
        WIFI_EVENT_STA_START, WIFI_EVENT_AP_STOP,
    };
    assert(role_count == sizeof(expected) / sizeof(*expected));
    assert(!memcmp(expected, role_events, sizeof(expected)));
    assert(!staged && starts == initial && idf.started && call(IDF_STOP) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK && last_home.new_chan == 6);
    role_count = 0;
    trace_roles = true;
    start_error = ESP_ERR_TIMEOUT;
    assert(call(IDF_START) == ESP_ERR_TIMEOUT && !role_count && !idf.started);
    start_error = ESP_OK;
    assert(call(IDF_START) == ESP_OK && channel == 6 && idf.current == 6);
    assert(call(IDF_START) == ESP_OK);
    trace_roles = false;
    const wifi_event_t dual[] = {
        WIFI_EVENT_HOME_CHANNEL_CHANGE, WIFI_EVENT_STA_START,
        WIFI_EVENT_HOME_CHANNEL_CHANGE, WIFI_EVENT_AP_START,
    };
    assert(role_count == sizeof(dual) / sizeof(*dual));
    assert(!memcmp(dual, role_events, sizeof(dual)));
    assert(last_home.old_chan == 1 && last_home.new_chan == 6);
    assert(call(IDF_STOP) == ESP_OK);
    ap.ap.channel = 1;
    assert(idf_profile_prepare(WIFI_IF_AP, &ap, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    idf_profile_clear(&p);
    role_count = 0;
    trace_roles = true;
    assert(call(IDF_START) == ESP_OK && channel == 1 && idf.current == 1);
    trace_roles = false;
    assert(role_count == 3 && role_events[0] == WIFI_EVENT_HOME_CHANNEL_CHANGE);
    assert(role_events[1] == WIFI_EVENT_STA_START && role_events[2] == WIFI_EVENT_AP_START);
    assert(last_home.old_chan == 6 && last_home.new_chan == 1);
    assert(call(IDF_STOP) == ESP_OK);
    assert(call(IDF_RESTORE) == ESP_OK);
    puts("PASS  APSTA startup announces station and AP channels in order only after a successful start");
    puts("PASS  Live STA/APSTA/AP roles, event order, busy guards and failed allocation or tune");
}

static void channel_history(void)
{
    wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
    assert(call(IDF_START) == ESP_OK && idf.home == 1);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    unsigned changes = events[WIFI_EVENT_HOME_CHANNEL_CHANGE];
    assert(call(IDF_INIT) == ESP_OK && call(IDF_START) == ESP_OK);
    assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == changes);

    assert(call(IDF_SET_CHANNEL, .value = 6, .input = &second) == ESP_OK);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    assert(call(IDF_INIT) == ESP_OK && call(IDF_START) == ESP_OK);
    assert(idf.home == 1 && idf.current == 1);
    assert(last_home.old_chan == 6 && last_home.new_chan == 1);

    assert(call(IDF_SET_CHANNEL, .value = 11, .input = &second) == ESP_OK);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_RESTORE) == ESP_OK);
    assert(call(IDF_START) == ESP_OK && idf.home == 1 && idf.current == 1);
    assert(last_home.old_chan == 11 && last_home.new_chan == 1);
    assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == changes + 4);
    assert(call(IDF_STOP) == ESP_OK);
    puts("PASS  Home channel events retain history across reinit and restore without retuning to the old channel");
}

#ifdef CONFIG_CEDARMAC_IDF_AP_START_EVENTS
static void ap_start_events(void)
{
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    const struct {
        uint8_t primary;
        wifi_second_chan_t candidate;
    } cases[] = {
        {6, WIFI_SECOND_CHAN_ABOVE}, {6, WIFI_SECOND_CHAN_ABOVE},
        {11, WIFI_SECOND_CHAN_BELOW}, {6, WIFI_SECOND_CHAN_BELOW},
        {1, WIFI_SECOND_CHAN_ABOVE}, {6, WIFI_SECOND_CHAN_ABOVE},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        wifi_config_t cfg = {.ap = {.ssid = "ap", .channel = cases[i].primary}};
        idf_profile_t profile;
        assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
        assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &profile,
                    .profile_generation = idf_profile_generation()) == ESP_OK);
        idf_profile_clear(&profile);
        if (i == 0) {
            // The implicit 20 MHz default should only report the final channel.
            unsigned changes = events[WIFI_EVENT_HOME_CHANNEL_CHANGE];
            assert(call(IDF_START) == ESP_OK);
            assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == changes + 1);
            assert(call(IDF_STOP) == ESP_OK);
            assert(call(IDF_SET_WIDTH, .role = WIFI_IF_AP, .value = WIFI_BW20) == ESP_OK);
        }
        role_count = 0;
        trace_roles = true;
        assert(call(IDF_START) == ESP_OK);
        trace_roles = false;
        assert(role_count == 3 && role_events[0] == WIFI_EVENT_HOME_CHANNEL_CHANGE &&
               role_events[1] == WIFI_EVENT_HOME_CHANNEL_CHANGE && role_events[2] == WIFI_EVENT_AP_START);
        assert(last_home.old_chan == cases[i].primary && last_home.old_snd == cases[i].candidate);
        assert(last_home.new_chan == cases[i].primary && last_home.new_snd == WIFI_SECOND_CHAN_NONE);
        assert(!idf.ap_secondary && idf_bandwidth(WIFI_IF_AP) == WIFI_BW20);
        assert(call(IDF_STOP) == ESP_OK);
    }

    // A single permitted primary has no secondary to announce.
    wifi_country_t one = {.cc = "US", .schan = 6, .nchan = 1, .policy = WIFI_COUNTRY_POLICY_MANUAL};
    assert(call(IDF_SET_COUNTRY, .input = &one) == ESP_OK);
    unsigned changes = events[WIFI_EVENT_HOME_CHANNEL_CHANGE];
    assert(call(IDF_START) == ESP_OK && !idf.ap_secondary);
    assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == changes && call(IDF_STOP) == ESP_OK);
#ifdef CONFIG_CEDARMAC_AP_HT40
    // An explicit request still fails if its secondary cannot be used.
    assert(call(IDF_SET_WIDTH, .role = WIFI_IF_AP, .value = WIFI_BW40) == ESP_OK);
    assert(call(IDF_START) == ESP_ERR_NOT_SUPPORTED && !idf.started && !idf.ap_secondary);
    assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == changes);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_OK);
    assert(call(IDF_START) == ESP_OK && idf.ap_secondary == 1);
    assert(events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == changes + 1);
    assert(call(IDF_SET_COUNTRY, .input = &one) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_STOP) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    assert(idf_bandwidth(WIFI_IF_AP) == WIFI_BW20);
#endif
    assert(call(IDF_RESTORE) == ESP_OK);
    puts("PASS  Optional SoftAP startup notifications preserve HT20 and respect the channel plan");
}
#endif

static void protection(void)
{
    assert(call(IDF_DISABLE_PMF, .role = WIFI_IF_MAX) == ESP_ERR_WIFI_IF);
    assert(call(IDF_DISABLE_PMF, .role = WIFI_IF_AP) == ESP_OK);
    wifi_config_t cfg = {.sta = {.ssid = "test", .password = "public-test",
                                .threshold.authmode = WIFI_AUTH_WPA2_PSK, .pmf_cfg.required = true}};
    idf_profile_t p;
    for (unsigned disabled = 0; disabled <= 1; ++disabled) {
        cfg.sta.disable_wpa3_compatible_mode = disabled;
        assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &p) == ESP_OK);
        assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
        if (!disabled) {
            assert(call(IDF_DISABLE_PMF) == ESP_ERR_INVALID_ARG);
            assert(idf.profiles[0].config.sta.pmf_cfg.required);
        }
    }
    assert(call(IDF_DISABLE_PMF) == ESP_OK);
    assert(call(IDF_GET_CONFIG, .out = &cfg) == ESP_OK);
    assert(!cfg.sta.pmf_cfg.capable && !cfg.sta.pmf_cfg.required && cfg.sta.disable_wpa3_compatible_mode);
    assert(!idf.profiles[WIFI_IF_STA].pwe);
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_DISABLE_PMF) == ESP_ERR_INVALID_ARG);
    assert(idf.profiles[WIFI_IF_STA].pwe && idf.profiles[WIFI_IF_STA].config.sta.pmf_cfg.required);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    cfg = (wifi_config_t){.ap = {.ssid = "test", .password = "public-test",
                                .authmode = WIFI_AUTH_WPA2_PSK, .pmf_cfg.required = true}};
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_START) == ESP_OK);
    assert(call(IDF_DISABLE_PMF, .role = WIFI_IF_AP) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_STOP) == ESP_OK);
    assert(call(IDF_DISABLE_PMF, .role = WIFI_IF_AP) == ESP_OK);
    assert(call(IDF_GET_CONFIG, .role = WIFI_IF_AP, .out = &cfg) == ESP_OK);
    assert(!cfg.ap.pmf_cfg.capable && !cfg.ap.pmf_cfg.required);
    cfg.ap.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_DISABLE_PMF, .role = WIFI_IF_AP) == ESP_ERR_INVALID_ARG);
    assert(idf.profiles[WIFI_IF_AP].pwe && idf.profiles[WIFI_IF_AP].config.ap.pmf_cfg.capable);
    assert(call(IDF_AP_DOMAIN, .input = (uint8_t[2]){1}) == ESP_ERR_NOT_SUPPORTED);
    puts("PASS  WPA3 station and transition AP keep PMF enabled and reject FT-PSK overrides");
    cfg.ap.authmode = WIFI_AUTH_WPA3_PSK;
    cfg.ap.pmf_cfg.required = true;
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &p) == ESP_OK);
    for (unsigned i = 0; i < 3; ++i) {
        assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                    .profile_generation = idf_profile_generation()) == ESP_OK);
        assert(!holder.active && !idf.ft_local);
        assert(call(IDF_AP_DOMAIN, .input = (uint8_t[2]){1}) == ESP_OK);
        assert(call(IDF_START) == ESP_OK);
        holder.active = true;
        idf.ft_local = &holder;
        assert(call(IDF_STOP) == ESP_OK && holder.active && idf.ft_local == &holder);
        if (!i) {
            assert(call(IDF_AP_DOMAIN) == ESP_OK && !holder.active && !idf.ft_local);
        }
    }
    assert(call(IDF_RESTORE) == ESP_OK && !holder.active && !idf.ft_local);
    puts("PASS  FT-SAE domain survives restart and clears on disable, AP replacement and restore");
    idf_profile_clear(&p);
    assert(call(IDF_RESTORE) == ESP_OK);
    puts("PASS  PMF policy, explicit opt-out, compatibility settings and active AP protection");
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
    wifi_scan_config_t invalid = {.channel = 14};
    assert(call(IDF_SCAN, .input = &invalid) == ESP_ERR_INVALID_ARG && idf.scanning);
    assert(call(IDF_CONNECT) == ESP_ERR_WIFI_STATE);
    clock_us = 1000000; // RX and the dwell scheduler use the same clock.
    idf_scan_tick(clock_us / 1000);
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
    assert(call(IDF_RECORDS, .out = &ap) == ESP_FAIL);
    unsigned completed = events[WIFI_EVENT_SCAN_DONE];
    c = (wifi_scan_config_t){.channel = 1, .scan_type = WIFI_SCAN_TYPE_PASSIVE, .scan_time.passive = 80};
    assert(call(IDF_SCAN, .input = &c, .out = &signals) == ESP_OK);
    idf_scan_tick(6000);
    idf_scan_tick(6080);
    assert(signals == 4 && signal_result == ESP_OK && events[WIFI_EVENT_SCAN_DONE] == completed + 1);
    assert(call(IDF_SCAN, .input = &c) == ESP_OK);
    assert(call(IDF_SCAN, .input = &c, .out = &signals) == ESP_OK);
    assert(events[WIFI_EVENT_SCAN_DONE] == completed + 2 && signals == 4);
    assert(call(IDF_SCAN, .input = &c) == ESP_OK && signals == 5 && signal_result == ESP_ERR_WIFI_STATE);
    assert(call(IDF_CANCEL) == ESP_OK && call(IDF_CANCEL) == ESP_OK && !idf.scanning);
    assert(events[WIFI_EVENT_SCAN_DONE] == completed + 3 && signals == 5);
    assert(call(IDF_STOP) == ESP_OK);
    puts("PASS  Scan replacement validates input before cancelling, releases each waiter once and reports completions");
    puts("PASS  ESP-IDF shutdown drops pending scan state before a new first visit");
    puts("PASS  ESP-IDF active and passive dwell, results, cancellation, timeout and waiter release");
}

#ifdef CONFIG_CEDARMAC_MULTI_SCAN
static void scan_response(const char *name, int8_t rssi, unsigned primary)
{
    uint8_t f[90] = {FC_PROBE_RESP};
    memcpy(f + RA, idf.mac[0], 6);
    memcpy(f + TA, bssid, 6);
    memcpy(f + ADDR3, bssid, 6);
    f[32] = 100;
    f[34] = 1;
    size_t n = strlen(name);
    f[37] = n;
    memcpy(f + 38, name, n);
    memcpy(f + 38 + n, (uint8_t[]){1, 2, 0x82, 12, 3, 1, primary}, 7);
    assert(!idf_receive(&sta, f, 45 + n, rssi));
}

static void multi_scan(void)
{
    assert(call(IDF_START) == ESP_OK);
    int64_t saved_clock = clock_us;
    clock_us = 100000;
    unsigned before = probes, completed = events[WIFI_EVENT_SCAN_DONE];
    wifi_scan_config_t c = {.channel_bitmap.ghz_2_channels = (1 << 6) | (1 << 13),
        .scan_time = {.active = {.min = 10, .max = 60}, .passive = 120}};
    cedarmac_scan_ssid_t names[] = {{"first", true}, {"test", false}, {"visible", false},
                                   {"12345678901234567890123456789012", true}};
    assert(call(IDF_SCAN, .input = &c, .extra = names, .value = 5) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SCAN, .input = &c, .extra = names) == ESP_ERR_INVALID_ARG);
    c.ssid = (uint8_t *)"conflict";
    assert(call(IDF_SCAN, .input = &c, .extra = names, .value = 4) == ESP_ERR_INVALID_ARG);
    c.ssid = NULL;
    names[1] = names[0];
    assert(call(IDF_SCAN, .input = &c, .extra = names, .value = 4) == ESP_ERR_INVALID_ARG);
    names[1] = (cedarmac_scan_ssid_t){"test", false};
    names[3].ssid[32] = 'x';
    assert(call(IDF_SCAN, .input = &c, .extra = names, .value = 4) == ESP_ERR_WIFI_SSID);
    names[3].ssid[32] = 0;
    assert(call(IDF_SCAN, .input = &c, .extra = names, .value = 4) == ESP_OK);
    names[0].ssid[0] = 'X'; // asynchronous start must own its copy
    probe_busy = true;
    idf_scan_tick(100);
    assert(channel == 6 && probes == before && idf_scan_wait(100) == 1);
    probe_busy = false;
    idf_scan_tick(101);
    assert(probes == before + 1 && !probe_name[0]);
    scan_response("first", -5, 6); // directed request still pending
    idf_scan_tick(102);
    assert(probes == before + 2 && !strcmp(probe_name, "first"));
    idf_scan_tick(103);
    assert(probes == before + 3 && !strcmp(probe_name, names[3].ssid));
    scan_response("unlisted", -2, 6);
    scan_response("first", -6, 5);
    scan_response(names[3].ssid, -40, 6);
    clock_us = 160000;
    scan_response("first", -7, 6); // old-channel reply after the shared deadline
    assert(idf_scan_wait(159) == 1);
    idf_scan_tick(160);
    assert(channel == 13 && probes == before + 3);
    scan_response("first", -8, 13); // no active probes on this channel
    idf_scan_tick(280);
    assert(!idf.scanning && events[WIFI_EVENT_SCAN_DONE] == completed + 1);
    wifi_ap_record_t found;
    assert(call(IDF_RECORDS, .out = &found) == ESP_OK && found.rssi == -40);
    assert(!strcmp((char *)found.ssid, names[3].ssid) && call(IDF_RECORDS, .out = &found) == ESP_FAIL);
    puts("PASS  Four SSIDs share a channel dwell, one wildcard and two explicit directed probes");

    c.channel_bitmap.ghz_2_channels = 0;
    c.channel = 6;
    c.scan_type = WIFI_SCAN_TYPE_PASSIVE;
    assert(call(IDF_SCAN, .input = &c, .extra = names, .value = 4) == ESP_OK);
    idf_scan_tick(300);
    assert(!beacon(-70) && probes == before + 3);
    idf_scan_tick(420);
    assert(call(IDF_RECORDS, .out = &found) == ESP_OK && found.rssi == -70);
    c.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    probe_busy = true;
    assert(call(IDF_SCAN, .input = &c, .extra = names, .value = 4, .out = &signals) == ESP_OK);
    idf_scan_tick(500);
    idf_scan_tick(510);
    assert(idf.scanning);
    idf_scan_tick(560);
    assert(!idf.scanning && signal_result == ESP_ERR_WIFI_STATE);
    probe_busy = false;
    assert(call(IDF_SCAN, .input = &c, .extra = names, .value = 4) == ESP_OK);
    idf_scan_tick(600);
    assert(call(IDF_CANCEL) == ESP_OK);
    idf_scan_tick(601);
    assert(probes == before + 4 && !idf.scanning);
    assert(call(IDF_STOP) == ESP_OK);
    clock_us = saved_clock;
    puts("PASS  Multi-SSID passive filtering, bounded busy slot and cancellation between probes");
}
#endif

static void carrier_checks(void)
{
    int64_t saved = clock_us;
    assert(!idf.dynamic_cs && !sense_updates);
    assert(call(IDF_DYNAMIC_CS, .value = true) == ESP_OK);
    idf_beacon(1000, INT8_MIN);
    idf_beacon(1000, 1);
    idf_beacon(UINT64_MAX, -50);
    idf.current = idf.home == 6 ? 1 : 6;
    idf_beacon(1000, -50);
    idf.current = idf.home;
    assert(!sense_updates);
    idf_beacon(1000, -60);
    assert(sense_dbm == -75 && sense_updates == 1);
    clock_us += 999999;
    idf_beacon(2000, -70);
    assert(sense_updates == 1);
    ++clock_us;
    idf_beacon(3000, -72);
    assert(sense_updates == 2 && sense_dbm == -79);
    assert(call(IDF_DYNAMIC_CS, .value = false) == ESP_OK);
    assert(sense_dbm == -99 && sense_updates == 3);
    assert(call(IDF_DYNAMIC_CS, .value = true) == ESP_OK);
    idf_beacon(4000, -12);
    assert(sense_dbm == -65);
    clock_us += 3000000;
    assert(idf_join_tick(&sta, clock_us / 1000) && sense_dbm == -99);
    idf_beacon(5000, -98);
    assert(sense_dbm == -99);
    idf_carrier_reset();
    idf_beacon(6000, -32);
    assert(sense_dbm == -65);
    clock_us = saved;
    puts("PASS  Dynamic carrier sense uses home beacons, filters RSSI, bounds thresholds and recovers on silence");
}

static void connection(void)
{
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    cedarmac_sta_record_t records[4];
    cedarmac_sta_history_t history;
    assert(call(IDF_RECORDER_ARM, .value = CEDARMAC_RECORD_DISCONNECTED) == ESP_OK);
#endif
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
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    assert(call(IDF_RECORDER_READ, .out = records, .value = 4, .extra = &history) == ESP_OK);
    assert(history.copied == 2 && history.frozen && records[0].events == CEDARMAC_RECORD_JOIN);
    assert(records[1].reason == WIFI_REASON_NO_AP_FOUND && records[1].join == records[0].join);
    uint32_t first_join = records[0].join;
    assert(call(IDF_RECORDER_ARM, .value = CEDARMAC_RECORD_DISCONNECTED) == ESP_OK);
#endif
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
    idf_beacon(UINT64_MAX, -75);
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    idf_beacon(INT64_MAX, -75);
    ++clock_us;
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    idf_beacon(1ULL << 34, -75);
    clock_us += 123;
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && timestamp == (1LL << 34) + 123);
    int rssi;
    uint16_t aid;
    wifi_phy_mode_t mode;
    assert(call(IDF_STA_AID, .out = &aid) == ESP_OK && aid == 9);
    assert(call(IDF_PHY_MODE, .out = &mode) == ESP_OK && mode == WIFI_PHY_MODE_HT20);
    assert(call(IDF_RSSI, .out = &rssi) == ESP_OK && rssi == -48);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    cedarmac_link_quality_t quality;
    idf.quality.tx_acked = 4;
    idf.noise_floor_dbm = -93;
    idf.noise_time_us = 100;
    assert(call(IDF_STA_QUALITY, .out = &quality) == ESP_OK);
    assert(quality.tx_acked == 4 && quality.noise_floor_dbm == -93 && quality.noise_time_us == 100 && quality.rssi_dbm == rssi);
    uint32_t generation = quality.association;
    idf.current = idf.home + 1;
    assert(call(IDF_STA_QUALITY, .out = &quality) == ESP_OK && !quality.noise_time_us);
    idf.current = idf.home;
#endif
    assert(call(IDF_RSSI_THRESHOLD, .value = -50) == ESP_OK);
    assert(beacon(-51) && beacon(-52) && events[WIFI_EVENT_STA_BSS_RSSI_LOW] == 1);
    carrier_checks();
    sta.channel = 1;
    unsigned changes = events[WIFI_EVENT_HOME_CHANNEL_CHANGE];
    idf_switched(&sta);
    assert(idf.dynamic_cs && sense_dbm == -99);
    assert(idf.connected && events[WIFI_EVENT_HOME_CHANNEL_CHANGE] == changes + 1 && leaves == 1);
    assert(last_home.old_chan == 6 && last_home.new_chan == 1);
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    wifi_ap_record_t info;
    assert(call(IDF_AP_INFO, .out = &info) == ESP_OK && info.primary == 1);
    assert(idf.current == 1 && idf.home == 1 && info.bandwidth == WIFI_BW20);
    assert(call(IDF_STA_AID, .out = &aid) == ESP_OK && aid == 9);
    puts("PASS  ESP-IDF channel event updates AP and home channel, retains AID and resets TSF");
    assert(call(IDF_SCAN) == ESP_ERR_WIFI_STATE);
    idf_beacon(6500, -55);
    assert(sense_dbm == -70);
    assert(call(IDF_DISCONNECT) == ESP_OK && leaves == 2 && reason == WIFI_REASON_ASSOC_LEAVE);
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    assert(call(IDF_RECORDER_READ, .out = records, .value = 4, .extra = &history) == ESP_OK);
    assert(history.frozen && history.copied == 3 && records[0].join == first_join + 1);
    assert(records[1].events & CEDARMAC_RECORD_CONNECTED);
    assert(records[2].events & CEDARMAC_RECORD_DISCONNECTED);
    assert(records[2].join == records[0].join && records[2].reason == WIFI_REASON_ASSOC_LEAVE);
    puts("PASS  Recorder captures failed discovery, successful join and explicit disconnect");
#endif
    assert(sense_dbm == -99);
    assert(call(IDF_GET_TSF, .out = &timestamp) == ESP_OK && !timestamp);
    puts("PASS  ESP-IDF TSF uses accepted beacons, checks overflow and resets after disconnect");
    assert(call(IDF_DISCONNECT) == ESP_OK && leaves == 2);
    aid = UINT16_MAX;
    assert(call(IDF_STA_AID, .out = &aid) == ESP_OK && aid == UINT16_MAX);
    assert(call(IDF_RSSI, .out = &rssi) == ESP_FAIL);
    assert(call(IDF_STA_FT, .out = &ft) == ESP_ERR_WIFI_NOT_CONNECT);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    assert(call(IDF_STA_QUALITY, .out = &quality) == ESP_ERR_WIFI_NOT_CONNECT);
#endif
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
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    assert(call(IDF_STA_QUALITY, .out = &quality) == ESP_OK && quality.association != generation && !quality.tx_acked);
    puts("PASS  Station quality reports home-channel noise and resets counters on reconnect");
#endif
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

static void mixed_record(void)
{
    uint8_t f[96] = {FC_BEACON};
    memset(f + RA, 255, 6);
    memcpy(f + TA, bssid, 6);
    memcpy(f + ADDR3, bssid, 6);
    f[32] = 100;
    f[34] = 0x11; // ESS with privacy
    const uint8_t tags[] = {
        0, 4, 't', 'e', 's', 't', 1, 2, 0x82, 12, 3, 1, 6,
        48, 24, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
        2, 0, 0, 15, 172, 2, 0, 15, 172, 8, 0x80, 0,
    };
    memcpy(f + 36, tags, sizeof(tags));
    assert(call(IDF_INIT) == ESP_OK && call(IDF_START) == ESP_OK);
    for (unsigned i = 0; i < 3; ++i) {
        bool opt_out = i == 2;
        wifi_auth_mode_t mode = i == 1 ? WIFI_AUTH_WPA3_PSK : WIFI_AUTH_WPA2_PSK;
        wifi_config_t cfg = {.sta = {.ssid = "test", .password = "public-test",
                                    .threshold.authmode = mode, .disable_wpa3_compatible_mode = opt_out}};
        idf_profile_t p;
        assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &p) == ESP_OK);
        assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
        idf_profile_clear(&p);
        cedar_pmksa_t *session = &idf.profiles[WIFI_IF_STA].session;
        assert(!memcmp(session, &(cedar_pmksa_t){0}, sizeof(*session)));
        if (opt_out) {
            assert(call(IDF_DISABLE_PMF) == ESP_OK);
        }
        assert(call(IDF_CONNECT) == ESP_OK && sta_tick(&sta, 100) == STA_TUNE);
        assert(idf_receive(&sta, f, 36 + sizeof(tags), -50));
        sta.aid = 9;
        memcpy(sta.bssid, bssid, 6);
        idf_connected(&sta);
        wifi_ap_record_t info;
        assert(call(IDF_AP_INFO, .out = &info) == ESP_OK);
        assert(negotiated == mode);
        assert(info.authmode == (opt_out ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_WPA2_WPA3_PSK));
        memset(session, 0x23, sizeof(*session));
        assert(call(IDF_DISCONNECT) == ESP_OK);
        assert(session->expires && session->keys.pmk[0] == 0x23);
        if (i) {
            session->expires = 150;
            idf_join_tick(&sta, 149999);
            assert(session->expires == 150);
            idf_join_tick(&sta, 150000);
            assert(!memcmp(session, &(cedar_pmksa_t){0}, sizeof(*session)));
            memset(session, 0x23, sizeof(*session));
        }
    }
    assert(call(IDF_STOP) == ESP_OK);
    assert(!memcmp(&idf.profiles[WIFI_IF_STA].session, &(cedar_pmksa_t){0}, sizeof(cedar_pmksa_t)));
    assert(call(IDF_DEINIT) == ESP_OK);
    puts("PASS  Transition BSS record, explicit PMF opt-out and negotiated security event");
    puts("PASS  Disconnect retains SAE, expiry, profile replacement and Wi-Fi shutdown erase it");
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

void idf_radio_drain_aux(void)
{
    finish_frame(false);
}

static void raw_frames(void)
{
    assert(call(IDF_INIT) == ESP_OK);
    assert(call(IDF_RAW_TX) == ESP_ERR_WIFI_NOT_STARTED);
    idf_frame_t empty = {0};
    assert(call(IDF_RAW_TX, .input = &empty) == ESP_ERR_INVALID_ARG);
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
    assert(call(IDF_RAW_RATE, .rate_only = true, .input = &rate) == ESP_ERR_INVALID_ARG);
    rate.dcm = false;
    assert(call(IDF_RAW_RATE, .role = WIFI_IF_MAX, .rate_only = true, .input = &rate) == ESP_ERR_WIFI_IF);
    assert(idf.tx_rate[WIFI_IF_STA] == WIFI_PHY_RATE_6M);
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
    // Change the next submission while the first one still owns the hardware.
    rate.rate = WIFI_PHY_RATE_MCS2_LGI;
    assert(call(IDF_RAW_RATE, .rate_only = true, .input = &rate) == ESP_OK);
    assert(idf.tx_rate[WIFI_IF_STA] == rate.rate && idf.tx_rate[WIFI_IF_AP] == WIFI_PHY_RATE_MCS7_SGI);
    assert(idf.transmitting && last_tx.rate == WIFI_PHY_RATE_6M);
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
    assert(last_tx.rate == WIFI_PHY_RATE_MCS2_LGI);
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
    rate = (wifi_tx_rate_config_t){.phymode = WIFI_PHY_MODE_11B, .rate = WIFI_PHY_RATE_1M_L};
    assert(call(IDF_RAW_RATE, .role = WIFI_IF_AP, .rate_only = true, .input = &rate) == ESP_OK);
    p[0] = FC_PROBE_RESP;
    assert(call(IDF_RAW_TX, .role = WIFI_IF_AP, .input = &f) == ESP_OK);
    assert(last_tx.rate == WIFI_PHY_RATE_1M_L && idf.tx_rate[WIFI_IF_STA] == WIFI_PHY_RATE_MCS2_LGI);
    finish_frame(true);
    puts("PASS  Live rate changes affect only later submissions on the selected interface");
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

static int received_action(uint8_t *hdr, uint8_t *data, size_t len, uint8_t ch)
{
    assert(data == hdr + HEADER && ch == channel && len == 2 && *data == 127);
    ++action_rx;
    hdr[0] = *data = 0; // modifications must not reach other radio consumers
    return 0;
}

static void completed_roc(uint32_t context, uint8_t id, wifi_roc_done_status_t status)
{
    assert(context == (uint32_t)(uintptr_t)received_action);
    assert(channel == idf.home && id && status == WIFI_ROC_FAIL && !listening);
    ++roc_callbacks;
}

static void visits(void)
{
    unsigned before = callbacks;
    assert(call(IDF_INIT) == ESP_OK);
    wifi_roc_req_t r = {.type = WIFI_ROC_REQ, .channel = 6, .rx_cb = received_action};
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_WIFI_NOT_STARTED);
    wifi_roc_req_t cancel_roc = {.ifx = WIFI_IF_STA, .type = WIFI_ROC_CANCEL};
    wifi_action_tx_req_t cancel_visit = {.ifx = WIFI_IF_STA, .type = WIFI_OFFCHAN_TX_CANCEL};
    assert(call(IDF_ROC, .out = &cancel_roc) == ESP_OK);
    assert(call(IDF_ACTION_TX, .out = &cancel_visit) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_START) == ESP_OK);
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_INVALID_ARG);
    r.wait_time_ms = 85;
    r.channel = 12;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_INVALID_ARG);
    r.channel = 1;
    r.sec_channel = WIFI_SECOND_CHAN_BELOW;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_INVALID_ARG);
    r.sec_channel = WIFI_SECOND_CHAN_NONE;
    r.channel = 6;
    r.ifx = WIFI_IF_AP;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_WIFI_MODE);
    r.ifx = WIFI_IF_STA;
    busy = true;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_WIFI_STATE);
    busy = false;
    idf.connecting = true;
    assert(call(IDF_ROC, .out = &r) == ESP_FAIL);
    idf.connecting = false;
    assert(!r.op_id && call(IDF_ROC, .out = &r) == ESP_OK && r.op_id);
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_WIFI_ROC_IN_PROGRESS);
    assert(call(IDF_SCAN) == ESP_ERR_WIFI_STATE && call(IDF_CONNECT) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_CHANNEL, .value = 11, .input = &r.sec_channel) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_ERR_WIFI_STATE);
    idf_visit_tick(false, false);
    assert(channel == 1 && idf_visit_busy());
    idf_visit_tick(true, false);
    assert(idf_visit_paused() && idf_visit_wait() == 85 && channel == 6);
    uint8_t primary;
    assert(call(IDF_GET_CHANNEL, .out = &primary, .extra = &r.sec_channel) == ESP_OK && primary == 6);
    assert(call(IDF_GET_HOME, .out = &primary, .extra = &r.sec_channel) == ESP_OK && primary == 1);

    uint8_t p[HEADER + 2] = {FC_ACTION};
    memcpy(p + TA, bssid, 6);
    memcpy(p + RA, idf.mac[0], 6);
    p[HEADER] = 127;
    idf_visit_rx(p, HEADER, 6);
    idf_visit_rx(p, sizeof(p), 1);
    p[1] = PROTECTED;
    idf_visit_rx(p, sizeof(p), 6);
    p[1] = 0;
    assert(!action_rx);
    idf_visit_rx(p, sizeof(p), 6);
    assert(action_rx == 1 && p[0] == FC_ACTION && p[HEADER] == 127);
    memset(p + RA, 255, 6);
    memcpy(p + ADDR3, bssid, 6);
    idf_visit_rx(p, sizeof(p), 6);
    assert(action_rx == 1);
    memset(p + ADDR3, 255, 6);
    idf_visit_rx(p, sizeof(p), 6);
    assert(action_rx == 2);
    memcpy(p + TA, idf.mac[0], 6);
    idf_frame_t frame = {.bytes = p, .len = sizeof(p), .system_sequence = true};
    assert(call(IDF_RAW_TX, .input = &frame) == ESP_OK);
    clock_us += 85000;
    idf_visit_tick(false, false);
    assert(channel == 6 && idf_visit_busy() && !idf_visit_raw(WIFI_IF_STA));
    finish_frame(true);
    idf_visit_tick(true, false);
    assert(!idf_visit_busy() && channel == idf.home && idf_visit_wait() == UINT_MAX);
    assert(roc.status == WIFI_ROC_DONE && roc.op_id == r.op_id && roc.channel == 6);
    assert(roc.context == (uint32_t)(uintptr_t)received_action && events[WIFI_EVENT_ROC_DONE] == 1);
    puts("PASS  Temporary channel, request exclusion, raw DMA ownership and receive filters");

    wifi_roc_req_t cancel = {.type = WIFI_ROC_CANCEL, .op_id = r.op_id};
    r.done_cb = completed_roc;
    r.allow_broadcast = true;
    assert(call(IDF_ROC, .out = &r) == ESP_OK);
    idf_visit_tick(true, false);
    assert(listening && call(IDF_ROC, .out = &cancel) == ESP_ERR_INVALID_ARG);
    memcpy(p + TA, bssid, 6);
    memcpy(p + ADDR3, bssid, 6);
    idf_visit_rx(p, sizeof(p), 6);
    assert(action_rx == 3);
    cancel.op_id = r.op_id;
    assert(call(IDF_ROC, .out = &cancel) == ESP_OK);
    idf_visit_rx(p, sizeof(p), 6);
    idf_visit_tick(true, false);
    assert(action_rx == 3 && roc_callbacks == 1 && events[WIFI_EVENT_ROC_DONE] == 1);
    assert(!listening && channel == idf.home);
    failed_channel = 6;
    r.done_cb = NULL;
    r.allow_broadcast = false;
    assert(call(IDF_ROC, .out = &r) == ESP_OK);
    idf_visit_tick(true, false);
    assert(roc.status == WIFI_ROC_FAIL && !idf_visit_busy() && channel == idf.home);
    failed_channel = 0;
    for (unsigned i = 0; i < 260; ++i) {
        unsigned prev = r.op_id;
        assert(call(IDF_ROC, .out = &r) == ESP_OK && r.op_id && r.op_id != prev);
        idf_visit_tick(false, true);
        assert(!idf_visit_busy() && roc.status == WIFI_ROC_FAIL);
    }
    puts("PASS  ROC cancellation, exclusive done callback, broadcast scope, tune failure and ID wrap");

    assert(call(IDF_SET_COUNTRY_CODE, .input = "KR") == ESP_OK);
    r.sec_channel = WIFI_SECOND_CHAN_ABOVE;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_NOT_SUPPORTED);
    assert(call(IDF_SET_WIDTH, .value = WIFI_BW40) == ESP_OK);
    for (unsigned side = 0; side < 2; ++side) {
        r.sec_channel = side ? WIFI_SECOND_CHAN_ABOVE : WIFI_SECOND_CHAN_BELOW;
        r.channel = side ? 10 : 4;
        assert(call(IDF_ROC, .out = &r) == ESP_ERR_INVALID_ARG);
        r.channel = 6;
        assert(call(IDF_ROC, .out = &r) == ESP_OK);
        idf_visit_tick(true, false);
        wifi_second_chan_t second;
        assert(tuned_second == r.sec_channel);
        assert(call(IDF_GET_CHANNEL, .out = &primary, .extra = &second) == ESP_OK);
        assert(primary == 6 && second == r.sec_channel);
        assert(call(IDF_GET_HOME, .out = &primary, .extra = &second) == ESP_OK);
        assert(primary == 1 && second == WIFI_SECOND_CHAN_NONE);
        clock_us += 85000;
        idf_visit_tick(true, false);
        assert(!idf_visit_busy() && tuned_second == WIFI_SECOND_CHAN_NONE);
    }
    r.sec_channel = WIFI_SECOND_CHAN_NONE;
    assert(call(IDF_SET_WIDTH, .value = WIFI_BW20) == ESP_OK);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "01", .value = true) == ESP_OK);
    puts("PASS  HT40 temporary secondary channel, country boundaries and independent home width");

    wifi_action_tx_req_t *a = calloc(1, sizeof(*a) + IDF_RAW_MAX);
    assert(a);
    a->type = WIFI_OFFCHAN_TX_REQ;
    a->channel = 6;
    a->wait_time_ms = 40;
    a->no_ack = true;
    a->rx_cb = received_action;
    memcpy(a->dest_mac, bssid, 6);
    assert(call(IDF_ACTION_TX, .out = a) == ESP_ERR_INVALID_ARG);
    a->data_len = IDF_RAW_MAX - HEADER + 1;
    assert(call(IDF_ACTION_TX, .out = a) == ESP_ERR_INVALID_ARG);
    a->data_len = IDF_RAW_MAX - HEADER;
    memset(a->data, 0xab, a->data_len);
    a->data[0] = 127;
    assert(call(IDF_ACTION_TX, .out = a) == ESP_OK);
    memset(a->data, 0, a->data_len);
    idf_visit_tick(true, false);
    assert(idf.transmitting && channel == 6 && last_tx.no_ack && last_tx.frame.len == IDF_RAW_MAX);
    assert(sent[0] == FC_ACTION && same(sent + TA, idf.mac[0]) && same(sent + RA, bssid));
    assert(sent[HEADER] == 127 && sent[IDF_RAW_MAX - 1] == 0xab && is_broadcast(sent + ADDR3));
    finish_frame(true);
    assert(action.status == WIFI_ACTION_TX_DONE && action.channel == 6 && action.op_id == a->op_id);
    assert(action.context == (uint32_t)(uintptr_t)received_action);
    assert(events[WIFI_EVENT_ACTION_TX_STATUS] == 1);
    clock_us += 40000;
    idf_visit_tick(true, false);
    assert(action.status == WIFI_ACTION_TX_DURATION_COMPLETED && channel == 1);
    a->data_len = 1;
    a->no_ack = false;
    memcpy(a->bssid, bssid, 6);
    assert(call(IDF_ACTION_TX, .out = a) == ESP_OK);
    idf_visit_tick(true, false);
    assert(!last_tx.no_ack && same(sent + ADDR3, bssid));
    finish_frame(false);
    idf_visit_tick(true, false);
    assert(action.status == WIFI_ACTION_TX_FAILED && channel == 1);
    assert(call(IDF_ACTION_TX, .out = a) == ESP_OK);
    idf_visit_tick(true, false);
    a->type = WIFI_OFFCHAN_TX_CANCEL;
    assert(call(IDF_ACTION_TX, .out = a) == ESP_OK);
    idf_visit_tick(false, false);
    assert(idf.transmitting && idf_visit_busy() && channel == 6);
    finish_frame(true);
    idf_visit_tick(true, false);
    assert(action.status == WIFI_ACTION_TX_OP_CANCELLED && channel == 1);
    assert(events[WIFI_EVENT_ACTION_TX_STATUS] == 4 && callbacks == before);
    puts("PASS  Action ownership, ACK selection, completion order, TX failure and cancellation during DMA");

    // The radio-task hooks simulate the link's null-frame completions.
    idf.connected = true;
    r.wait_time_ms = 501;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_NOT_SUPPORTED);
    r.wait_time_ms = 200;
    assert(call(IDF_ROC, .out = &r) == ESP_OK);
    idf_visit_tick(true, false);
    assert(channel == 1 && idf_visit_null() && pm_sleep == 1);
    idf_visit_ack(true);
    idf_visit_tick(true, false);
    assert(channel == 6 && idf_visit_wait() == 200);
    clock_us += 200000;
    idf_visit_tick(true, false);
    assert(channel == 1 && idf_visit_null() && pm_wake == 1);
    idf_visit_ack(true);
    idf_visit_tick(true, false);
    assert(!idf_visit_busy() && roc.status == WIFI_ROC_DONE);
    assert(call(IDF_ROC, .out = &r) == ESP_OK);
    idf_visit_tick(true, false);
    idf_visit_ack(false);
    idf_visit_tick(true, false);
    assert(channel == 1 && pm_sleep == 2 && !idf_visit_null());
    for (unsigned retry = 1; retry <= 2; ++retry) {
        clock_us += 20000 * retry;
        idf_visit_tick(true, false);
        assert(idf_visit_null() && channel == 1 && pm_sleep == 2 + retry);
        idf_visit_ack(false);
    }
    idf_visit_tick(true, false);
    assert(channel == 1 && pm_wake == 2);
    idf_visit_ack(false);
    clock_us += 20000;
    idf_visit_tick(true, false);
    assert(pm_wake == 3 && idf_visit_null() && channel == 1);
    idf_visit_ack(true);
    idf_visit_tick(true, false);
    assert(!idf_visit_busy() && roc.status == WIFI_ROC_FAIL);
    idf.connected = false;
    assert(call(IDF_ROC, .out = &r) == ESP_OK);
    clock_us += 300000;
    idf_visit_tick(false, false);
    assert(!idf_visit_busy() && channel == 1 && roc.status == WIFI_ROC_FAIL);
    assert(call(IDF_ROC, .out = &r) == ESP_OK);
    idf_visit_tick(true, false);
    clock_us += 200000;
    failed_channel = 1;
    idf_visit_tick(true, false);
    assert(idf_visit_busy() && channel == 6);
    failed_channel = 0;
    idf_visit_tick(true, false);
    assert(!idf_visit_busy() && channel == 1 && roc.status == WIFI_ROC_DONE);
    assert(call(IDF_ROC, .out = &r) == ESP_OK);
    idf_visit_tick(true, false);
    assert(channel == 6 && call(IDF_STOP) == ESP_OK && channel == 1);
    assert(!idf_visit_busy() && roc.status == WIFI_ROC_FAIL);
    assert(call(IDF_START) == ESP_OK);
    a->type = WIFI_OFFCHAN_TX_REQ;
    assert(call(IDF_ACTION_TX, .out = a) == ESP_OK);
    free(a);
    idf_visit_tick(true, false);
    assert(idf.transmitting && channel == 6);
    assert(call(IDF_STOP) == ESP_OK && !idf.transmitting && channel == 1);
    assert(action.status == WIFI_ACTION_TX_OP_CANCELLED && callbacks == before);
    assert(call(IDF_DEINIT) == ESP_OK);
    puts("PASS  Associated visit waits for PM confirmation, recovers on lost ACK and restores on stop");

    assert(call(IDF_INIT) == ESP_OK && call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    wifi_config_t config = {.ap = {.ssid = "test", .channel = 6}};
    idf_profile_t profile;
    assert(idf_profile_prepare(WIFI_IF_AP, &config, &profile) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &profile,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_START) == ESP_OK);
    r.allow_broadcast = true;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_INVALID_ARG);
    r.allow_broadcast = false;
    r.channel = 1;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_NOT_SUPPORTED);
    r.ifx = WIFI_IF_AP;
    assert(call(IDF_ROC, .out = &r) == ESP_ERR_NOT_SUPPORTED);
    r.channel = 6;
    assert(call(IDF_ROC, .out = &r) == ESP_OK);
    idf_visit_tick(true, false);
    assert(idf_visit_busy() && !idf_visit_paused() && channel == 6);
    assert(idf_visit_raw(WIFI_IF_AP) && !idf_visit_raw(WIFI_IF_STA));
    clock_us += 200000;
    idf_visit_tick(true, false);
    assert(!idf_visit_busy() && roc.status == WIFI_ROC_DONE && channel == 6);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    puts("PASS  APSTA home-channel requests keep the AP active and isolate interface ownership");
}

static unsigned delivered, dropped;

static void now_wake(void) {}

static void sent_peer(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    assert(info->ifidx == WIFI_IF_STA && same(info->des_addr, bssid));
    assert(esp_now_is_peer_exist(info->des_addr)); // No peer lock held.
    delivered += status == ESP_NOW_SEND_SUCCESS;
    dropped += status == ESP_NOW_SEND_FAIL;
}

static void peer_visits(void)
{
    wmac_t mac = {0};
    uint8_t frame[NOW_MAX_WIRE], byte = 42;
    now_tx_t tx;
    wifi_init_config_t cfg = {.sta_disconnected_pm = true};
    assert(call(IDF_INIT, .input = &cfg) == ESP_OK && idf.disconnected_pm);
    assert(call(IDF_WAKE_INTERVAL, .value = UINT16_MAX) == ESP_OK && idf.wake_interval == UINT16_MAX);
    assert(call(IDF_RESTORE) == ESP_OK && !idf.wake_interval && idf.disconnected_pm);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    assert(call(IDF_WAKE_INTERVAL, .value = 100) == ESP_ERR_NOT_SUPPORTED);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    assert(call(IDF_START) == ESP_OK);
    esp_now_remain_on_channel_t r = {.type = WIFI_ROC_REQ, .channel = 6, .wait_time_ms = 100};
    assert(esp_now_remain_on_channel(&r) == ESP_ERR_ESPNOW_NOT_INIT);
    now_attach(idf.mac[0], NULL, now_wake);
    now_home(1, true, false);
    assert(call(IDF_WAKE_INTERVAL, .value = 100) == ESP_OK && idf.wake_interval == 100);
    assert(now_schedule(5000).start);
    assert(esp_now_init() == ESP_OK && esp_now_register_send_cb(sent_peer) == ESP_OK);
    assert(esp_now_set_wake_window(20) == ESP_OK);
    assert(!now_continuous() && now_schedule(6000).edge == 26000);
    now_keys(&mac);
    assert(now_schedule(30000).until == 101000);
    assert(call(IDF_WAKE_INTERVAL, .value = 0) == ESP_OK && now_continuous());
    assert(esp_now_set_wake_window(0) == ESP_OK);
    assert(now_schedule(40000).until == INT64_MAX);
    puts("PASS  ESP-IDF wake interval before start, restore, AP rejection and runtime changes");
    esp_now_peer_info_t p = {.channel = 6, .ifidx = WIFI_IF_STA};
    memcpy(p.peer_addr, bssid, 6);
    assert(esp_now_add_peer(&p) == ESP_OK);
    assert(esp_now_send(bssid, &byte, 1) == ESP_ERR_ESPNOW_CHAN);
    wifi_roc_req_t w = {.type = WIFI_ROC_REQ, .channel = 6, .wait_time_ms = 100};
    assert(call(IDF_ROC, .out = &w) == ESP_ERR_WIFI_STATE);
    r.channel = 13;
    assert(esp_now_remain_on_channel(&r) == ESP_ERR_INVALID_ARG);
    r.channel = 6;
    assert(esp_now_remain_on_channel(&r) == ESP_OK && r.op_id);
    assert(esp_now_send(bssid, &byte, 1) == ESP_ERR_INVALID_STATE);
    assert(esp_now_remain_on_channel(&r) == ESP_ERR_WIFI_ROC_IN_PROGRESS);
    idf_visit_tick(true, false);
    now_home(1, true, false); // the home publisher cannot undo the visit
    assert(channel == 6 && idf.home == 1 && !idf_visit_raw(WIFI_IF_STA));
    assert(esp_now_send(bssid, &byte, 1) == ESP_OK);
    now_keys(&mac);
    assert(now_take(&mac, frame, &tx) && tx.len == 44 && frame[39] == byte);
    now_complete(&tx, true);
    assert(delivered == 1 && !dropped);
    assert(esp_now_send(bssid, &byte, 1) == ESP_OK);
    r.type = WIFI_ROC_CANCEL;
    assert(esp_now_remain_on_channel(&r) == ESP_OK);
    assert(esp_now_send(bssid, &byte, 1) == ESP_ERR_INVALID_STATE);
    assert(!now_take(&mac, frame, &tx));
    idf_visit_tick(true, false);
    assert(dropped == 1 && channel == 1 && !idf_visit_busy());
    assert(roc.op_id == r.op_id && roc.channel == 6 && roc.status == WIFI_ROC_FAIL && !roc.context);
    assert(!now_take(&mac, frame, &tx));
    assert(esp_now_send(bssid, &byte, 1) == ESP_ERR_ESPNOW_CHAN);
    puts("PASS  ESP-NOW ROC, peer channel, queue admission, expiry and cancellation callbacks");

    esp_now_switch_channel_t *s = calloc(1, sizeof(*s) + ESP_NOW_MAX_DATA_LEN_V2);
    assert(s);
    s->channel = 11;
    s->type = WIFI_OFFCHAN_TX_REQ;
    s->wait_time_ms = 100;
    memcpy(s->dest_mac, bssid, 6);
    assert(esp_now_switch_channel_tx(s) == ESP_ERR_INVALID_ARG);
    s->data_len = ESP_NOW_MAX_DATA_LEN_V2 + 1;
    assert(esp_now_switch_channel_tx(s) == ESP_ERR_INVALID_ARG);
    s->data_len = ESP_NOW_MAX_DATA_LEN_V2;
    s->dest_mac[0] |= 1;
    assert(esp_now_switch_channel_tx(s) == ESP_ERR_INVALID_ARG);
    memset(s->dest_mac, 0, 6);
    assert(esp_now_switch_channel_tx(s) == ESP_ERR_INVALID_ARG);
    memcpy(s->dest_mac, bssid, 6);
    assert(esp_now_switch_channel_tx(s) == ESP_ERR_ESPNOW_CHAN);
    s->channel = 6;
    s->data[0] = byte;
    assert(!s->op_id && esp_now_switch_channel_tx(s) == ESP_OK && s->op_id);
    s->data[0] = 1;
    assert(esp_now_del_peer(bssid) == ESP_ERR_INVALID_STATE && esp_now_deinit() == ESP_ERR_INVALID_STATE);
    assert(!now_take(&mac, frame, &tx));
    unsigned notifications = events[WIFI_EVENT_ACTION_TX_STATUS];
    idf_visit_tick(true, false);
    now_keys(&mac);
    assert(now_take(&mac, frame, &tx) && tx.len == NOW_MAX_WIRE - 16 && frame[39] == byte);
    assert(now_can_retry());
    clock_us += 100000;
    idf_visit_tick(false, false);
    assert(channel == 6 && idf_visit_busy() && !now_can_retry());
    now_complete(&tx, true);
    idf_visit_tick(true, false);
    assert(channel == 1 && delivered == 2 && dropped == 1);
    assert(action.status == WIFI_ACTION_TX_DURATION_COMPLETED && action.op_id == s->op_id);
    assert(events[WIFI_EVENT_ACTION_TX_STATUS] == notifications + 1 && !action.context);
    assert(esp_now_switch_channel_tx(s) == ESP_OK);
    s->type = WIFI_OFFCHAN_TX_CANCEL;
    assert(esp_now_switch_channel_tx(s) == ESP_OK);
    idf_visit_tick(false, false);
    assert(action.status == WIFI_ACTION_TX_OP_CANCELLED && dropped == 2 && channel == 1);
    free(s);
    assert(esp_now_deinit() == ESP_OK);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    assert(!idf.disconnected_pm && !idf.wake_interval);
    puts("PASS  ESP-NOW off-channel payload copy, DMA drain, independent TX and visit results");
}

static void set_profile(wifi_interface_t role, wifi_config_t config)
{
    idf_profile_t p;
    assert(idf_profile_prepare(role, &config, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = role, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    idf_profile_clear(&p);
}

static void connect_with_peers(void)
{
    assert(call(IDF_INIT) == ESP_OK && call(IDF_START) == ESP_OK);
    set_profile(WIFI_IF_STA, (wifi_config_t){.sta = {.ssid = "test"}});
    now_attach(idf.mac[0], NULL, now_wake);
    now_home(idf.home, true, false);
    assert(esp_now_init() == ESP_OK && idf_now_busy() && idf_now_ready(idf.home));
    // A lost link must be recoverable without deinitializing ESP-NOW.
    for (unsigned i = 0; i < 3; ++i) {
        assert(call(IDF_CONNECT) == ESP_OK && idf.connecting);
        assert(!idf_now_ready(idf.home) && call(IDF_CONNECT) == ESP_ERR_WIFI_STATE);
        idf_disconnected(WIFI_REASON_NO_AP_FOUND);
        assert(idf_now_ready(idf.home) && !idf_now_ready(idf.home + 1));
    }
    // The channel may change with ESP-NOW active, but not under a message.
    wifi_second_chan_t none = WIFI_SECOND_CHAN_NONE;
    uint8_t home = idf.home;
    esp_now_peer_info_t follower = {.peer_addr = {2, 9, 9, 9, 9, 9}};
    assert(esp_now_add_peer(&follower) == ESP_OK);
    assert(call(IDF_SET_CHANNEL, .value = 1, .input = &none) == ESP_OK && channel == 1 && now_idle());
    assert(esp_now_send(follower.peer_addr, (const uint8_t *)"x", 1) == ESP_OK && !now_idle());
    assert(call(IDF_SET_CHANNEL, .value = 11, .input = &none) == ESP_ERR_WIFI_STATE && channel == 1);
    assert(esp_now_deinit() == ESP_OK && esp_now_init() == ESP_OK && now_idle());
    assert(call(IDF_SET_CHANNEL, .value = home, .input = &none) == ESP_OK && channel == home);
    esp_now_remain_on_channel_t r = {.type = WIFI_ROC_REQ, .channel = 6, .wait_time_ms = 100};
    assert(esp_now_remain_on_channel(&r) == ESP_OK && !idf_now_ready(idf.home));
    assert(call(IDF_CONNECT) == ESP_ERR_WIFI_STATE && !idf.connecting);
    r.type = WIFI_ROC_CANCEL;
    assert(esp_now_remain_on_channel(&r) == ESP_OK);
    idf_visit_tick(true, false);
    assert(!idf_visit_busy() && call(IDF_CONNECT) == ESP_OK);
    assert(call(IDF_DISCONNECT) == ESP_OK && esp_now_deinit() == ESP_OK);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);

    // A station that shares its AP's channel never leaves it to join.
    assert(call(IDF_INIT) == ESP_OK && call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    set_profile(WIFI_IF_AP, (wifi_config_t){.ap = {.ssid = "test", .channel = 6}});
    set_profile(WIFI_IF_STA, (wifi_config_t){.sta = {.ssid = "test"}});
    assert(call(IDF_START) == ESP_OK);
    now_attach(idf.mac[0], idf.mac[1], now_wake);
    now_home(6, true, true);
    assert(esp_now_init() == ESP_OK && call(IDF_CONNECT) == ESP_OK);
    assert(idf.connecting && idf_now_ready(6) && !idf_now_ready(1));
    assert(call(IDF_DISCONNECT) == ESP_OK && esp_now_deinit() == ESP_OK);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    puts("PASS  Connecting with ESP-NOW active pauses it only while a station searches channels");
}

#ifdef CONFIG_CEDARMAC_KEY_SPLIT
static void key_allocations(void)
{
    unsigned ap_count, now_count;
    wifi_init_config_t cfg = {.espnow_max_encrypt_num = -1};
    assert(call(IDF_INIT, .input = &cfg) == ESP_ERR_INVALID_ARG);
    cfg.espnow_max_encrypt_num = 8;
    assert(call(IDF_INIT, .input = &cfg) == ESP_OK);
    assert(call(IDF_KEY_SPLIT, .out = &ap_count, .extra = &now_count) == ESP_OK);
    assert(ap_count == 2 && now_count == 8);
    assert(call(IDF_KEY_SPLIT, .value = 11) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    idf_profile_t p = {.auth = WIFI_AUTH_WPA2_PSK, .config.ap.channel = 6};
    p.ssid[0] = 't';
    p.config.ap.max_connection = 3;
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_ERR_INVALID_ARG);
    p.config.ap.max_connection = 2;
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_KEY_SPLIT, .value = 9) == ESP_ERR_INVALID_ARG && wmac_now_capacity() == 8);
    assert(call(IDF_START) == ESP_OK);
    assert(call(IDF_KEY_SPLIT, .value = 6) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_STOP) == ESP_OK);
    p.ap_default_limit = true;
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_KEY_SPLIT, .value = 9) == ESP_OK);
    assert(idf.profiles[1].config.ap.max_connection == 1);
    assert(call(IDF_KEY_SPLIT, .value = 0) == ESP_OK);
    assert(idf.profiles[1].config.ap.max_connection == WMAC_DEFAULT_AP);
    assert(call(IDF_KEY_SPLIT, .value = 10) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    assert(call(IDF_KEY_SPLIT, .value = 10) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    assert(call(IDF_START) == ESP_ERR_INVALID_ARG);
    p.auth = WIFI_AUTH_OPEN;
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_START) == ESP_OK && call(IDF_STOP) == ESP_OK);
    assert(call(IDF_RESTORE) == ESP_OK && wmac_now_capacity() == 10);
    puts("PASS  ESP-IDF startup allocation, protected AP limits, live refusal and open AP");

    wmac_t mac = {0};
    uint8_t frame[NOW_MAX_WIRE], data[] = {5};
    for (unsigned count = 0; count <= WMAC_SHARED_KEYS; ++count) {
        assert(call(IDF_KEY_SPLIT, .value = count) == ESP_OK);
        assert(call(IDF_START) == ESP_OK);
        now_attach(idf.mac[0], NULL, now_wake);
        now_home(1, true, false);
        assert(esp_now_init() == ESP_OK && esp_now_set_pmk((uint8_t[16]){7}) == ESP_OK);
        esp_now_peer_info_t peer = {.peer_addr = {2, 77}, .ifidx = WIFI_IF_STA, .encrypt = true};
        for (unsigned i = 0; i < count; ++i) {
            peer.peer_addr[5] = i + 1;
            memset(peer.lmk, i + 1, sizeof(peer.lmk));
            assert(esp_now_add_peer(&peer) == ESP_OK);
        }
        peer.peer_addr[5] = 20;
        assert(esp_now_add_peer(&peer) == ESP_ERR_ESPNOW_FULL);
        peer.encrypt = false;
        assert(esp_now_add_peer(&peer) == ESP_OK);
        assert(esp_now_send(NULL, data, sizeof(data)) == ESP_OK);
        assert(call(IDF_KEY_SPLIT, .value = 6) == ESP_ERR_WIFI_NOT_STOPPED);
        assert(call(IDF_STOP) == ESP_ERR_WIFI_STATE);
        now_keys(&mac);
        now_tx_t tx;
        for (unsigned i = 0; i <= count; ++i) {
            assert(now_take(&mac, frame, &tx) && tx.len);
            assert(tx.key_slot == (i == count ? WMAC_NOW_CLEAR : i));
            assert(!!(frame[1] & PROTECTED) == (i != count));
            now_complete(&tx, true);
        }
        assert(!now_take(&mac, frame, &tx));
        assert(esp_now_deinit() == ESP_OK && call(IDF_STOP) == ESP_OK);
        now_keys(&mac);
        assert(!WMAC_REG(&mac, 0x814));
    }
    assert(call(IDF_DEINIT) == ESP_OK && wmac_now_capacity() == WMAC_DEFAULT_NOW);
    puts("PASS  ESP-NOW enforces each encrypted peer limit, preserves queued sends and restarts cleanly");
}
#endif

#ifdef CONFIG_CEDARMAC_WDS
static unsigned wds_sent;

esp_err_t idf_wds_queue(const uint8_t *frame, size_t len)
{
    assert(len == 64 && frame[12] == 8);
    return ++wds_sent == 1 ? ESP_OK : ESP_ERR_NO_MEM;
}

static void wired_receive(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    (void)frame;
    (void)len;
    assert(false);
}

static void wds_commands(void)
{
    assert(call(IDF_INIT) == ESP_OK);
    cedarmac_wds_config_t cfg = {
        .clients = {{2, 4, 6, 0, 0, 1}, {2, 4, 6, 0, 0, 2}}, .count = 2,
        .receive = wired_receive,
    };
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    assert(call(IDF_WDS_CONFIG, .input = &cfg) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    assert(call(IDF_WDS_CONFIG, .input = &cfg) == ESP_ERR_WIFI_SSID);
    wifi_config_t c = {0};
    memcpy(c.sta.ssid, "test", 4);
    idf_profile_t p;
    assert(idf_profile_prepare(WIFI_IF_STA, &c, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
    for (unsigned i = 0; i < 6; ++i) {
        cedarmac_wds_config_t bad = cfg;
        switch (i) {
        case 0: bad.count = 0; break;
        case 1: bad.count = CEDARMAC_WDS_CLIENTS + 1; break;
        case 2: bad.receive = NULL; break;
        case 3: bad.clients[0][0] |= 1; break;
        case 4: memcpy(bad.clients[0], bad.clients[1], 6); break;
        case 5: memcpy(bad.clients[0], idf.mac[0], 6); break;
        }
        assert(call(IDF_WDS_CONFIG, .input = &bad) == ESP_ERR_INVALID_ARG && !idf.wds.count);
    }
    assert(call(IDF_WDS_CONFIG, .input = &cfg) == ESP_OK);
    cfg.count = 0;
    assert(idf.wds.count == 2);
    assert(call(IDF_SET_MAC, .input = cfg.clients[1]) == ESP_ERR_WIFI_MAC);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_START) == ESP_OK);
    assert(call(IDF_WDS_CONFIG) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) ==
           ESP_ERR_WIFI_NOT_STOPPED);
    uint8_t frame[64] = {2, 4, 6, 0, 0, 3, [12] = 8};
    memcpy(frame + 6, cfg.clients[0], 6);
    idf_command_t send = {.op = IDF_WDS_TX, .input = frame, .value = sizeof(frame)};
    assert(idf_dispatch(&send) == ESP_ERR_WIFI_NOT_CONNECT);
    assert(call(IDF_CONNECT) == ESP_OK);
    memcpy(sta.bssid, bssid, 6);
    sta.phase = STA_ASSOCIATED;
    sta.aid = 9;
    sta.channel = 6;
    idf_connected(&sta);
    assert(idf_dispatch(&send) == ESP_OK);
    assert(idf_dispatch(&send) == ESP_ERR_NO_MEM);
    frame[11] = 3;
    assert(idf_dispatch(&send) == ESP_ERR_INVALID_ARG && wds_sent == 2);
    assert(call(IDF_DISCONNECT) == ESP_OK);
    assert(idf_dispatch(&send) == ESP_ERR_WIFI_NOT_CONNECT);
    assert(call(IDF_STOP) == ESP_OK && idf.wds.count == 2);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(!idf.wds.count);
    assert(call(IDF_DEINIT) == ESP_OK);
    puts("PASS  WDS station profile, address registration, queue pressure and disconnect");
}
#endif

#ifdef CONFIG_CEDARMAC_AP_WDS
static void ap_wds_commands(void)
{
    cedarmac_ap_wds_config_t cfg = {
        .routes = {
            {{2, 1, 0, 0, 0, 1}, {2, 2, 0, 0, 0, 1}},
            {{2, 1, 0, 0, 0, 1}, {2, 2, 0, 0, 0, 2}},
        },
        .count = 2,
    };
    assert(call(IDF_INIT) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    assert(call(IDF_AP_WDS_CONFIG, .input = &cfg) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    assert(call(IDF_AP_WDS_CONFIG, .input = &cfg) == ESP_ERR_WIFI_SSID);
    wifi_config_t c = {.ap = {.ssid = "bridge", .channel = 6}};
    idf_profile_t p;
    assert(idf_profile_prepare(WIFI_IF_AP, &c, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK);
    assert(call(IDF_AP_WDS_CONFIG, .input = &cfg) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    assert(call(IDF_SET_MAC, .input = cfg.routes[0].client) == ESP_ERR_WIFI_MAC);
    assert(call(IDF_SET_MAC, .role = WIFI_IF_AP, .input = cfg.routes[0].station) == ESP_ERR_WIFI_MAC);
    for (unsigned i = 0; i < 8; ++i) {
        cedarmac_ap_wds_config_t bad = cfg;
        switch (i) {
        case 0: bad.count = 0; break;
        case 1: bad.count = CEDARMAC_WDS_CLIENTS + 1; break;
        case 2: bad.routes[1].station[0] |= 1; break;
        case 3: memset(bad.routes[0].client, 0, 6); break;
        case 4: memcpy(bad.routes[0].client, bad.routes[1].client, 6); break;
        case 5: memcpy(bad.routes[1].station, bad.routes[0].client, 6); break;
        case 6: memcpy(bad.routes[1].station, idf.mac[WIFI_IF_AP], 6); break;
        case 7: memcpy(bad.routes[1].client, idf.mac[WIFI_IF_STA], 6); break;
        }
        assert(call(IDF_AP_WDS_CONFIG, .input = &bad) == ESP_ERR_INVALID_ARG);
        assert(!memcmp(&idf.ap_wds, &cfg, sizeof(cfg)));
    }
    cfg.routes[0].client[5] = 3;
    assert(idf.ap_wds.routes[0].client[5] == 1);
    assert(call(IDF_START) == ESP_OK);
    assert(call(IDF_AP_WDS_CONFIG) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_STOP) == ESP_OK && idf.ap_wds.count == 2);
    assert(call(IDF_AP_WDS_CONFIG) == ESP_OK && !idf.ap_wds.count);
    assert(call(IDF_AP_WDS_CONFIG, .input = &cfg) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &p,
                .profile_generation = idf_profile_generation()) == ESP_OK && !idf.ap_wds.count);
    idf_profile_clear(&p);
    assert(call(IDF_DEINIT) == ESP_OK);
    puts("PASS  SoftAP WDS route ownership, mode changes, address conflicts and profile replacement");
}
#endif

#ifdef CONFIG_CEDARMAC_IBSS
static void ibss_commands(void)
{
    assert(call(IDF_INIT) == ESP_OK);
    cedarmac_ibss_config_t cfg = {
        .ssid = {'n','e','t'}, .ssid_len = 3, .channel = 6, .create = true,
        .bssid = {2, 1, 0, 0, 1, 1},
    };
    cedarmac_ibss_status_t status;
    assert(call(IDF_IBSS_STATUS, .out = &status) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    assert(call(IDF_IBSS_START, .input = &cfg) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    assert(call(IDF_SET_11B, .value = 1) == ESP_OK);
    assert(call(IDF_IBSS_START, .input = &cfg) == ESP_ERR_NOT_SUPPORTED);
    assert(call(IDF_SET_11B, .value = 0) == ESP_OK);
    cfg.channel = 12;
    assert(call(IDF_IBSS_START, .input = &cfg) == ESP_ERR_INVALID_ARG);
    cfg.channel = 6;
    wifi_config_t c = {0};
    memcpy(c.sta.ssid, "test", 4);
    idf_profile_t p;
    assert(idf_profile_prepare(WIFI_IF_STA, &c, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
#ifdef CONFIG_CEDARMAC_WDS
    cedarmac_wds_config_t bridge = {
        .clients = {{2, 4, 6, 0, 0, 1}}, .count = 1, .receive = wired_receive,
    };
    assert(call(IDF_WDS_CONFIG, .input = &bridge) == ESP_OK);
    assert(call(IDF_IBSS_START, .input = &cfg) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_WDS_CONFIG) == ESP_OK);
#endif
    uint8_t original = idf.home;
    start_error = ESP_ERR_NO_MEM;
    assert(call(IDF_IBSS_START, .input = &cfg) == start_error);
    assert(!idf.started && !idf.ibss && idf.current == original && idf.home == original);
    start_error = ESP_OK;
    unsigned joined = events[WIFI_EVENT_STA_CONNECTED];
    unsigned started = events[WIFI_EVENT_STA_START];
    assert(call(IDF_IBSS_START, .input = &cfg) == ESP_OK && idf.started);
    assert(events[WIFI_EVENT_STA_START] == started + 1 && idf.current == 6);
    cfg.channel = 1;
    cfg.ssid[0] = 0;
    assert(call(IDF_IBSS_STATUS, .out = &status) == ESP_OK && !status.active);
    assert(status.channel == 6 && idf.ibss->config.ssid[0] == 'n');
    assert(call(IDF_IBSS_START, .input = &cfg) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_DEINIT) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_START) == ESP_ERR_WIFI_STATE && call(IDF_CONNECT) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SCAN) == ESP_ERR_WIFI_STATE && call(IDF_ROC) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_CHANNEL, .value = 1) == ESP_ERR_WIFI_STATE && idf.home == 6);
    clock_us += IBSS_SURVEY_US;
    ibss_tick(idf.ibss, clock_us, 0);
    clock_us += 1234;
    assert(call(IDF_IBSS_STATUS, .out = &status) == ESP_OK && status.active && status.created);
    int64_t tsf;
    assert(call(IDF_GET_TSF, .out = &tsf) == ESP_OK && tsf == 1234);
    assert(events[WIFI_EVENT_STA_CONNECTED] == joined && !idf.connected && !idf.connecting);
    assert(call(IDF_STOP) == ESP_OK && !idf.ibss && idf.home == original);
    assert(call(IDF_IBSS_STATUS, .out = &status) == ESP_ERR_WIFI_STATE);
    assert(!strcmp(idf.profiles[0].ssid, "test"));
    assert(call(IDF_START) == ESP_OK && !idf.ibss && idf.current == original);
    assert(call(IDF_IBSS_START, .input = &cfg) == ESP_ERR_WIFI_NOT_STOPPED);
    assert(call(IDF_CONNECT) == ESP_OK && idf.connecting);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    puts("PASS  IBSS startup rollback, channel ownership, clock queries and return to normal STA");
}
#endif

#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
static void scan_profile(const wifi_config_t *cfg)
{
    idf_profile_t p;
    assert(idf_profile_prepare(WIFI_IF_STA, cfg, &p) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .input = &p, .profile_generation = idf_profile_generation()) == ESP_OK);
    idf_profile_clear(&p);
}

static void start_visit(unsigned primary, bool active)
{
    wifi_scan_config_t plan = {.channel = primary, .scan_time = {.active.max = 25, .passive = 25},
        .ssid = active ? (uint8_t *)"test" : NULL,
        .scan_type = active ? WIFI_SCAN_TYPE_ACTIVE : WIFI_SCAN_TYPE_PASSIVE};
    assert(call(IDF_SCAN, .input = &plan) == ESP_OK);
    idf_scan_tick(clock_us / 1000);
    assert(idf.scanning && channel == primary);
}

static void finish_visit(void)
{
    clock_us += 25000;
    idf_scan_tick(clock_us / 1000);
    assert(!idf.scanning && channel == idf.home);
}

static void observed(const uint8_t *peer, int8_t rssi, bool probe, bool secured, const char *name)
{
    uint8_t f[128] = {[32] = 100, [34] = secured ? 0x11 : 1};
    f[0] = probe ? FC_PROBE_RESP : FC_BEACON;
    if (probe) {
        memcpy(f + RA, idf.mac[0], 6);
    } else {
        memset(f + RA, 255, 6);
    }
    memcpy(f + TA, peer, 6);
    memcpy(f + ADDR3, peer, 6);
    size_t len = strlen(name);
    f[37] = len;
    memcpy(f + 38, name, len);
    memcpy(f + 38 + len, (uint8_t[]){1, 2, 0x82, 12, 3, 1, channel}, 7);
    len += 45;
    if (secured) {
        const uint8_t rsn[] = {48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
        memcpy(f + len, rsn, sizeof(rsn));
        len += sizeof(rsn);
    }
    assert(!idf_receive(&sta, f, len, rssi));
    memset(f, 0, sizeof(f));
}

static esp_err_t connect_seen(const uint8_t *peer, int age_ms)
{
    return call(IDF_CONNECT, .input = peer, .value = age_ms);
}

static void frame_limits(void)
{
    uint8_t f[IDF_SCAN_FRAME_MAX + 1] = {FC_BEACON, [32] = 100, [34] = 1};
    memset(f + RA, 255, 6);
    memcpy(f + TA, bssid, 6);
    memcpy(f + ADDR3, bssid, 6);
    const uint8_t tags[] = {0, 4, 't', 'e', 's', 't', 1, 2, 0x82, 12, 3, 1, 6};
    memcpy(f + 36, tags, sizeof(tags));
    const size_t basic = 36 + sizeof(tags);
    start_visit(6, false);
    assert(!idf_receive(&sta, f, basic - 3, -41)); // lacks a primary channel
    finish_visit();
    assert(connect_seen(bssid, 500) == ESP_ERR_NOT_FOUND);
    start_visit(6, false);
    clock_us += 25000;
    assert(!idf_receive(&sta, f, basic, -45)); // no longer in the dwell
    finish_visit();
    assert(connect_seen(bssid, 500) == ESP_ERR_NOT_FOUND);
    for (size_t limit = IDF_SCAN_FRAME_MAX; limit <= sizeof(f); ++limit) {
        for (size_t i = basic; i < limit;) {
            size_t bytes = limit - i > 257 ? 257 : limit - i;
            f[i] = 200;
            f[i + 1] = bytes - 2;
            i += bytes;
        }
        start_visit(6, false);
        assert(!idf_receive(&sta, f, limit, -42));
        finish_visit();
        wifi_ap_record_t r;
        assert(call(IDF_RECORDS, .out = &r) == ESP_OK);
        if (limit <= IDF_SCAN_FRAME_MAX) {
            assert(connect_seen(bssid, 100) == ESP_OK && call(IDF_DISCONNECT) == ESP_OK);
        } else {
            assert(connect_seen(bssid, 100) == ESP_ERR_NOT_FOUND);
        }
    }
    puts("PASS  Direct joins need a primary, an in-dwell sample and a complete bounded announcement");
}

static void scan_connect(void)
{
    clock_us = 2000000;
    const uint8_t other[] = {2,9,4,5,6,7}, third[] = {2,9,4,5,6,8};
    assert(call(IDF_INIT) == ESP_OK && call(IDF_START) == ESP_OK);
    wifi_config_t open = {.sta = {.ssid = "test", .scan_method = WIFI_ALL_CHANNEL_SCAN}};
    wifi_config_t secure = open;
    memset(secure.sta.password, 'a', sizeof(secure.sta.password));
    secure.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    scan_profile(&open);
    assert(connect_seen(bssid, 0) == ESP_ERR_INVALID_ARG);
    assert(connect_seen(bssid, 30001) == ESP_ERR_INVALID_ARG);
    assert(connect_seen((const uint8_t[6]){1}, 10) == ESP_ERR_INVALID_ARG);
    assert(connect_seen(bssid, 1) == ESP_ERR_NOT_FOUND);
    start_visit(6, false);
    assert(!beacon(-39));
    assert(connect_seen(bssid, 1000) == ESP_ERR_WIFI_STATE);
    finish_visit();
    wifi_ap_record_t record;
    assert(call(IDF_RECORDS, .out = &record) == ESP_OK && record.rssi == -39);
    memset(&record, 0, sizeof(record));
    assert(connect_seen(other, 1000) == ESP_ERR_NOT_FOUND);
    assert(connect_seen(bssid, 24) == ESP_ERR_NOT_FOUND);
    unsigned before = probes, done = events[WIFI_EVENT_SCAN_DONE];
    failed_channel = 6;
    assert(connect_seen(bssid, 25) == ESP_ERR_TIMEOUT && !idf.connecting && idf.current == 1);
    failed_channel = 0;
    assert(connect_seen(bssid, 25) == ESP_OK && idf.connecting && !idf.scanning);
    assert(channel == 6 && sta.phase == STA_AUTHENTICATING && !memcmp(sta.bssid, bssid, 6));
    assert(sta_tick(&sta, clock_us / 1000) == STA_SEND_REQUEST);
    uint8_t tx[STA_MAX_TX];
    assert(sta_request(&sta, tx) > HEADER && tx[0] == FC_AUTH);
    assert(probes == before && events[WIFI_EVENT_SCAN_DONE] == done);
    assert(connect_seen(bssid, 2000) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_DISCONNECT) == ESP_OK && connect_seen(bssid, 2000) == ESP_ERR_NOT_FOUND);
    puts("PASS  Selected BSSID starts authentication without another dwell, probe or scan event");

    start_visit(6, true);
    observed(bssid, -48, true, true, "test");
    observed(bssid, -30, false, true, ""); // hidden beacon keeps the named response
    finish_visit();
    uint16_t count = 1;
    assert(call(IDF_RECORDS, .out = &record, .extra = &count) == ESP_OK && count == 1);
    assert(record.authmode == WIFI_AUTH_WPA2_PSK);
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND); // open profile
    wifi_config_t bad = secure;
    bad.sta.ssid[0] = 'x';
    scan_profile(&bad);
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    bad = secure;
    bad.sta.bssid_set = true;
    memcpy(bad.sta.bssid, other, 6);
    scan_profile(&bad);
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    bad = secure;
    bad.sta.threshold.rssi = -47;
    scan_profile(&bad);
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    bad = secure;
    bad.sta.pmf_cfg.required = true;
    scan_profile(&bad);
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    bad = secure;
    bad.sta.password[12] = 0;
    bad.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
    scan_profile(&bad);
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    scan_profile(&secure);
    assert(connect_seen(bssid, 1000) == ESP_OK && sta.security && sta.joined_by_probe);
    assert(sta.directed_result && sta.scan_mode == STA_SCAN_ACTIVE && sta.phase == STA_AUTHENTICATING);
    assert(sta_tick(&sta, clock_us / 1000) == STA_SEND_REQUEST && probes == before + 1);
    assert(call(IDF_DISCONNECT) == ESP_OK);
    start_visit(6, false);
    assert(!beacon(-34));
    finish_visit();
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    puts("PASS  Hidden WPA2 result survives bulk fetch and enforces SSID, pin, RSSI, PMF and WPA3");

    scan_profile(&open);
    start_visit(6, false);
    observed(bssid, -50, false, false, "test");
    observed(other, -20, false, false, "test");
    observed(third, -35, false, false, "test");
    finish_visit();
    assert(CONFIG_CEDARMAC_SCAN_CACHE_ENTRIES == 2 && connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    assert(connect_seen(third, 1000) == ESP_OK && call(IDF_DISCONNECT) == ESP_OK);
    start_visit(6, true);
    observed(bssid, -50, true, false, "test");
    observed(bssid, -70, true, false, "moved");
    finish_visit();
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    start_visit(6, false);
    observed(bssid, -30, false, false, "test");
    observed(bssid, -40, false, true, "test");
    finish_visit();
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    start_visit(6, false);
    observed(bssid, -30, false, false, "test");
    observed(bssid, -65, false, false, "test");
    finish_visit();
    bad = open;
    bad.sta.threshold.rssi = -55;
    scan_profile(&bad);
    assert(connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND); // latest RSSI
    puts("PASS  Bounded scan cache evicts weaker APs and handles conflicting newer announcements");

    scan_profile(&open);
    assert(call(IDF_CLEAR) == ESP_OK && connect_seen(bssid, 1000) == ESP_ERR_NOT_FOUND);
    frame_limits();
    start_visit(6, false);
    assert(!beacon(-40) && call(IDF_CANCEL) == ESP_OK);
    assert(connect_seen(bssid, 500) == ESP_ERR_NOT_FOUND);
    start_visit(13, false); // receive-only under the world profile
    observed(bssid, -40, false, false, "test");
    finish_visit();
    assert(connect_seen(bssid, 500) == ESP_ERR_NOT_FOUND);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "DE") == ESP_OK);
    assert(connect_seen(bssid, 500) == ESP_ERR_NOT_FOUND);
    start_visit(6, false);
    assert(!beacon(-40));
    finish_visit();
    clock_us += 30000000;
    assert(connect_seen(bssid, 30000) == ESP_ERR_NOT_FOUND);
    assert(!idf_join_tick(&sta, clock_us / 1000));
    start_visit(6, false);
    assert(!beacon(-40));
    finish_visit();
    assert(call(IDF_STOP) == ESP_OK && call(IDF_START) == ESP_OK);
    assert(connect_seen(bssid, 500) == ESP_ERR_NOT_FOUND);
    assert(call(IDF_CONNECT) == ESP_OK && sta_tick(&sta, clock_us / 1000) == STA_TUNE);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    puts("PASS  Clear, cancel, country limits, expiry, stop and explicit ordinary scan fallback");
}
#endif

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static bool fail_profile_alloc;
static unsigned cleared_profiles;

void *__real_calloc(size_t count, size_t size);
void *__wrap_calloc(size_t count, size_t size)
{
    if (fail_profile_alloc) {
        assert(count == 1 && size == sizeof(idf_virtual_ap_t));
        return NULL;
    }
    return __real_calloc(count, size);
}

void __real_free(void *ptr);
void __wrap_free(void *ptr)
{
    if (ptr && ptr == idf.virtual_ap) {
        const uint8_t *data = (const uint8_t *)&idf.virtual_ap->profile;
        for (size_t i = 0; i < sizeof(idf_profile_t); ++i) {
            assert(!data[i]);
        }
        ++cleared_profiles;
    }
    __real_free(ptr);
}

#ifdef CONFIG_CEDARMAC_AP_STATS
esp_err_t idf_virtual_peer_stats(const uint8_t mac[6], cedarmac_ap_stats_t *out)
{
    assert(idf_dual_ap() && idf.started && !memcmp(mac, bssid, 6));
    *out = (cedarmac_ap_stats_t){.association = 7, .group_generation = 3};
    return ESP_OK;
}
#endif

esp_err_t idf_virtual_clients(wifi_sta_list_t *list, const uint8_t *disconnect)
{
    assert(idf_dual_ap() && idf.mode == WIFI_MODE_AP && idf.started);
    if (list) {
        list->num = 1;
    }
    return disconnect ? ESP_ERR_NOT_FOUND : ESP_OK;
}

static void virtual_ap_commands(void)
{
    assert(call(IDF_INIT) == ESP_OK);
    unsigned generation = idf_profile_generation();
    idf_profile_t a = {.ssid = "first", .auth = WIFI_AUTH_WPA2_PSK,
                       .config.ap = {.channel = 6, .max_connection = 3, .beacon_interval = 200}};
    idf_profile_t b = {.ssid = "second", .auth = WIFI_AUTH_WPA2_PSK,
                       .pmk = {7}, .config.ap.max_connection = 2};
    idf_command_t set = {.op = IDF_AP_VIRTUAL, .input = &b, .profile_generation = generation};
    assert(idf_dispatch(&set) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    assert(idf_dispatch(&set) == ESP_ERR_WIFI_SSID);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &a, .profile_generation = generation) == ESP_OK);
    assert(call(IDF_AP_VIRTUAL, .input = &a, .profile_generation = generation) == ESP_ERR_WIFI_SSID);
    b.config.ap.channel = 1;
    assert(idf_dispatch(&set) == ESP_ERR_INVALID_ARG);
    b.config.ap.channel = 0;
    b.config.ap.beacon_interval = 100;
    assert(idf_dispatch(&set) == ESP_ERR_INVALID_ARG);
    b.config.ap.beacon_interval = 0;
    b.config.ap.max_connection = 3;
    assert(idf_dispatch(&set) == ESP_ERR_INVALID_ARG && !idf_dual_ap());
    b.config.ap.max_connection = 2;
    fail_profile_alloc = true;
    assert(idf_dispatch(&set) == ESP_ERR_NO_MEM && !idf_dual_ap());
    fail_profile_alloc = false;
    assert(call(IDF_START) == ESP_OK && call(IDF_STOP) == ESP_OK && !idf_dual_ap());
    assert(idf_dispatch(&set) == ESP_OK && idf_dual_ap());
    idf_virtual_ap_t *saved = idf.virtual_ap;
    assert(saved->profile.config.ap.channel == 6 && saved->profile.config.ap.beacon_interval == 200);
    fail_profile_alloc = true;
    b.pmk[0] = 8;
    assert(idf_dispatch(&set) == ESP_OK && idf.virtual_ap == saved && saved->profile.pmk[0] == 8);
    fail_profile_alloc = false;
    b.config.ap.channel = 11;
    b.pmk[0] = 0;
    assert(idf_dispatch(&set) == ESP_ERR_INVALID_ARG && saved->profile.pmk[0] == 8);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &a,
                .profile_generation = generation) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_KEY_SPLIT, .value = 9) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_WIDTH, .role = WIFI_IF_AP, .value = WIFI_BW40) == ESP_ERR_NOT_SUPPORTED);
    wifi_sta_list_t list;
    for (int cycle = 0; cycle < 2; ++cycle) {
        assert(call(IDF_START) == ESP_OK && idf.home == 6 && idf_dual_ap());
        assert(idf.virtual_ap == saved);
        saved->tsf_origin = clock_us;
        clock_us += 51200;
        int64_t tsf;
        assert(call(IDF_GET_TSF, .role = WIFI_IF_AP, .out = &tsf) == ESP_OK && tsf == 51200);
        assert(call(IDF_AP_VIRTUAL) == ESP_ERR_WIFI_NOT_STOPPED);
        assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_ERR_WIFI_MODE);
        assert(call(IDF_AP_SWITCH, .value = 1) == ESP_ERR_NOT_SUPPORTED);
        assert(call(IDF_VIRTUAL_CLIENTS, .out = &list) == ESP_OK && list.num == 1);
#ifdef CONFIG_CEDARMAC_AP_STATS
        cedarmac_ap_stats_t stats;
        assert(call(IDF_VIRTUAL_PEER_STATS, .input = bssid, .out = &stats) == ESP_OK);
        assert(stats.association == 7 && stats.group_generation == 3);
#endif
        assert(call(IDF_VIRTUAL_DEAUTH, .input = bssid) == ESP_ERR_NOT_FOUND);
        assert(call(IDF_VIRTUAL_DEAUTH) == ESP_OK);
        assert(call(IDF_STOP) == ESP_OK);
    }
    assert(call(IDF_AP_VIRTUAL) == ESP_OK && !idf_dual_ap() && cleared_profiles == 1);
    assert(call(IDF_AP_VIRTUAL) == ESP_OK && cleared_profiles == 1);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    assert(call(IDF_START) == ESP_OK && call(IDF_VIRTUAL_CLIENTS, .out = &list) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    b.config.ap.channel = 6;
    assert(idf_dispatch(&set) == ESP_OK && call(IDF_RESTORE) == ESP_OK && !idf_dual_ap());
    assert(idf_dispatch(&set) == ESP_ERR_WIFI_STATE && cleared_profiles == 2);
    set.profile_generation = idf_profile_generation();
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP, .input = &a, .profile_generation = set.profile_generation) == ESP_OK);
    assert(idf_dispatch(&set) == ESP_OK && idf_dual_ap());
    assert(call(IDF_DEINIT) == ESP_OK && !idf_dual_ap() && cleared_profiles == 3);
    puts("PASS  Virtual AP allocates on demand, reuses its profile and clears credentials before release");
    puts("PASS  Virtual AP profile, channel, capacity, client commands, restart, removal and station exclusion");
}
#endif

int main(void)
{
    lifecycle();
    switch_roles();
    channel_history();
#ifdef CONFIG_CEDARMAC_IDF_AP_START_EVENTS
    ap_start_events();
#endif
    protection();
    reset_during_config();
    scanning();
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    multi_scan();
#endif
    connection();
    mixed_record();
    vendor_lifetime();
    transition_list();
    country();
    raw_frames();
    visits();
    peer_visits();
    connect_with_peers();
#ifdef CONFIG_CEDARMAC_WDS
    wds_commands();
#endif
#ifdef CONFIG_CEDARMAC_AP_WDS
    ap_wds_commands();
#endif
#ifdef CONFIG_CEDARMAC_IBSS
    ibss_commands();
#endif
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    key_allocations();
#endif
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    virtual_ap_commands();
#endif
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    scan_connect();
#endif
#ifdef CONFIG_CEDARMAC_NVS
    extern void idf_nvs_test(void);
    idf_nvs_test();
#endif
#ifdef CONFIG_CEDARMAC_BT_COEX
    extern void idf_coex_test(void);
    idf_coex_test();
#endif
}
