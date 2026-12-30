// SPDX-License-Identifier: MIT
// The radio task owns the command state. Callers can read the profile generation.
#include "idf_driver.h"
#ifdef CONFIG_CEDARMAC_BT_COEX
#include "idf_coex.h"
#endif
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
#include "smartconfig.h"
#endif
#include "idf_nvs.h"
#ifndef CONFIG_CEDARMAC_STA_ONLY
#include "ap_auth.h"
#endif
#ifdef CONFIG_CEDARMAC_WDS
#include "wds.h"
#endif
#include "dot11.h"
#include "join.h"
#include "radio_phy.h"
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

idf_runtime_t idf;

// Password processing runs on the calling task, outside the API mutex.
// A reset or deinit must invalidate outstanding work, even when a new
// worker reuses the previous task handle.
static atomic_uint profile_generation;
// Like the event loop, this application setting survives driver restarts.
static uint32_t event_mask = WIFI_EVENT_MASK_AP_PROBEREQRECVED;

unsigned idf_profile_generation(void)
{
    return atomic_load(&profile_generation);
}

static struct {
    wifi_ap_record_t ap;
    uint16_t aid;
    wifi_phy_mode_t phy;
    cedarmac_ft_status_t ft;
    int64_t timestamp, received_us, dwell_limit;
    bool synchronized;
    int threshold;
    bool threshold_pending;
} association;

// Only validated beacons from the current station link enter this filter.
// Other roles and temporary channels need the full receive range.
enum { CS_DEFAULT = -99, CS_CEILING = -65, CS_MARGIN = 15, CS_PERIOD_US = 1000000 };
static struct {
    int average_q8;
    int8_t applied;
    int64_t next_us, last_us;
} carrier;

void idf_carrier_reset(void)
{
    if (carrier.applied && carrier.applied != CS_DEFAULT) {
        radio_phy_sense(CS_DEFAULT);
    }
    memset(&carrier, 0, sizeof(carrier));
}

static void carrier_beacon(int8_t rssi, int64_t now)
{
    if (!idf.dynamic_cs || idf.current != idf.home || idf.roaming ||
        idf_visit_busy() || rssi == INT8_MIN || rssi > 0) {
        return;
    }
    // Retain fractional dB so a run of weak samples can lower a high
    // threshold even when each individual change is less than one dB.
    int sample = rssi * 256;
    carrier.average_q8 = carrier.applied ? (4 * carrier.average_q8 + sample) / 5 : sample;
    carrier.last_us = now;
    if (now < carrier.next_us) {
        return;
    }
    carrier.next_us = now + CS_PERIOD_US;
    int dbm = (carrier.average_q8 - 128) / 256 - CS_MARGIN;
    if (dbm < CS_DEFAULT) {
        dbm = CS_DEFAULT;
    } else if (dbm > CS_CEILING) {
        dbm = CS_CEILING;
    }
    radio_phy_sense(dbm);
    carrier.applied = dbm;
}

static struct {
    idf_scan_t records;
    station_t receiver;
    void *waiter;
    uint16_t remaining;
    int64_t deadline, dwell_limit, fresh_until;
    uint8_t id;
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    uint8_t pending;
#endif
} survey;

enum { LEGACY = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G, HT = LEGACY | WIFI_PROTOCOL_11N };

static bool available(wifi_interface_t role)
{
    return role == WIFI_IF_STA ? idf_station() : role == WIFI_IF_AP && idf_ap();
}

static bool channel_reserved(void)
{
    return idf.transmitting || idf_visit_busy() || idf_now_busy();
}

// A scan or temporary visit changes the tuned channel without changing
// the home channel. Only report successful changes of the latter.
static void announce_home(uint8_t home, wifi_second_chan_t second)
{
    // ESP-IDF keeps the previous event's channel pair for the whole boot,
    // even across restore and deinit. Live radio settings still reset.
    static uint8_t previous;
    static wifi_second_chan_t previous_second;
    if (!idf.started || (previous == home && previous_second == second)) {
        return;
    }
    wifi_event_home_channel_change_t event = {
        .old_chan = previous, .old_snd = previous_second,
        .new_chan = home, .new_snd = second,
    };
    previous = home;
    previous_second = second;
    idf_event(WIFI_EVENT_HOME_CHANNEL_CHANGE, &event, sizeof(event));
}

static wifi_second_chan_t ap_second(void)
{
    return idf.ap_secondary == 1 ? WIFI_SECOND_CHAN_ABOVE :
           idf.ap_secondary == 3 ? WIFI_SECOND_CHAN_BELOW : WIFI_SECOND_CHAN_NONE;
}

// Return the configured preference. The active secondary channel can
// differ after association, a coexistence request or a live mode change.
wifi_bandwidth_t idf_bandwidth(wifi_interface_t role)
{
    if (idf.requested_width[role]) {
        return idf.requested_width[role];
    }
#ifdef CONFIG_CEDARMAC_IDF_PREFER_HT40
    if (idf.mode != WIFI_MODE_APSTA && (idf.protocol[role] & WIFI_PROTOCOL_11N) &&
        (idf.channels & (idf.channels >> 4)) && idf_country_ht40(&idf.country)) {
#ifdef CONFIG_CEDARMAC_HT40
        if (role == WIFI_IF_STA) {
            return WIFI_BW40;
        }
#endif
#if defined(CONFIG_CEDARMAC_AP_HT40) && !defined(CONFIG_CEDARMAC_STA_ONLY)
        if (role == WIFI_IF_AP && !idf_dual_ap()) {
            uint8_t primary = idf.profiles[role].config.ap.channel;
            if (!primary || ht_secondary(primary, idf.channels)) {
                return WIFI_BW40;
            }
        }
#endif
    }
#endif
    return WIFI_BW20;
}

static esp_err_t apply_country(const wifi_country_t *local, bool save)
{
    wifi_country_t c = idf_country_effective(local, idf.connected ? &association.ap.country : NULL);
    uint16_t channels = idf_country_channels(&c);
    bool move = !sta_in_channels(channels, idf.home);
    if (idf.started) {
        if (move && (idf.connected || idf_ap() || channel_reserved())) {
            return ESP_ERR_WIFI_STATE;
        }
        wifi_second_chan_t second = idf.connected ? association.ap.second : ap_second();
        if (second != WIFI_SECOND_CHAN_NONE) {
            int other = idf.home + (second == WIFI_SECOND_CHAN_ABOVE ? 4 : -4);
            if (!sta_in_channels(channels, other) || !idf_country_ht40(&c)) {
                return ESP_ERR_WIFI_STATE;
            }
        }
        esp_err_t err = idf_radio_country(&c);
        if (err != ESP_OK) {
            return err;
        }
        if (move) {
            err = idf_radio_tune(c.schan);
            if (err != ESP_OK) {
                idf_radio_country(&idf.country);
                return err;
            }
        }
    }
    // Persist the application's local policy, never the intersection with
    // a connected AP's Country IE. Leave the old policy live on NVS errors.
    if (save && idf_nvs_write(&(idf_command_t){.op = IDF_SET_COUNTRY, .input = local}) != ESP_OK) {
        if (idf.started) {
            idf_radio_country(&idf.country);
            if (move) {
                idf_radio_tune(idf.home);
            }
        }
        return ESP_ERR_WIFI_NVS;
    }
    if (move) {
        idf.current = idf.home = c.schan;
        announce_home(idf.home, WIFI_SECOND_CHAN_NONE);
    }
    idf.configured = *local;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    if (idf.channels != channels || memcmp(idf.country.cc, c.cc, 2) || idf.country.policy != c.policy) {
        idf_scan_forget(&survey.records);
    }
#endif
    idf.country = c;
    idf.channels = channels;
    idf.probe_channels = c.policy == WIFI_COUNTRY_POLICY_AUTO ? channels & STA_DEFAULT_CHANNELS : channels;
#ifndef CONFIG_CEDARMAC_STA_ONLY
    if (idf.started && idf_ap()) {
        idf_ap_country();
    }
#endif
    return ESP_OK;
}

static esp_err_t set_country(const idf_command_t *cmd)
{
    wifi_country_t c;
    bool valid = cmd->op == IDF_SET_COUNTRY_CODE ? idf_country_code(cmd->input, cmd->value, &c) :
                                                  idf_country_config(cmd->input, &c);
    if (!valid) {
        return ESP_ERR_INVALID_ARG;
    }
    if (idf.connecting || idf.scanning || idf.roaming || idf.ap_target ||
        (idf.started && channel_reserved())) {
        return ESP_ERR_WIFI_STATE;
    }
    return apply_country(&c, true);
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static void clear_virtual_ap(void)
{
    if (idf.virtual_ap) {
        idf_profile_clear(&idf.virtual_ap->profile);
        free(idf.virtual_ap);
        idf.virtual_ap = NULL;
    }
}
#endif

static void clear(void)
{
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    idf_recorder_clear();
#endif
    atomic_fetch_add(&profile_generation, 1);
    idf_profile_clear(&idf.profiles[0]);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    clear_virtual_ap();
#endif
#ifndef CONFIG_CEDARMAC_STA_ONLY
    ap_ft_local_clear(&idf.ft_local);
    idf_profile_clear(&idf.profiles[1]);
#endif
    idf_vendor_clear();
    idf_scan_clear(&survey.records);
    memset(&survey, 0, sizeof(survey));
    memset(&association, 0, sizeof(association));
    memset(&idf, 0, sizeof(idf));
}

static esp_err_t reset(bool restore)
{
    uint8_t mac[2][6];
    for (unsigned i = 0; i < 2; ++i) {
        esp_err_t err = idf_read_mac(i, mac[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    wifi_country_t initial;
    if (!idf_country_code("01", true, &initial)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#ifdef CONFIG_CEDARMAC_NVS
    if (restore && idf.nvs_enabled && idf_nvs_erase() != ESP_OK) {
        return ESP_ERR_WIFI_NVS;
    }
#else
    (void)restore;
#endif
    clear();
    memcpy(idf.mac, mac, sizeof(mac));
    idf.mode = idf_default_mode();
    idf.event_mask = event_mask;
    idf.home = idf.current = 1;
    apply_country(&initial, false);
    idf.inactive[WIFI_IF_STA] = 6;
    idf.inactive[WIFI_IF_AP] = 300;
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    idf.ps = WIFI_PS_MIN_MODEM;
#endif
    for (unsigned i = 0; i < 2; ++i) {
#ifdef CONFIG_CEDARMAC_HT
        idf.protocol[i] = HT;
#else
        idf.protocol[i] = LEGACY;
#endif
        idf.tx_rate[i] = WIFI_PHY_RATE_MAX;
    }
    return idf_scan_defaults(NULL, &idf.times);
}

static void end_scan(esp_err_t result)
{
    if (!idf.scanning) {
        return;
    }
    if (idf.current != idf.home) {
        esp_err_t err = idf_radio_tune(idf.home);
        if (err == ESP_OK) {
            idf.current = idf.home;
        } else {
            result = err;
        }
    }
    idf.scanning = false;
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    survey.pending = 0;
#endif
    survey.fresh_until = idf_clock_us() + 30000000;
    memset(&survey.receiver, 0, sizeof(survey.receiver));
    if (result != ESP_OK || !survey.records.count) {
        idf_scan_clear(&survey.records);
    }
    // Successful blocking scans also produce an event on ESP-IDF 6.1.1.
    // A cancelled blocking scan reports its error directly to its caller.
    if (!survey.waiter || result == ESP_OK) {
        wifi_event_sta_scan_done_t done = {
            .status = result != ESP_OK, .number = survey.records.count, .scan_id = survey.id,
        };
        idf_event(WIFI_EVENT_SCAN_DONE, &done, sizeof(done));
    }
    if (survey.waiter) {
        idf_scan_signal(survey.waiter, result);
        survey.waiter = NULL;
    }
}

static esp_err_t begin_scan(const idf_command_t *cmd)
{
    const wifi_scan_config_t *input = cmd->input;
    if (idf.connecting || idf.roaming || idf.transmitting || idf_visit_busy()) {
        return ESP_ERR_WIFI_STATE;
    }
    idf_scan_plan_t plan;
    esp_err_t err = idf_scan_plan(&idf.times, input, &plan);
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    if (err == ESP_OK && cmd->extra) {
        if (input && input->ssid) {
            return ESP_ERR_INVALID_ARG;
        }
        err = idf_scan_targets(&plan, cmd->extra, cmd->value);
    }
#endif
    if (err != ESP_OK) {
        return err;
    }
    if (!input || (!input->channel && !input->channel_bitmap.ghz_2_channels)) {
        plan.channels = idf.channels;
    } else if (plan.channels & ~idf.channels) {
        // Keep explicit receive-only surveys of 12/13 in the default
        // world profile. Neither a probe nor a connection is authorized.
        if (memcmp(idf.country.cc, "01", 2) || idf.country.policy != WIFI_COUNTRY_POLICY_AUTO ||
            idf.channels != STA_DEFAULT_CHANNELS) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    // Do not leave an active BSS to search other channels.
    if ((idf.connected || idf_ap() || idf_now_busy()) && plan.channels != (1u << idf.home)) {
        return ESP_ERR_WIFI_STATE;
    }
    // Validate and allocate first. Invalid requests and allocation failures
    // must not interrupt an existing scan or invalidate its caller's waiter.
    idf_scan_t next = {0};
    err = idf_scan_begin(&next, &plan);
    if (err != ESP_OK) {
        return err;
    }
    end_scan(ESP_ERR_WIFI_STATE);
    idf_scan_clear(&survey.records);
    survey.records = next;
    ++survey.id;
    survey.waiter = cmd->out;
    survey.remaining = plan.channels;
    survey.deadline = survey.dwell_limit = 0;
    idf.scanning = true;
    return ESP_OK;
}

// A nonzero active minimum shortens a quiet visit. Any valid AP
// announcement extends the visit to its original maximum, even when
// the AP does not meet the caller's SSID, BSSID or RSSI filter.
static int64_t dwell(const wifi_scan_time_t *t, int64_t now, bool active, int64_t *limit)
{
    *limit = now + (active ? t->active.max : t->passive);
    return active && t->active.min ? now + t->active.min : *limit;
}

void idf_join_dwell(station_t *sta, int64_t now, bool active)
{
    sta->deadline_ms = dwell(&idf.times.scan_time, now, active, &association.dwell_limit);
}

unsigned idf_scan_wait(int64_t now)
{
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
    if (sc_listening()) {
        return sc_wait(now);
    }
#endif
    if (!idf.scanning) {
        return UINT_MAX;
    }
    int64_t left = survey.deadline - now;
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    if (survey.pending && left > 1) {
        return 1;
    }
#endif
    return left > 0 ? (unsigned)left : 0;
}

#ifdef CONFIG_CEDARMAC_MULTI_SCAN
// There is one control DMA slot. Its completion wakes the radio task to
// queue the next name. A busy slot never restarts the channel dwell.
static void scan_next_probe(int64_t now)
{
    if (now >= survey.dwell_limit) {
        end_scan(ESP_ERR_WIFI_STATE);
        return;
    }
    if (now >= survey.deadline) {
        survey.deadline = survey.dwell_limit;
    }
    unsigned bit = __builtin_ctz(survey.pending);
    const char *name = bit ? survey.records.plan.names[bit - 1] : "";
    station_t *s = &survey.receiver;
    if (join_probe_name(s, s->channel, (const uint8_t *)name, strlen(name))) {
        survey.pending &= ~(1u << bit);
        s->probe_sent = true;
    }
}
#endif

void idf_scan_tick(int64_t now)
{
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
    sc_tick(now, idf.connected ? association.ap.bssid : NULL);
    if (sc_listening()) {
        return;
    }
#endif
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    if (idf.scanning && survey.pending) {
        scan_next_probe(now);
        return;
    }
#endif
    if (!idf.scanning || now < survey.deadline) {
        return;
    }
    if (!survey.remaining) {
        end_scan(ESP_OK);
        return;
    }
    unsigned channel = __builtin_ctz(survey.remaining);
    survey.remaining &= ~(1u << channel);
    if (channel != idf.current) {
        esp_err_t err = idf_radio_tune(channel);
        if (err != ESP_OK) {
            end_scan(err);
            return;
        }
        idf.current = channel;
    }
    const idf_scan_plan_t *p = &survey.records.plan;
    bool active = p->active && sta_in_channels(idf.probe_channels, channel);
    survey.deadline = dwell(&p->time, now, active, &survey.dwell_limit);
    station_t *s = &survey.receiver;
    memset(s, 0, sizeof(*s));
    memcpy(s->mac, idf.mac[WIFI_IF_STA], 6);
    s->channel = s->next_channel = channel;
    s->channels = idf.channels;
    s->probe_channels = idf.probe_channels;
    if (active) {
        s->phase = STA_SCANNING;
        s->scan_mode = p->ssid[0] ? STA_SCAN_DIRECTED : STA_SCAN_ACTIVE;
        s->ssid_len = strlen((const char *)p->ssid);
        memcpy(s->ssid, p->ssid, s->ssid_len);
        s->ht_enabled = idf.protocol[WIFI_IF_STA] & WIFI_PROTOCOL_11N;
        s->deadline_ms = survey.deadline;
        s->submit = idf_probe;
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
        if (p->count) {
            survey.pending = p->probes;
            scan_next_probe(now);
            return;
        }
#endif
        if (!sta_probe(s, now)) {
            end_scan(ESP_ERR_WIFI_STATE);
        }
    }
}

static void signal_strength(int8_t rssi)
{
    association.ap.rssi = rssi;
    if (association.threshold_pending && rssi < association.threshold) {
        association.threshold_pending = false;
        wifi_event_bss_rssi_low_t report = {.rssi = rssi};
        idf_event(WIFI_EVENT_STA_BSS_RSSI_LOW, &report, sizeof(report));
    }
}

bool idf_receive(station_t *sta, const uint8_t *f, size_t n, int8_t rssi)
{
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
    if (sc_listening()) {
        return false;
    }
#endif
    if (n < 2) {
        return false;
    }
    bool announcement = f[0] == FC_BEACON || f[0] == FC_PROBE_RESP;
    if (idf.scanning && announcement) {
        wifi_ap_record_t r;
        bool current = true;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
        int64_t received = idf_clock_us();
        current = received / 1000 < survey.deadline &&
                  (f[0] != FC_PROBE_RESP || survey.receiver.probe_sent);
#elif defined(CONFIG_CEDARMAC_MULTI_SCAN)
        if (survey.records.plan.count) {
            current = idf_clock_us() / 1000 < survey.deadline &&
                      (f[0] != FC_PROBE_RESP || survey.receiver.probe_sent);
        }
#endif
        if (current && idf_scan_record(&survey.receiver, f, n, rssi, &r)) {
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
            if (f[0] == FC_PROBE_RESP && (survey.pending & idf_scan_probe_bit(&survey.records.plan, r.ssid))) {
                return idf.connected;
            }
#endif
            survey.deadline = survey.dwell_limit;
            idf_scan_add(&survey.records, &r);
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
            idf_scan_remember(&survey.records, &r, f, n, received);
#endif
        }
    }
    if (idf.connected) {
        if (idf.current == idf.home && n >= TA + 6 && same(f + TA, sta->bssid)) {
            signal_strength(rssi);
        }
        return true;
    }
    if (!idf.connecting) {
        return false;
    }
    if (sta->phase == STA_SCANNING && announcement) {
        const wifi_sta_config_t *c = &idf.profiles[WIFI_IF_STA].config.sta;
        wifi_ap_record_t r;
        bool valid = idf_scan_record(sta, f, n, rssi, &r);
        if (valid && sta->deadline_ms < association.dwell_limit) {
            sta->deadline_ms = association.dwell_limit;
        }
        if (n < TA + 6 || (c->bssid_set && !same(f + TA, c->bssid)) ||
            (c->threshold.rssi && rssi < c->threshold.rssi)) {
            return false;
        }
        bool selecting = !sta->strongest ||
                         (sta->candidates.confirming && same(f + TA, sta->candidates.list[0].bssid));
        if (selecting && valid && !memcmp(r.ssid, sta->ssid, sta->ssid_len) && !r.ssid[sta->ssid_len]) {
            association.ap = r;
        }
    }
    return true;
}

void idf_neighbor_report(const uint8_t *report, size_t len)
{
    if (!idf_event_enabled(WIFI_EVENT_STA_NEIGHBOR_REP)) {
        return;
    }
    wifi_event_neighbor_report_t *event = report && len && len <= STA_MAX_TX ?
        malloc(sizeof(*event) + len) : NULL;
    if (event) {
        event->report_len = len;
        memcpy(event->n_report, report, len);
    }
    idf_event(WIFI_EVENT_STA_NEIGHBOR_REP, event, event ? sizeof(*event) + len : 0);
    free(event);
}

void idf_connected(const station_t *sta)
{
    idf.roaming = false;
    idf.connecting = false;
    idf.connected = true;
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    idf.quality = (cedarmac_link_quality_t){.association = idf.quality.association + 1};
#endif
    idf.home = idf.current = sta->channel;
    association.aid = sta->aid;
    association.ft = sta->fast_transition ? CEDARMAC_FT_HANDOFF :
                     personal_uses_ft(sta->security) ? CEDARMAC_FT_INITIAL : CEDARMAC_FT_NONE;
    association.phy = sta->ht.mcs ? (sta->ht.secondary ? WIFI_PHY_MODE_HT40 : WIFI_PHY_MODE_HT20)
                           : (sta->supported_rates & 0xff00 ? WIFI_PHY_MODE_11G : WIFI_PHY_MODE_11B);
    // The connection event reports the selected suite. On a transition
    // AP, ESP-IDF also narrows the connected AP record after PMF opt-out.
    const idf_profile_t *profile = &idf.profiles[WIFI_IF_STA];
    wifi_auth_mode_t auth = personal_uses_sae(sta->security) ? WIFI_AUTH_WPA3_PSK : profile->auth;
    if (!same(association.ap.bssid, sta->bssid) || association.ap.primary != sta->channel) {
        association.ap.country = (wifi_country_t){0};
        association.ap.authmode = auth;
    } else if (association.ap.authmode == WIFI_AUTH_WPA2_WPA3_PSK &&
               auth == WIFI_AUTH_WPA2_PSK && !profile->config.sta.pmf_cfg.capable) {
        association.ap.authmode = WIFI_AUTH_WPA2_PSK;
    }
    association.ap.primary = sta->channel;
    association.ap.second = sta->ht.secondary == 3 ? WIFI_SECOND_CHAN_BELOW :
                     sta->ht.secondary == 1 ? WIFI_SECOND_CHAN_ABOVE : WIFI_SECOND_CHAN_NONE;
    association.ap.bandwidth = sta->ht.secondary ? WIFI_BW40 : WIFI_BW20;
    memcpy(association.ap.bssid, sta->bssid, 6);
    memcpy(association.ap.ssid, sta->ssid, sta->ssid_len);
    if (apply_country(&idf.configured, false) != ESP_OK) {
        idf_disconnected(WIFI_REASON_CONNECTION_FAIL);
        return;
    }
#ifdef CONFIG_CEDARMAC_BT_COEX
    idf_coex_connected(sta->channel, association.ap.second, sta->beacon_interval_tu,
                       sta->listen_interval, idf_clock_us());
#endif
    announce_home(idf.home, association.ap.second);
    wifi_event_sta_connected_t event = {
        .ssid_len = sta->ssid_len, .channel = sta->channel, .aid = sta->aid,
        .authmode = auth,
    };
    memcpy(event.ssid, sta->ssid, sta->ssid_len);
    memcpy(event.bssid, sta->bssid, 6);
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    idf_recorder_event(CEDARMAC_RECORD_CONNECTED, 0);
#endif
    idf_event(WIFI_EVENT_STA_CONNECTED, &event, sizeof(event));
}

void idf_switched(const station_t *sta)
{
    idf_carrier_reset();
    // A connected scan can only have been visiting the old home channel.
    end_scan(ESP_ERR_WIFI_STATE);
    idf.current = idf.home = association.ap.primary = sta->channel;
    association.ap.second = WIFI_SECOND_CHAN_NONE;
    association.ap.bandwidth = WIFI_BW20;
    if (association.phy == WIFI_PHY_MODE_HT40) {
        association.phy = WIFI_PHY_MODE_HT20;
    }
    association.synchronized = false;
#ifdef CONFIG_CEDARMAC_BT_COEX
    idf_coex_connected(sta->channel, association.ap.second, sta->beacon_interval_tu,
                       sta->listen_interval, idf_clock_us());
#endif
    announce_home(idf.home, WIFI_SECOND_CHAN_NONE);
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
void idf_ap_narrowed(void)
{
    idf.ap_secondary = 0;
    announce_home(idf.home, WIFI_SECOND_CHAN_NONE);
}

void idf_ap_switched(bool tuned)
{
    uint8_t channel = idf.ap_target;
    idf.ap_target = 0;
    if (tuned && channel) {
        idf.current = idf.home = idf.profiles[WIFI_IF_AP].config.ap.channel = channel;
        announce_home(idf.home, WIFI_SECOND_CHAN_NONE);
    }
}

#endif

void idf_beacon(uint64_t timestamp, int8_t rssi)
{
    if (idf.connected && timestamp <= INT64_MAX) {
        association.timestamp = (int64_t)timestamp;
        association.received_us = idf_clock_us();
        association.synchronized = true;
#ifdef CONFIG_CEDARMAC_BT_COEX
        idf_coex_beacon(association.received_us);
#endif
        carrier_beacon(rssi, association.received_us);
    }
}

static int64_t tsf_time(wifi_interface_t role)
{
    // The SoftAP timestamps its beacons with the local timer. For a
    // station estimate the AP clock between successfully received beacons.
    int64_t now = idf_clock_us();
#ifdef CONFIG_CEDARMAC_IBSS
    if (idf.ibss && role == WIFI_IF_STA) {
        uint64_t tsf = ibss_status(idf.ibss, now).tsf_us;
        return tsf <= INT64_MAX ? (int64_t)tsf : 0;
    }
#endif
    if (role == WIFI_IF_AP) {
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
        if (idf_dual_ap()) {
            return now - idf.virtual_ap->tsf_origin;
        }
#endif
        return idf_ap() ? now : 0;
    }
    if (role != WIFI_IF_STA || !idf.connected || !association.synchronized ||
        now < association.received_us) {
        return 0;
    }
    int64_t elapsed = now - association.received_us;
    return association.timestamp <= INT64_MAX - elapsed ? association.timestamp + elapsed : 0;
}

static wifi_event_sta_disconnected_t disconnect_info(unsigned reason)
{
    const idf_profile_t *p = &idf.profiles[WIFI_IF_STA];
    wifi_event_sta_disconnected_t event = {
        .ssid_len = strlen(p->ssid), .rssi = association.ap.rssi,
        .reason = reason <= UINT8_MAX ? reason : WIFI_REASON_UNSPECIFIED,
    };
    memcpy(event.ssid, p->ssid, event.ssid_len);
    memcpy(event.bssid, association.ap.bssid, 6);
    return event;
}

void idf_reassociating(const station_t *sta, const uint8_t *f, size_t len, int8_t rssi)
{
    idf_carrier_reset();
    wifi_event_sta_disconnected_t event = disconnect_info(WIFI_REASON_ROAMING);
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    idf_recorder_event(CEDARMAC_RECORD_DISCONNECTED, event.reason);
    idf_recorder_event(CEDARMAC_RECORD_JOIN, 0);
#endif
    idf.connected = false;
    idf.connecting = idf.roaming = true;
#ifdef CONFIG_CEDARMAC_BT_COEX
    idf_coex_join(sta->channel);
#endif
    memset(&association, 0, sizeof(association));
    idf_scan_record(sta, f, len, rssi, &association.ap);
    idf_event(WIFI_EVENT_STA_DISCONNECTED, &event, sizeof(event));
}

static void leave_station(unsigned reason, bool stopping)
{
    bool leave = idf.connecting || idf.connected;
    if (leave) {
        idf_carrier_reset();
        idf_visit_abort();
        wifi_event_sta_disconnected_t event = disconnect_info(reason);
#ifdef CONFIG_CEDARMAC_STA_RECORDER
        idf_recorder_event(CEDARMAC_RECORD_DISCONNECTED, event.reason);
#endif
        idf.roaming = false;
        idf.connecting = idf.connected = false;
        idf_event(WIFI_EVENT_STA_DISCONNECTED, &event, sizeof(event));
    }
    // The netif link-down callback runs during idf_radio_leave().
    if (stopping && idf_station()) {
        idf_event(WIFI_EVENT_STA_STOP, NULL, 0);
    }
    if (leave) {
        idf_radio_leave();
#ifdef CONFIG_CEDARMAC_BT_COEX
        idf_coex_idle();
#endif
        memset(&association, 0, sizeof(association));
        apply_country(&idf.configured, false);
        if (!stopping) {
            announce_home(idf.home, WIFI_SECOND_CHAN_NONE);
        }
    }
}

void idf_disconnected(unsigned reason)
{
    leave_station(reason, false);
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
bool idf_now_ready(uint8_t tuned)
{
    // A station searches other channels unless it shares its AP's channel.
    return !idf.roaming && !idf.ap_target && (!idf.connecting || idf_ap()) &&
           !idf_visit_busy() && tuned == idf.home;
}
#endif

bool idf_join_tick(const station_t *sta, int64_t now)
{
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    idf_scan_expire(&survey.records, now * 1000);
#endif
    cedar_pmksa_t *session = &idf.profiles[WIFI_IF_STA].session;
    if (session->expires && now / 1000 >= session->expires) {
        cedar_pmksa_clear(session);
    }
    // If a fading link stops delivering beacons, recover sensitivity
    // before the link watchdog ends the association.
    if (carrier.applied && idf_clock_us() - carrier.last_us >= 3 * CS_PERIOD_US) {
        idf_carrier_reset();
    }
    if (idf.connecting && sta_pass_complete(sta, now)) {
        idf_disconnected(WIFI_REASON_NO_AP_FOUND);
    }
    return idf.connecting || idf.connected;
}

#ifdef CONFIG_CEDARMAC_KEY_SPLIT
// Called on the radio task after the potentially slow profile preparation.
// Only implicit limits may shrink to fit. An open AP uses no pairwise keys.
static bool fits(const idf_profile_t *p, unsigned capacity)
{
    return p->auth == WIFI_AUTH_OPEN ||
           (capacity && (p->ap_default_limit || p->config.ap.max_connection <= capacity));
}

static void adjust_limit(idf_profile_t *p)
{
    if (p->ap_default_limit && p->auth != WIFI_AUTH_OPEN) {
        unsigned count = wmac_ap_capacity();
        p->config.ap.max_connection = count < WMAC_DEFAULT_AP ? count : WMAC_DEFAULT_AP;
    }
}

static esp_err_t key_split(const idf_command_t *cmd)
{
    if (cmd->out) {
        *(unsigned *)cmd->out = wmac_ap_capacity();
        *(unsigned *)cmd->extra = wmac_now_capacity();
        return ESP_OK;
    }
    if (idf.started || idf_now_busy()) {
        return ESP_ERR_WIFI_NOT_STOPPED;
    }
    if (idf_dual_ap()) {
        return ESP_ERR_WIFI_STATE;
    }
    unsigned now = cmd->value;
    idf_profile_t *ap = &idf.profiles[WIFI_IF_AP];
    if (now > WMAC_SHARED_KEYS || (idf_ap() && !fits(ap, WMAC_SHARED_KEYS - now))) {
        return ESP_ERR_INVALID_ARG;
    }
    wmac_partition_keys(now);
    adjust_limit(ap);
    return ESP_OK;
}
#endif

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static esp_err_t set_virtual_ap(const idf_command_t *cmd)
{
    if (idf.started) {
        return ESP_ERR_WIFI_NOT_STOPPED;
    }
    const idf_profile_t *second = cmd->input;
    if (!second) {
        clear_virtual_ap();
        return ESP_OK;
    }
    if (cmd->profile_generation != idf_profile_generation()) {
        return ESP_ERR_WIFI_STATE;
    }
    if (idf.mode != WIFI_MODE_AP) {
        return ESP_ERR_WIFI_MODE;
    }
    const idf_profile_t *first = &idf.profiles[WIFI_IF_AP];
    if (!first->ssid[0] || !second->ssid[0] || !strcmp(first->ssid, second->ssid)) {
        return ESP_ERR_WIFI_SSID;
    }
    if (idf.requested_width[WIFI_IF_AP] == WIFI_BW40) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    const wifi_ap_config_t *a = &first->config.ap, *b = &second->config.ap;
    // IF0 contributes its own PTK. Only subsequent clients need slots
    // from the primary AP pool. Neither profile may silently lose slots.
    unsigned primary = first->auth == WIFI_AUTH_OPEN ? 0 : a->max_connection;
    unsigned extra = second->auth == WIFI_AUTH_OPEN ? 0 : b->max_connection - 1;
    if (!b->max_connection || b->max_connection > WMAC_AP_CLIENTS || primary + extra > wmac_ap_capacity() ||
        (b->channel && b->channel != a->channel) ||
        (b->beacon_interval && b->beacon_interval != a->beacon_interval)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!idf.virtual_ap) {
        idf.virtual_ap = calloc(1, sizeof(*idf.virtual_ap));
        if (!idf.virtual_ap) {
            return ESP_ERR_NO_MEM;
        }
    } else {
        idf_profile_clear(&idf.virtual_ap->profile);
    }
    idf.virtual_ap->profile = *second;
    idf.virtual_ap->profile.config.ap.channel = a->channel;
    idf.virtual_ap->profile.config.ap.beacon_interval = a->beacon_interval;
    return ESP_OK;
}
#endif

#ifndef CONFIG_CEDARMAC_STA_ONLY
static esp_err_t ap_channel(uint8_t *home)
{
    const idf_profile_t *ap = &idf.profiles[WIFI_IF_AP];
    if (!ap->ssid[0]) {
        return ESP_ERR_WIFI_SSID;
    }
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    if (!fits(ap, wmac_ap_capacity())) {
        return ESP_ERR_INVALID_ARG;
    }
#endif
    if (!sta_in_channels(idf.channels, ap->config.ap.channel)) {
        return ESP_ERR_INVALID_ARG;
    }
    *home = ap->config.ap.channel;
    return ESP_OK;
}
#endif

static wifi_second_chan_t start_event_secondary(void)
{
    wifi_second_chan_t second = ap_second();
#ifdef CONFIG_CEDARMAC_IDF_AP_START_EVENTS
    // The stock AP reports a candidate pair before the final 20 MHz
    // channel. Even its first callback can already read the final pair.
    // Keep this preference separate from the radio and beacon settings.
    if (idf.mode == WIFI_MODE_AP && (idf.protocol[WIFI_IF_AP] & WIFI_PROTOCOL_11N) &&
        idf_country_ht40(&idf.country)) {
        if (second == WIFI_SECOND_CHAN_NONE && idf.requested_width[WIFI_IF_AP] == WIFI_BW20) {
            bool above = sta_in_channels(idf.channels, idf.home + 4);
            bool below = idf.home > 4 && sta_in_channels(idf.channels, idf.home - 4);
            if (above && (!below || !idf.ap_prefer_below)) {
                second = WIFI_SECOND_CHAN_ABOVE;
            } else if (below) {
                second = WIFI_SECOND_CHAN_BELOW;
            }
        }
        if (second != WIFI_SECOND_CHAN_NONE) {
            idf.ap_prefer_below = second == WIFI_SECOND_CHAN_BELOW;
        }
    }
#endif
    return second;
}

static esp_err_t start(void)
{
    if (idf.started) {
        return ESP_OK;
    }
#ifndef CONFIG_CEDARMAC_STA_ONLY
    if (idf_ap()) {
        esp_err_t err = ap_channel(&idf.home);
        if (err != ESP_OK) {
            return err;
        }
#ifdef CONFIG_CEDARMAC_AP_HT40
        if (idf_bandwidth(WIFI_IF_AP) == WIFI_BW40) {
            uint8_t offset = ht_secondary(idf.home, idf.channels);
            if (!offset || !idf_country_ht40(&idf.country) || idf.mode != WIFI_MODE_AP) {
                return ESP_ERR_NOT_SUPPORTED;
            }
            idf.ap_secondary = offset;
        }
#endif
    }
#endif
    // Channel selection by the application is scoped to one start.
    if (!idf_ap()
#ifdef CONFIG_CEDARMAC_IBSS
        && !idf.ibss
#endif
    ) {
        idf.home = idf.country.schan;
    }
    idf.current = idf.home;
    // ESP-IDF starts the idle station on the country's first channel,
    // then moves to the AP profile. Finish both tunes before publishing
    // either start so a failed AP preparation cannot leak a partial start.
    uint8_t first = idf_station() && idf_ap() ? idf.country.schan : idf.home;
    esp_err_t err;
#ifdef CONFIG_CEDARMAC_BT_COEX
    err = idf_coex_start();
    if (err != ESP_OK) {
        idf.ap_secondary = 0;
        return err;
    }
#endif
    err = idf_radio_start(first);
    if (err != ESP_OK) {
#ifdef CONFIG_CEDARMAC_BT_COEX
        idf_coex_stop();
#endif
        idf.ap_secondary = 0;
        return err;
    }
    idf.started = true;
#ifdef CONFIG_CEDARMAC_BT_COEX
    idf_coex_idle();
#endif
    announce_home(first, start_event_secondary());
    if (idf_station()) {
        idf_event(WIFI_EVENT_STA_START, NULL, 0);
    }
#ifndef CONFIG_CEDARMAC_STA_ONLY
    if (idf_ap()) {
        announce_home(idf.home, ap_second());
        idf_event(WIFI_EVENT_AP_START, NULL, 0);
        idf_ap_netif_start();
    }
#endif
    return ESP_OK;
}

#ifdef CONFIG_CEDARMAC_IBSS
static void release_ibss(void)
{
    if (idf.ibss) {
        free(idf.ibss);
        idf.ibss = NULL;
        idf.home = idf.current = idf.previous_home;
    }
}

static esp_err_t start_ibss(const idf_command_t *cmd)
{
    if (idf.started || idf_now_busy()) {
        return ESP_ERR_WIFI_NOT_STOPPED;
    }
    if (idf.mode != WIFI_MODE_STA) {
        return ESP_ERR_WIFI_MODE;
    }
#ifdef CONFIG_CEDARMAC_WDS
    if (idf.wds.count) {
        return ESP_ERR_WIFI_MODE;
    }
#endif
    if (idf.disable_11b[WIFI_IF_STA]) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    const cedarmac_ibss_config_t *cfg = cmd->input;
    if (!cfg || !sta_in_channels(idf.channels, cfg->channel)) {
        return ESP_ERR_INVALID_ARG;
    }
    ibss_t *s = malloc(sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    if (!ibss_init(s, cfg, idf.mac[WIFI_IF_STA], cmd->extra, idf_clock_us())) {
        free(s);
        return ESP_ERR_INVALID_ARG;
    }
    idf.ibss = s;
    idf.previous_home = idf.home;
    idf.home = cfg->channel;
    esp_err_t err = start();
    if (err != ESP_OK) {
        release_ibss();
    }
    return err;
}

// The ad-hoc worker owns the channel and uses no AP association, scan,
// saved credentials, ESP-NOW peers or modem sleep.
static bool ibss_command(idf_op_t op)
{
    switch (op) {
    case IDF_INIT: case IDF_DEINIT: case IDF_RESTORE: case IDF_STOP:
    case IDF_GET_MODE: case IDF_GET_MAC: case IDF_GET_CHANNEL: case IDF_GET_HOME:
    case IDF_GET_COUNTRY: case IDF_GET_COUNTRY_CODE: case IDF_GET_POWER:
    case IDF_SET_POWER: case IDF_GET_STATS: case IDF_GET_TSF:
    case IDF_GET_BAND: case IDF_GET_BAND_MODE: case IDF_GET_EVENT_MASK:
        return true;
    default:
        return false;
    }
}
#endif

static esp_err_t stop(void)
{
    if (!idf.started) {
        return ESP_OK;
    }
    if (idf.wake_locks || !idf_now_detach()) {
        return ESP_ERR_WIFI_STATE;
    }
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
    sc_stop();
#endif
    end_scan(ESP_ERR_WIFI_NOT_STARTED);
    idf_visit_abort();
    leave_station(WIFI_REASON_ASSOC_LEAVE, true);
    cedar_pmksa_clear(&idf.profiles[WIFI_IF_STA].session);
    idf.dynamic_cs = false;
#ifdef CONFIG_CEDARMAC_BT_COEX
    idf_coex_stop();
#endif
    esp_err_t result = idf_radio_stop();
#ifdef CONFIG_CEDARMAC_IBSS
    release_ibss();
#endif
    idf.ap_target = idf.ap_secondary = 0;
    idf_scan_clear(&survey.records);
    idf.started = false;
    if (idf_ap()) {
        idf_event(WIFI_EVENT_AP_STOP, NULL, 0);
    }
    return result;
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
static esp_err_t change_running_mode(const idf_command_t *cmd)
{
    wifi_mode_t previous = idf.mode, next = cmd->value;
    bool add_ap = !idf_ap() && mode_ap(next);
    bool drop_ap = idf_ap() && !mode_ap(next);
    bool add_sta = !idf_station() && mode_sta(next);
    bool drop_sta = idf_station() && !mode_sta(next);
    // Null mode has no interface wake timer. Starting or stopping it
    // still requires a full radio start or stop.
    if (previous == WIFI_MODE_NULL || next == WIFI_MODE_NULL) {
        return ESP_ERR_WIFI_NOT_STOPPED;
    }
    if (idf.scanning || idf.connecting || idf.connected || idf.roaming ||
        idf.wake_locks || idf.ap_target || idf.ap_secondary ||
        idf.requested_width[WIFI_IF_AP] == WIFI_BW40 || channel_reserved()) {
        return ESP_ERR_WIFI_STATE;
    }
    uint8_t home = idf.home;
    if (add_ap) {
        esp_err_t err = ap_channel(&home);
        if (err != ESP_OK) {
            return err;
        }
    }
    if (drop_ap) {
        wifi_sta_list_t clients;
        if (idf_clients(&clients, NULL, NULL) != ESP_OK || clients.num) {
            return ESP_ERR_WIFI_STATE;
        }
    }
    if (!idf_now_detach()) {
        return ESP_ERR_WIFI_STATE;
    }
    // The worker cannot service frames between staging and committing.
    // Retain existing ports, keys and timers until all fallible work,
    // including optional NVS persistence, has succeeded.
    esp_err_t err = idf_radio_stage_mode(next, home);
    bool moved = false;
    if (err == ESP_OK && home != idf.home) {
        err = idf_radio_tune(home);
        moved = err == ESP_OK;
    }
    if (err == ESP_OK) {
        err = idf_nvs_write(cmd);
    }
    if (err != ESP_OK) {
        bool failed = moved && idf_radio_tune(idf.home) != ESP_OK;
        idf_radio_finish_mode(next, false);
        if (failed) {
            stop(); // The old channel is no longer usable.
        }
        return err;
    }
    idf.mode = next;
    idf.home = idf.current = home;
    idf_width_after_mode(idf.requested_width, next);
    if (idf_ap()) {
        idf.dynamic_cs = false;
        idf_carrier_reset();
    }
    if (drop_sta) {
        cedar_pmksa_clear(&idf.profiles[WIFI_IF_STA].session);
        idf_scan_clear(&survey.records);
    }
    idf_radio_finish_mode(previous, true);
    if (drop_sta) {
        idf_event(WIFI_EVENT_STA_STOP, NULL, 0);
    }
    if (drop_ap) {
        idf_event(WIFI_EVENT_AP_STOP, NULL, 0);
    }
    announce_home(idf.home, WIFI_SECOND_CHAN_NONE);
    if (add_sta) {
        idf_event(WIFI_EVENT_STA_START, NULL, 0);
    }
    if (add_ap) {
        idf_event(WIFI_EVENT_AP_START, NULL, 0);
        idf_ap_netif_start();
    }
    return ESP_OK;
}
#endif

static esp_err_t configure(idf_command_t *cmd)
{
    wifi_interface_t role = cmd->role;
    if ((unsigned)role > WIFI_IF_AP) {
        return ESP_ERR_WIFI_IF;
    }
#ifdef CONFIG_CEDARMAC_STA_ONLY
    if (role == WIFI_IF_AP) {
        return ESP_ERR_WIFI_MODE;
    }
#endif
    if (cmd->op == IDF_GET_MAC) {
        memcpy(cmd->out, idf.mac[role], 6);
        return ESP_OK;
    }
    if (cmd->op == IDF_DISABLE_PMF) {
        idf_profile_t *p = &idf.profiles[role];
        wifi_config_t *cfg = &p->config;
        bool sta = role == WIFI_IF_STA;
        wifi_auth_mode_t mode = sta ? cfg->sta.threshold.authmode : cfg->ap.authmode;
        if (mode == WIFI_AUTH_WPA3_PSK || mode == WIFI_AUTH_WPA2_WPA3_PSK || mode == WIFI_AUTH_OWE ||
            (sta ? cfg->sta.password[0] && !cfg->sta.disable_wpa3_compatible_mode :
                   cfg->ap.wpa3_compatible_mode)) {
            return ESP_ERR_INVALID_ARG;
        }
        wifi_pmf_config_t *pmf = sta ? &cfg->sta.pmf_cfg : &cfg->ap.pmf_cfg;
        if ((pmf->capable || pmf->required) && idf.started &&
            (sta ? idf.connected || idf.connecting : idf_ap())) {
            return ESP_ERR_WIFI_STATE;
        }
        *pmf = (wifi_pmf_config_t){0};
        p->pwe = CEDAR_SAE_OFF;
        cedar_pmksa_clear(&p->session);
        return ESP_OK;
    }
    if (cmd->op == IDF_SET_11B) {
        if (idf.started) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
        idf.disable_11b[role] = cmd->value != 0;
        return ESP_OK;
    }
    if (cmd->op == IDF_SET_MAC) {
        if (idf.started) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
        if (!idf_unicast(cmd->input) || !memcmp(cmd->input, idf.mac[1u - role], 6)) {
            return ESP_ERR_WIFI_MAC;
        }
#ifdef CONFIG_CEDARMAC_WDS
        if (role == WIFI_IF_STA && wds_contains(&idf.wds, cmd->input)) {
            return ESP_ERR_WIFI_MAC;
        }
#endif
#ifdef CONFIG_CEDARMAC_AP_WDS
        if (wds_ap_station(&idf.ap_wds, cmd->input)) {
            return ESP_ERR_WIFI_MAC;
        }
#endif
        memcpy(idf.mac[role], cmd->input, 6);
        return ESP_OK;
    }
    // ESP-IDF allows reads on an inactive interface. Its bandwidth setters
    // distinguish an inactive role (invalid argument) from an unknown ID.
    if (!available(role) && cmd->op != IDF_GET_CONFIG && cmd->op != IDF_GET_PROTOCOL &&
        cmd->op != IDF_GET_WIDTH && cmd->op != IDF_GET_INACTIVE) {
        return cmd->op == IDF_SET_WIDTH ? ESP_ERR_INVALID_ARG : ESP_ERR_WIFI_MODE;
    }
    bool busy = idf.started && (role == WIFI_IF_AP || idf.connecting || idf.connected ||
                                idf.scanning || idf.transmitting || idf_visit_busy());
    switch (cmd->op) {
    case IDF_GET_CONFIG:
        *(wifi_config_t *)cmd->out = idf.profiles[role].config;
        return ESP_OK;
    case IDF_SET_CONFIG: {
        if (busy || (role == WIFI_IF_AP && idf_dual_ap()) ||
            cmd->profile_generation != idf_profile_generation()) {
            return ESP_ERR_WIFI_STATE;
        }
        const idf_profile_t *profile = cmd->input;
        uint8_t ch = role == WIFI_IF_AP ? profile->config.ap.channel : profile->config.sta.channel;
        if (ch && !sta_in_channels(idf.channels, ch)) {
            return ESP_ERR_INVALID_ARG;
        }
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
        if (role == WIFI_IF_AP && !fits(profile, wmac_ap_capacity())) {
            return ESP_ERR_INVALID_ARG;
        }
#endif
#ifdef CONFIG_CEDARMAC_WDS
        if (role == WIFI_IF_STA && idf.wds.count && idf.started) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
#endif
        if (idf_nvs_write(cmd) != ESP_OK) {
            return ESP_ERR_WIFI_NVS;
        }
#ifdef CONFIG_CEDARMAC_WDS
        if (role == WIFI_IF_STA && idf.wds.count) {
            idf.wds = (cedarmac_wds_config_t){0};
        }
#endif
#ifndef CONFIG_CEDARMAC_STA_ONLY
        if (role == WIFI_IF_AP) {
            ap_ft_local_clear(&idf.ft_local);
#ifdef CONFIG_CEDARMAC_AP_WDS
            idf.ap_wds = (cedarmac_ap_wds_config_t){0};
#endif
        }
#endif
        idf_profile_clear(&idf.profiles[role]);
        idf.profiles[role] = *profile;
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
        if (role == WIFI_IF_AP) {
            adjust_limit(&idf.profiles[role]);
        }
#endif
        return ESP_OK;
    }
    case IDF_SET_PROTOCOL:
        if (busy) {
            return ESP_ERR_WIFI_STATE;
        }
        if (cmd->value != LEGACY
#ifdef CONFIG_CEDARMAC_HT
            && cmd->value != HT
#endif
        ) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (idf_nvs_write(cmd) != ESP_OK) {
            return ESP_ERR_WIFI_NVS;
        }
        idf.protocol[role] = cmd->value;
        if (cmd->value == LEGACY && idf.requested_width[role] == WIFI_BW40) {
            idf.requested_width[role] = 0;
        }
        return ESP_OK;
    case IDF_GET_PROTOCOL:
        *(uint8_t *)cmd->out = idf.protocol[role];
        return ESP_OK;
    case IDF_SET_WIDTH:
        if (busy) {
            return ESP_ERR_WIFI_STATE;
        }
        if (cmd->value != WIFI_BW20
#ifdef CONFIG_CEDARMAC_AP_HT40
            && !(cmd->value == WIFI_BW40 && idf.mode == WIFI_MODE_AP && !idf_dual_ap() &&
                 idf.protocol[role] == HT && idf_country_ht40(&idf.country))
#endif
#ifdef CONFIG_CEDARMAC_HT40
            && !(cmd->value == WIFI_BW40 && idf.mode == WIFI_MODE_STA && idf.protocol[role] == HT &&
                 idf_country_ht40(&idf.country))
#endif
        ) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (idf_nvs_write(cmd) != ESP_OK) {
            return ESP_ERR_WIFI_NVS;
        }
        idf.requested_width[role] = cmd->value;
        return ESP_OK;
    case IDF_GET_WIDTH:
        *(wifi_bandwidth_t *)cmd->out = idf_bandwidth(role);
        return ESP_OK;
    case IDF_GET_INACTIVE:
    case IDF_SET_INACTIVE:
        if (!idf.started) {
            return ESP_ERR_WIFI_NOT_STARTED;
        }
        if (cmd->op == IDF_GET_INACTIVE) {
            *(uint16_t *)cmd->out = idf.inactive[role];
        } else {
            if (cmd->value < (role == WIFI_IF_STA ? 3 : 10)) {
                return ESP_ERR_INVALID_ARG;
            }
            idf.inactive[role] = cmd->value;
            idf_radio_inactive(role, cmd->value);
        }
        return ESP_OK;
    default: return ESP_ERR_INVALID_ARG;
    }
}

// Both entry points create a new station session using the current profile.
// The optional target supplies only the announcement normally received
// during discovery. Authentication and association proceed on the radio.
esp_err_t idf_prepare_join(station_t *sta, const idf_seen_t *target)
{
    idf_profile_t *p = &idf.profiles[WIFI_IF_STA];
    const wifi_sta_config_t *c = &p->config.sta;
#ifdef CONFIG_CEDARMAC_MBO
    if (c->mbo_enabled && !idf_ap()) {
        sta->mbo.config = &idf.mbo;
        if (idf_clock_us() / 1000 >= idf.mbo.blocked_until_ms) {
            idf.mbo.blocked_until_ms = 0;
        }
    }
#endif
    personal_mode_t mode = p->auth == WIFI_AUTH_OWE ? PERSONAL_OWE :
                           p->auth == WIFI_AUTH_WPA3_PSK ? PERSONAL_WPA3 :
                           p->auth == WIFI_AUTH_WPA_PSK ? PERSONAL_WPA : PERSONAL_WPA2;
    if (p->auth != WIFI_AUTH_OPEN &&
        (!sta_secure(sta, mode, p->pmk, sta->submit) ||
         !personal_set_pmf(sta->security, idf_profile_pmf(&c->pmf_cfg)) ||
         (p->pwe && !personal_set_sae(sta->security, p->pwe, c->password,
                                       strnlen((const char *)c->password, sizeof(c->password)),
                                       &p->session)))) {
        return ESP_ERR_NO_MEM;
    }
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    if (target) {
        wifi_ap_record_t record;
        sta->channel = target->channel;
        if (!idf_scan_record(sta, target->frame, target->length, target->rssi, &record) ||
            !sta_join_scanned(sta, target->frame, target->length, target->rssi, idf_clock_us() / 1000)) {
            return ESP_ERR_NOT_FOUND;
        }
        esp_err_t err = idf_radio_tune(sta->channel);
        if (err != ESP_OK) {
            return err;
        }
        // A one-off directed scan permits blank beacons on this link.
        // It does not opt the application into directed roaming probes.
        sta->directed_result = target->directed && sta->joined_by_probe;
        idf.current = sta->channel;
        association.ap = record;
    }
#else
    (void)target;
#endif
    return ESP_OK;
}

static esp_err_t station_command(idf_command_t *cmd)
{
    if (!idf_station()) {
        return cmd->op == IDF_SCAN && idf_ap() ? ESP_FAIL : ESP_ERR_WIFI_MODE;
    }
    switch (cmd->op) {
#ifdef CONFIG_CEDARMAC_WDS
    case IDF_WDS_TX:
        if (!idf.wds.count || idf.mode != WIFI_MODE_STA) {
            return ESP_ERR_WIFI_MODE;
        }
        if (!idf.connected || idf.roaming) {
            return ESP_ERR_WIFI_NOT_CONNECT;
        }
        if (!wds_uplink(&idf.wds, idf.mac[WIFI_IF_STA], association.ap.bssid,
                        cmd->input, cmd->value)) {
            return ESP_ERR_INVALID_ARG;
        }
        return idf_wds_queue(cmd->input, cmd->value);
#endif
    case IDF_CONNECT: {
        // Joining only suspends ESP-NOW. Applications may reconnect while
        // it is initialized, but must finish a temporary channel first.
        if (idf.connected || idf.connecting || idf.scanning || idf.transmitting || idf_visit_busy()) {
            return ESP_ERR_WIFI_STATE;
        }
        if (!idf.profiles[WIFI_IF_STA].ssid[0]) {
            return ESP_ERR_WIFI_SSID;
        }
        const idf_seen_t *target = NULL;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
        if (cmd->input) {
            if (!idf_unicast(cmd->input) || cmd->value < 1 || cmd->value > IDF_SCAN_MAX_AGE_MS) {
                return ESP_ERR_INVALID_ARG;
            }
            if (idf.ap_target) {
                return ESP_ERR_WIFI_STATE;
            }
            const wifi_sta_config_t *c = &idf.profiles[WIFI_IF_STA].config.sta;
            target = idf_scan_find(&survey.records, cmd->input, cmd->value, idf_clock_us());
            if (!target || !sta_in_channels(idf.channels, target->channel) ||
                (idf_ap() && target->channel != idf.home) ||
                (c->bssid_set && !same(c->bssid, cmd->input)) ||
                (c->threshold.rssi && target->rssi < c->threshold.rssi)) {
                return ESP_ERR_NOT_FOUND;
            }
        }
#endif
        esp_err_t err = idf_radio_join(target);
        idf.connecting = err == ESP_OK;
#ifdef CONFIG_CEDARMAC_STA_RECORDER
        if (idf.connecting) {
            idf_recorder_event(CEDARMAC_RECORD_JOIN, 0);
        }
#endif
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
        if (idf.connecting) {
            idf_scan_forget(&survey.records);
        }
#endif
        return err;
    }
    case IDF_DISCONNECT:
        if (!idf.connected && !idf.connecting) {
            return ESP_OK;
        }
        end_scan(ESP_ERR_WIFI_STATE);
        idf_disconnected(WIFI_REASON_ASSOC_LEAVE);
        return ESP_OK;
    case IDF_SCAN:
        return begin_scan(cmd);
    case IDF_BTM: {
        if (!idf.connected) {
            return ESP_ERR_WIFI_NOT_CONNECT;
        }
        if (!idf.profiles[WIFI_IF_STA].config.sta.btm_enabled || !idf_radio_btm(NULL)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (!cmd->input) {
            return ESP_OK;
        }
        if (idf.roaming || idf.scanning || channel_reserved() || idf_ap()) {
            return ESP_ERR_WIFI_STATE;
        }
        idf_btm_query_t query = *(const idf_btm_query_t *)cmd->input;
        if (query.include_scan && idf_clock_us() < survey.fresh_until) {
            idf_btm_append(&query.candidates, &survey.records, &association.ap);
        }
        if (!idf_radio_btm(&query)) {
            return ESP_ERR_WIFI_STATE;
        }
        idf.roaming = true;
        return ESP_OK;
    }
    case IDF_RRM:
        if (!idf.connected) {
            return ESP_ERR_WIFI_NOT_CONNECT;
        }
        if (!idf.profiles[WIFI_IF_STA].config.sta.rm_enabled || !idf_radio_rrm(false)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        return !cmd->value || (!idf.scanning && !idf.roaming && !idf_visit_busy() && idf_radio_rrm(true)) ?
               ESP_OK : ESP_ERR_WIFI_STATE;
    case IDF_ROAMING:
        *(bool *)cmd->out = idf.roaming;
        return ESP_OK;
    case IDF_ROAM:
        if (!idf.connected) {
            return ESP_ERR_WIFI_NOT_CONNECT;
        }
        if (idf_ap() || idf.profiles[WIFI_IF_STA].config.sta.bssid_set) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if ((cmd->value && !sta_in_channels(idf.channels, cmd->value)) ||
            (cmd->input && (!idf_unicast(cmd->input) || same(cmd->input, association.ap.bssid)))) {
            return ESP_ERR_INVALID_ARG;
        }
        if (idf.roaming || idf.scanning || channel_reserved() ||
            !idf_radio_roam(cmd->input, cmd->value)) {
            return ESP_ERR_WIFI_STATE;
        }
        idf.roaming = true;
        return ESP_OK;
    case IDF_CANCEL:
        end_scan(ESP_ERR_WIFI_STATE);
        return ESP_OK;
    case IDF_RECORDS:
    case IDF_COUNT:
    case IDF_CLEAR:
        if (idf.scanning) {
            return ESP_ERR_WIFI_STATE;
        }
        if (cmd->op == IDF_RECORDS) {
            return idf_scan_fetch(&survey.records, cmd->out, cmd->extra);
        }
        if (cmd->op == IDF_COUNT) {
            *(uint16_t *)cmd->out = survey.records.count;
        } else {
            idf_scan_clear(&survey.records);
        }
        return ESP_OK;
    default:
        break;
    }
    if (!idf.connected) {
        // The idle reference station leaves the caller's AID unchanged.
        if (cmd->op == IDF_STA_AID) {
            return ESP_OK;
        }
        return cmd->op == IDF_RSSI ? ESP_FAIL : ESP_ERR_WIFI_NOT_CONNECT;
    }
    switch (cmd->op) {
    case IDF_AP_INFO:
        *(wifi_ap_record_t *)cmd->out = association.ap;
        return ESP_OK;
    case IDF_STA_FT:
        *(cedarmac_ft_status_t *)cmd->out = association.ft;
        return ESP_OK;
    case IDF_STA_AID:
        *(uint16_t *)cmd->out = association.aid;
        return ESP_OK;
    case IDF_PHY_MODE:
        *(wifi_phy_mode_t *)cmd->out = association.phy;
        return ESP_OK;
    case IDF_RSSI:
        *(int *)cmd->out = association.ap.rssi;
        return ESP_OK;
    default: return ESP_ERR_INVALID_ARG;
    }
}

esp_err_t idf_dispatch(idf_command_t *cmd)
{
#ifdef CONFIG_CEDARMAC_IBSS
    if (cmd->op == IDF_IBSS_START) {
        return start_ibss(cmd);
    }
    if (cmd->op == IDF_IBSS_STATUS) {
        if (!idf.ibss) {
            return ESP_ERR_WIFI_STATE;
        }
        *(cedarmac_ibss_status_t *)cmd->out = ibss_status(idf.ibss, idf_clock_us());
        return ESP_OK;
    }
    if (idf.ibss && !ibss_command(cmd->op)) {
        return ESP_ERR_WIFI_STATE;
    }
#endif
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
    if (sc_listening() && (cmd->op == IDF_SCAN || cmd->op == IDF_CANCEL)) {
        return ESP_ERR_WIFI_STATE;
    }
#endif
    switch (cmd->op) {
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
    case IDF_SC_START:
    case IDF_SC_STOP:
    case IDF_SC_TYPE:
    case IDF_SC_FAST:
    case IDF_SC_RESERVED:
    case IDF_SC_ACK_START:
    case IDF_SC_ACK_STOP:
        return sc_command(cmd);
#endif
#ifdef CONFIG_CEDARMAC_AP_WDS
    case IDF_AP_WDS_CONFIG: {
        if (idf.started) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
        const cedarmac_ap_wds_config_t *cfg = cmd->input;
        if (cfg) {
            if (!idf_ap()) {
                return ESP_ERR_WIFI_MODE;
            }
            if (!idf.profiles[WIFI_IF_AP].ssid[0]) {
                return ESP_ERR_WIFI_SSID;
            }
            if (!wds_ap_valid(cfg, idf.mac[WIFI_IF_AP]) ||
                wds_ap_station(cfg, idf.mac[WIFI_IF_STA])) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        idf.ap_wds = cfg ? *cfg : (cedarmac_ap_wds_config_t){0};
        return ESP_OK;
    }
#endif
#ifdef CONFIG_CEDARMAC_WDS
    case IDF_WDS_CONFIG: {
        if (idf.started) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
        const cedarmac_wds_config_t *cfg = cmd->input;
        const idf_profile_t *p = &idf.profiles[WIFI_IF_STA];
        if (cfg) {
            if (idf.mode != WIFI_MODE_STA) {
                return ESP_ERR_WIFI_MODE;
            }
            if (!p->ssid[0]) {
                return ESP_ERR_WIFI_SSID;
            }
            if (p->auth == WIFI_AUTH_WPA_PSK) {
                return ESP_ERR_NOT_SUPPORTED;
            }
            if (!wds_valid(cfg, idf.mac[WIFI_IF_STA]) ||
                (p->config.sta.bssid_set && wds_contains(cfg, p->config.sta.bssid))) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        idf.wds = cfg ? *cfg : (cedarmac_wds_config_t){0};
        return ESP_OK;
    }
#endif
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    case IDF_KEY_SPLIT: return key_split(cmd);
#endif
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    case IDF_AP_VIRTUAL: return set_virtual_ap(cmd);
#endif
    case IDF_INIT:
    case IDF_DEINIT:
    case IDF_RESTORE: {
        if (idf.started) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
        if (idf_now_busy()) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
#endif
        if (cmd->op == IDF_DEINIT) {
#ifdef CONFIG_CEDARMAC_BT_COEX
            idf_coex_deinit();
#endif
            clear();
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
            wmac_partition_keys(WMAC_DEFAULT_NOW);
#endif
            return ESP_OK;
        }
        const wifi_init_config_t *cfg = cmd->input;
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
        unsigned count = cmd->op == IDF_RESTORE ? wmac_now_capacity() :
                         cfg ? (unsigned)cfg->espnow_max_encrypt_num : WMAC_DEFAULT_NOW;
        if (count > WMAC_SHARED_KEYS) {
            return ESP_ERR_INVALID_ARG;
        }
#endif
        bool disconnected_pm = cmd->op == IDF_INIT ? cfg && cfg->sta_disconnected_pm : idf.disconnected_pm;
        bool restore = cmd->op == IDF_RESTORE;
#ifdef CONFIG_CEDARMAC_NVS
        bool enabled = restore ? idf.nvs_enabled : cfg && cfg->nvs_enable;
        bool flash = restore ? idf.store_flash : enabled;
#endif
        esp_err_t err = reset(restore);
        if (err == ESP_OK) {
#ifdef CONFIG_CEDARMAC_NVS
            if (enabled && !restore) {
                err = idf_nvs_load();
                if (err != ESP_OK) {
                    clear();
                    return err;
                }
                apply_country(&idf.configured, false);
            }
            idf.nvs_enabled = enabled;
            idf.store_flash = flash;
#endif
#ifdef CONFIG_CEDARMAC_BT_COEX
            if (!restore) {
                err = idf_coex_init();
                if (err != ESP_OK) {
                    clear();
                    return err;
                }
            }
#endif
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
            wmac_partition_keys(count);
            adjust_limit(&idf.profiles[WIFI_IF_AP]);
#endif
            idf.disconnected_pm = disconnected_pm;
        }
        return err;
    }
    case IDF_START: return start();
    case IDF_STOP: return stop();
    case IDF_SET_COUNTRY: case IDF_SET_COUNTRY_CODE:
        return set_country(cmd);
#ifdef CONFIG_CEDARMAC_STA_ONLY
    case IDF_RAW_RATE: case IDF_RAW_CALLBACK: case IDF_WAKE_INTERVAL:
        return ESP_ERR_NOT_SUPPORTED;
#else
    case IDF_RAW_RATE:
        return idf_tx_config(cmd->role, cmd->input, cmd->rate_only);
    case IDF_RAW_CALLBACK:
        idf.tx_done = *(const esp_wifi_80211_tx_done_cb_t *)cmd->input;
        return ESP_OK;
#endif
    case IDF_GET_COUNTRY:
        *(wifi_country_t *)cmd->out = idf.country;
        return ESP_OK;
    case IDF_GET_COUNTRY_CODE:
        memcpy(cmd->out, idf.country.cc, sizeof(idf.country.cc));
        return ESP_OK;
    case IDF_STORAGE:
        if (cmd->value != WIFI_STORAGE_RAM && cmd->value != WIFI_STORAGE_FLASH) {
            return ESP_ERR_INVALID_ARG;
        }
#ifdef CONFIG_CEDARMAC_NVS
        if (idf.nvs_enabled && idf.store_flash != (cmd->value == WIFI_STORAGE_FLASH)) {
            // A profile being prepared on another task must not cross
            // from a RAM-only session into a flash write.
            atomic_fetch_add(&profile_generation, 1);
            idf.store_flash = cmd->value == WIFI_STORAGE_FLASH;
        }
        return ESP_OK;
#else
        return cmd->value == WIFI_STORAGE_RAM ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
#endif
    case IDF_SET_MODE:
        if (cmd->value < WIFI_MODE_NULL || cmd->value > WIFI_MODE_APSTA) {
            return ESP_ERR_INVALID_ARG;
        }
#ifdef CONFIG_CEDARMAC_STA_ONLY
        return cmd->value == WIFI_MODE_STA ? idf_nvs_write(cmd) : ESP_ERR_WIFI_MODE;
#else
#ifdef CONFIG_CEDARMAC_WDS
        if (idf.wds.count && cmd->value != WIFI_MODE_STA) {
            return ESP_ERR_WIFI_MODE;
        }
#endif
#ifdef CONFIG_CEDARMAC_AP_WDS
        if (idf.ap_wds.count && !mode_ap(cmd->value)) {
            return ESP_ERR_WIFI_MODE;
        }
#endif
        if (idf_dual_ap() && cmd->value != WIFI_MODE_AP) {
            return ESP_ERR_WIFI_MODE;
        }
        if (idf.started && idf.mode != (wifi_mode_t)cmd->value) {
            return change_running_mode(cmd);
        }
        if (idf_nvs_write(cmd) != ESP_OK) {
            return ESP_ERR_WIFI_NVS;
        }
        idf.mode = cmd->value;
        idf_width_after_mode(idf.requested_width, idf.mode);
        return ESP_OK;
#endif
    case IDF_GET_MODE:
        *(wifi_mode_t *)cmd->out = idf.mode;
        return ESP_OK;
#ifdef CONFIG_CEDARMAC_STA_ONLY
    case IDF_AP_ISOLATION: case IDF_AP_DOMAIN:
        return ESP_ERR_WIFI_MODE;
#else
    case IDF_AP_ISOLATION: {
        if (!idf_ap()) {
            return ESP_ERR_WIFI_MODE;
        }
        if (cmd->out) {
#ifdef CONFIG_CEDARMAC_AP_RELAY
            *(bool *)cmd->out = !idf.profiles[WIFI_IF_AP].ap_relay;
#else
            *(bool *)cmd->out = true;
#endif
            return ESP_OK;
        }
        if (idf.started) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
#ifdef CONFIG_CEDARMAC_AP_RELAY
        idf.profiles[WIFI_IF_AP].ap_relay = !cmd->value;
        return ESP_OK;
#else
        return cmd->value ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
#endif
    }
    case IDF_AP_DOMAIN: {
        if (!idf_ap()) {
            return ESP_ERR_WIFI_MODE;
        }
        if (idf.started) {
            return ESP_ERR_WIFI_NOT_STOPPED;
        }
        idf_profile_t *p = &idf.profiles[WIFI_IF_AP];
        if (cmd->input && p->auth != WIFI_AUTH_WPA2_PSK && p->auth != WIFI_AUTH_WPA3_PSK) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        ap_ft_local_clear(&idf.ft_local);
        p->ap_ft = cmd->input != NULL;
        if (p->ap_ft) {
            memcpy(p->domain, cmd->input, sizeof(p->domain));
        } else {
            memset(p->domain, 0, sizeof(p->domain));
        }
        return ESP_OK;
    }
#endif
    case IDF_SET_EVENT_MASK:
        idf.event_mask = event_mask = *(const uint32_t *)cmd->input;
        return ESP_OK;
    case IDF_GET_EVENT_MASK:
        *(uint32_t *)cmd->out = idf.event_mask;
        return ESP_OK;
    case IDF_SET_VENDOR_IE:
        return idf_vendor_set(cmd->input);
    case IDF_SET_VENDOR_CALLBACK:
        idf_vendor_watch(cmd->input);
        return ESP_OK;
#ifdef CONFIG_CEDARMAC_MBO
    case IDF_MBO_CHANNELS:
        if (memcmp(&idf.mbo.channels, cmd->input, sizeof(idf.mbo.channels))) {
            idf.mbo.channels = *(const cedarmac_mbo_channels_t *)cmd->input;
            ++idf.mbo.revision;
        }
        return ESP_OK;
    case IDF_AP_MBO:
#ifdef CONFIG_CEDARMAC_STA_ONLY
        return ESP_ERR_WIFI_MODE;
#else
        return idf_ap() ? idf_ap_mbo(cmd->value, cmd->out) : ESP_ERR_WIFI_MODE;
#endif
#endif
#ifdef CONFIG_CEDARMAC_STA_RECORDER
    case IDF_RECORDER_ARM:
        return idf_recorder_arm(cmd->value);
    case IDF_RECORDER_READ:
        return idf_recorder_read(cmd->out, cmd->value, cmd->extra);
#endif
    case IDF_GET_STATS: {
        idf_stats_t *s = cmd->out;
        *s = (idf_stats_t){.ps_policy = idf.ps, .locks = idf.wake_locks};
        if (idf.started) {
            idf_radio_stats(s);
        }
        return ESP_OK;
    }
    case IDF_SET_CONFIG: case IDF_GET_CONFIG: case IDF_DISABLE_PMF:
    case IDF_SET_MAC: case IDF_GET_MAC:
    case IDF_SET_PROTOCOL: case IDF_GET_PROTOCOL:
    case IDF_SET_11B:
    case IDF_SET_WIDTH: case IDF_GET_WIDTH:
    case IDF_SET_INACTIVE: case IDF_GET_INACTIVE:
        return configure(cmd);
    case IDF_GET_BAND:
        *(wifi_band_t *)cmd->out = WIFI_BAND_2G;
        return ESP_OK;
    case IDF_GET_BAND_MODE:
        *(wifi_band_mode_t *)cmd->out = WIFI_BAND_MODE_2G_ONLY;
        return ESP_OK;
    case IDF_RSSI_THRESHOLD:
        if (cmd->value < -100 || cmd->value > 0) {
            return ESP_ERR_INVALID_ARG;
        }
        association.threshold = cmd->value;
        association.threshold_pending = true;
        return ESP_OK;
    case IDF_SET_TIMES:
        if (!idf.started) {
            return ESP_ERR_WIFI_NOT_STARTED;
        }
        if (!idf_station()) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (idf.scanning || idf.connecting) {
            return ESP_ERR_INVALID_STATE;
        }
        return idf_scan_defaults(cmd->input, &idf.times);
    case IDF_GET_TIMES:
        if (!idf.started) {
            return ESP_ERR_WIFI_CONN;
        }
        *(wifi_scan_default_params_t *)cmd->out = idf.times;
        return ESP_OK;
    case IDF_SET_PS:
        if (cmd->value < WIFI_PS_NONE || cmd->value > WIFI_PS_MAX_MODEM) {
            return ESP_ERR_INVALID_ARG;
        }
#ifndef CONFIG_CEDARMAC_MODEM_SLEEP
        if (cmd->value != WIFI_PS_NONE) {
            return ESP_ERR_NOT_SUPPORTED;
        }
#endif
        idf.ps = cmd->value;
        return ESP_OK;
    case IDF_GET_PS:
        *(wifi_ps_type_t *)cmd->out = idf.ps;
        return ESP_OK;
#ifndef CONFIG_CEDARMAC_STA_ONLY
    case IDF_WAKE_INTERVAL:
        if (!idf_station()) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (idf.started) {
            esp_err_t result = now_set_interval(cmd->value);
            if (result != ESP_OK) {
                return result;
            }
        }
        idf.wake_interval = cmd->value;
        return ESP_OK;
#endif
    default: break;
    }
    if (!idf.started) {
        switch (cmd->op) {
        case IDF_GET_CHANNEL:
            *(uint8_t *)cmd->out = 0;
            *(wifi_second_chan_t *)cmd->extra = WIFI_SECOND_CHAN_NONE;
            return ESP_OK;
        case IDF_AP_INFO: return ESP_ERR_WIFI_CONN;
#ifndef CONFIG_CEDARMAC_STA_ONLY
        case IDF_ROC: {
            const wifi_roc_req_t *req = cmd->out;
            return req && req->type == WIFI_ROC_CANCEL && req->ifx == WIFI_IF_STA && !req->op_id ?
                   ESP_OK : ESP_ERR_WIFI_NOT_STARTED;
        }
        case IDF_ACTION_TX: {
            const wifi_action_tx_req_t *req = cmd->out;
            return req && req->type == WIFI_OFFCHAN_TX_CANCEL && !req->op_id ?
                   ESP_ERR_INVALID_ARG : ESP_ERR_WIFI_NOT_STARTED;
        }
        case IDF_RAW_TX: {
            const idf_frame_t *frame = cmd->input;
            return frame && (!frame->bytes || frame->len <= 0) ?
                   ESP_ERR_INVALID_ARG : ESP_ERR_WIFI_NOT_STARTED;
        }
#endif
        case IDF_STA_AID:
            *(uint16_t *)cmd->out = 0;
            return ESP_OK;
        case IDF_RSSI: return ESP_FAIL;
        case IDF_CLIENTS: case IDF_CLIENT_AID:
            return idf_ap() ? ESP_ERR_WIFI_CONN : ESP_ERR_WIFI_MODE;
        default: return ESP_ERR_WIFI_NOT_STARTED;
        }
    }
    switch (cmd->op) {
#ifdef CONFIG_CEDARMAC_STA_ONLY
    case IDF_RAW_TX: case IDF_ROC: case IDF_ACTION_TX: case IDF_NOW_CHANNEL:
        return ESP_ERR_NOT_SUPPORTED;
#else
    case IDF_RAW_TX:
        return idf_tx_submit(cmd->role, cmd->input, idf.connected ? association.ap.bssid : NULL);
#endif
    // The original ESP32 has no FTM engine. Match the v6.1.1
    // lifecycle and argument checks without fabricating measurements.
    case IDF_FTM_START:
        return cmd->input ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_INVALID_ARG;
    case IDF_FTM_OFFSET:
        return ESP_ERR_NOT_SUPPORTED;
    case IDF_FTM_END:
        return ESP_OK;
    case IDF_FTM_REPORT:
        return cmd->out ? ESP_OK : ESP_ERR_INVALID_ARG;
    case IDF_DYNAMIC_CS:
        // ESP-IDF accepts the request in other roles too. Do not
        // narrow an AP's receive range based on one station link.
        idf.dynamic_cs = cmd->value && idf.mode == WIFI_MODE_STA;
        if (!idf.dynamic_cs) {
            idf_carrier_reset();
        }
        return ESP_OK;
#ifndef CONFIG_CEDARMAC_STA_ONLY
    case IDF_ROC:
        return idf_visit_roc(cmd->out, idf.connected ? association.ap.bssid : NULL);
    case IDF_ACTION_TX:
        return idf_visit_action(cmd->out, idf.connected ? association.ap.bssid : NULL);
    case IDF_NOW_CHANNEL:
        return idf_visit_now(cmd->input);
#endif
    case IDF_SET_POWER:
        if (cmd->value < 8 || cmd->value > 84) {
            return ESP_ERR_INVALID_ARG;
        }
        idf.tx_power = cmd->value;
        radio_phy_limit(idf.tx_power, idf.country.max_tx_power);
        return ESP_OK;
    case IDF_GET_POWER:
        *(int8_t *)cmd->out = radio_phy_power();
        return ESP_OK;
    // The original ESP32 has one 2.4 GHz PHY.
    case IDF_SET_BAND: return cmd->value == WIFI_BAND_2G ? ESP_OK : ESP_ERR_INVALID_ARG;
    case IDF_SET_BAND_MODE: return cmd->value == WIFI_BAND_MODE_2G_ONLY ? ESP_OK : ESP_ERR_INVALID_ARG;
    case IDF_GET_TSF:
        *(int64_t *)cmd->out = tsf_time(cmd->role);
        return ESP_OK;
#ifdef CONFIG_CEDARMAC_STA_ONLY
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    case IDF_AP_MEASURE:
#endif
    case IDF_AP_BTM: case IDF_AP_FT: case IDF_AP_TRANSITION: case IDF_AP_NEIGHBORS:
    case IDF_AP_SWITCH: case IDF_CLIENTS: case IDF_CLIENT_AID: case IDF_DISCONNECT_CLIENT:
        return ESP_ERR_WIFI_MODE;
#else
    case IDF_AP_BTM:
        return idf_ap() ? idf_ap_btm(cmd->value) : ESP_ERR_WIFI_MODE;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    case IDF_AP_MEASURE:
        return idf_ap() ? idf_ap_measure(cmd->value, cmd->input, cmd->out) : ESP_ERR_WIFI_MODE;
#endif
    case IDF_AP_FT:
        return idf_ap() ? idf_ap_ft(cmd->value, cmd->out) : ESP_ERR_WIFI_MODE;
#endif
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    case IDF_STA_QUALITY:
    case IDF_AP_QUALITY: {
        cedarmac_link_quality_t *out = cmd->out;
        if (cmd->op == IDF_STA_QUALITY) {
            if (!idf_station()) {
                return ESP_ERR_WIFI_MODE;
            }
            if (!idf.connected) {
                return ESP_ERR_WIFI_NOT_CONNECT;
            }
            *out = idf.quality;
            out->rssi_dbm = association.ap.rssi;
        } else {
#ifdef CONFIG_CEDARMAC_STA_ONLY
            return ESP_ERR_WIFI_MODE;
#else
            if (!idf_ap()) {
                return ESP_ERR_WIFI_MODE;
            }
            esp_err_t err = idf_ap_quality(cmd->value, out);
            if (err != ESP_OK) {
                return err;
            }
#endif
        }
        out->channel = idf.home;
        out->noise_time_us = idf.current == idf.home ? idf.noise_time_us : 0;
        out->noise_floor_dbm = out->noise_time_us ? idf.noise_floor_dbm : 0;
        return ESP_OK;
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
    case IDF_AP_PEER_STATS:
        return idf_ap() ? idf_ap_peer_stats(cmd->value, cmd->out) : ESP_ERR_WIFI_MODE;
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    case IDF_VIRTUAL_PEER_STATS:
        return idf_dual_ap() ? idf_virtual_peer_stats(cmd->input, cmd->out) : ESP_ERR_WIFI_MODE;
#endif
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    case IDF_AP_PEER_LIMIT:
        return idf_ap() ? idf_ap_peer_limit(cmd->value, cmd->input) : ESP_ERR_WIFI_MODE;
#endif
#endif
#ifndef CONFIG_CEDARMAC_STA_ONLY
    case IDF_AP_TRANSITION:
        return idf_ap() ? idf_ap_transition(cmd->value, cmd->out) : ESP_ERR_WIFI_MODE;
    case IDF_AP_NEIGHBORS:
        return idf_ap() ? idf_ap_neighbors(cmd->input, cmd->value) : ESP_ERR_WIFI_MODE;
    case IDF_AP_SWITCH:
        if (idf.mode != WIFI_MODE_AP) {
            return ESP_ERR_WIFI_MODE;
        }
        if (idf_dual_ap()) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (!sta_in_channels(idf.channels, cmd->value) || cmd->value == idf.home) {
            return ESP_ERR_INVALID_ARG;
        }
        if (idf.ap_secondary || idf.ap_target || channel_reserved()) {
            return ESP_ERR_WIFI_STATE;
        }
        idf.ap_target = cmd->value;
        return ESP_OK;
#endif
    case IDF_SET_CHANNEL: {
        if (!sta_in_channels(idf.channels, cmd->value)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (*(const wifi_second_chan_t *)cmd->input != WIFI_SECOND_CHAN_NONE) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        // As with ESP-IDF, ESP-NOW peers follow the channel. Never retune
        // under a queued message.
        if (idf.connecting || idf.connected || idf.scanning || idf_ap() || idf.transmitting ||
            idf_visit_busy() || !idf_now_idle()) {
            return ESP_ERR_WIFI_STATE;
        }
        esp_err_t err = idf_radio_tune(cmd->value);
        if (err == ESP_OK) {
            idf.home = idf.current = cmd->value;
#ifndef CONFIG_CEDARMAC_STA_ONLY
            // The caller may send before the radio loop runs again.
            now_home(idf.home, idf_station(), false);
#endif
            announce_home(idf.home, WIFI_SECOND_CHAN_NONE);
        }
        return err;
    }
    case IDF_GET_CHANNEL:
    case IDF_GET_HOME:
        *(uint8_t *)cmd->out = cmd->op == IDF_GET_HOME ? idf.home : idf.current;
        *(wifi_second_chan_t *)cmd->extra = cmd->op == IDF_GET_CHANNEL && idf.current != idf.home ?
            idf_visit_secondary() : idf.connected ? association.ap.second : ap_second();
        return ESP_OK;
#ifndef CONFIG_CEDARMAC_STA_ONLY
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    case IDF_VIRTUAL_CLIENTS:
    case IDF_VIRTUAL_DEAUTH:
        return idf_dual_ap() ? idf_virtual_clients(cmd->out, cmd->input) : ESP_ERR_WIFI_MODE;
#endif
    case IDF_DISCONNECT_CLIENT:
        return idf_ap() ? idf_disconnect_client(cmd->value) : ESP_ERR_WIFI_MODE;
    case IDF_CLIENTS:
    case IDF_CLIENT_AID:
        if (!idf_ap()) {
            return ESP_ERR_WIFI_MODE;
        }
        return cmd->op == IDF_CLIENTS ? idf_clients(cmd->out, NULL, NULL)
                                      : idf_clients(NULL, cmd->input, cmd->out);
#endif
    case IDF_WAKE:
        if (idf.wake_locks == UINT_MAX) {
            return ESP_ERR_WIFI_STATE;
        }
        ++idf.wake_locks;
        return ESP_OK;
    case IDF_RELEASE:
        if (!idf.wake_locks) {
            return ESP_ERR_WIFI_STATE;
        }
        --idf.wake_locks;
        return ESP_OK;
    default: return station_command(cmd);
    }
}
