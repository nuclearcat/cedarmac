// SPDX-License-Identifier: MIT
#include "idf_scan.h"
#include "idf_country.h"
#include "idf_profile.h"
#include "dot11.h"
#include "ie.h"
#include "join.h"
#include "scan_auth.h"
#include <stdlib.h>
#include <string.h>

static bool valid(const wifi_scan_time_t *t, unsigned home)
{
    return t->active.max && t->passive && t->active.min <= t->active.max &&
           t->active.max <= 1500 && t->passive <= 1500 && home >= 30 && home <= 150;
}

esp_err_t idf_scan_defaults(const wifi_scan_default_params_t *input,
                            wifi_scan_default_params_t *out)
{
    const wifi_scan_default_params_t initial = WIFI_SCAN_PARAMS_DEFAULT_CONFIG();
    wifi_scan_default_params_t next = input ? *input : initial;
    // This bound only applies to scans away from a live home channel.
    // Such scans remain prohibited while connected or serving an AP.
    if (next.max_offchan_duration_ms > 4500) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!next.scan_time.active.max) {
        next.scan_time.active.max = initial.scan_time.active.max;
    }
    if (!next.scan_time.passive) {
        next.scan_time.passive = initial.scan_time.passive;
    }
    if (!next.home_chan_dwell_time) {
        next.home_chan_dwell_time = initial.home_chan_dwell_time;
    }
    if (!valid(&next.scan_time, next.home_chan_dwell_time)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = next;
    return ESP_OK;
}

esp_err_t idf_scan_plan(const wifi_scan_default_params_t *defaults,
                        const wifi_scan_config_t *input, idf_scan_plan_t *plan)
{
    const wifi_scan_config_t all = {0};
    const wifi_scan_config_t *c = input ? input : &all;
    if ((unsigned)c->scan_type > WIFI_SCAN_TYPE_PASSIVE || c->channel > STA_MAX_CHANNEL ||
        (c->bssid && !idf_unicast(c->bssid)) || c->max_scan_ap_num > IDF_SCAN_LIMIT) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t mask = c->channel_bitmap.ghz_2_channels;
    if (c->coex_background_scan || (c->channel_bitmap.ghz_5_channels & ~1u)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (mask & ~0x3ffeu || (mask && c->channel)) {
        return ESP_ERR_INVALID_ARG;
    }
    *plan = (idf_scan_plan_t){
        .channels = c->channel ? 1u << c->channel : (mask ? mask : STA_DEFAULT_CHANNELS),
        .time = c->scan_time, .show_hidden = c->show_hidden,
        .active = c->scan_type == WIFI_SCAN_TYPE_ACTIVE,
        .by_bssid = c->bssid != NULL,
        .capacity = c->max_scan_ap_num ? c->max_scan_ap_num : IDF_SCAN_LIMIT,
        .home_ms = c->home_chan_dwell_time ? c->home_chan_dwell_time : defaults->home_chan_dwell_time,
    };
    if (!plan->time.active.min && !plan->time.active.max) {
        plan->time.active = defaults->scan_time.active;
    }
    if (!plan->time.active.max) {
        plan->time.active.max = defaults->scan_time.active.max;
    }
    if (!plan->time.passive) {
        plan->time.passive = defaults->scan_time.passive;
    }
    if (!valid(&plan->time, plan->home_ms)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (c->ssid) {
        size_t n = strnlen((const char *)c->ssid, sizeof(plan->ssid));
        if (n > STA_MAX_SSID) {
            return ESP_ERR_WIFI_SSID;
        }
        memcpy(plan->ssid, c->ssid, n);
    }
    if (c->bssid) {
        memcpy(plan->bssid, c->bssid, 6);
    }
    return ESP_OK;
}

#ifdef CONFIG_CEDARMAC_MULTI_SCAN
esp_err_t idf_scan_targets(idf_scan_plan_t *p, const cedarmac_scan_ssid_t *targets, size_t count)
{
    if (!targets || !count || count > CEDARMAC_SCAN_MAX_SSIDS || p->ssid[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    for (unsigned i = 0; i < count; ++i) {
        const char *name = targets[i].ssid;
        size_t len = strnlen(name, sizeof(targets[i].ssid));
        if (!len || len > STA_MAX_SSID) {
            return ESP_ERR_WIFI_SSID;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (!strcmp(name, p->names[j])) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        memcpy(p->names[i], name, len + 1);
        p->probes |= targets[i].directed ? 2u << i : 1u;
    }
    p->count = count;
    return ESP_OK;
}

uint8_t idf_scan_probe_bit(const idf_scan_plan_t *p, const uint8_t *ssid)
{
    for (unsigned i = 0; i < p->count; ++i) {
        if (!memcmp(p->names[i], ssid, sizeof(p->names[i]))) {
            unsigned bit = 2u << i;
            return p->probes & bit ? bit : 1u;
        }
    }
    return 0;
}
#endif

esp_err_t idf_scan_begin(idf_scan_t *scan, const idf_scan_plan_t *plan)
{
    wifi_ap_record_t *list = calloc(plan->capacity, sizeof(*list));
    if (!list) {
        return ESP_ERR_NO_MEM;
    }
    idf_scan_clear(scan);
    *scan = (idf_scan_t){.plan = *plan, .list = list};
    return ESP_OK;
}

static void suites(const join_offer_t *ap, wifi_ap_record_t *r)
{
    static const wifi_cipher_type_t cipher[] = {
        [SCAN_NONE] = WIFI_CIPHER_TYPE_NONE, [SCAN_TKIP] = WIFI_CIPHER_TYPE_TKIP,
        [SCAN_CCMP] = WIFI_CIPHER_TYPE_CCMP, [SCAN_TKIP_CCMP] = WIFI_CIPHER_TYPE_TKIP_CCMP,
        [SCAN_OTHER] = WIFI_CIPHER_TYPE_UNKNOWN,
    };
    if (!ap->security.rsn && !ap->security.wpa) {
        r->authmode = ap->privacy ? WIFI_AUTH_WEP : WIFI_AUTH_OPEN;
        if (ap->privacy) {
            r->group_cipher = r->pairwise_cipher = WIFI_CIPHER_TYPE_UNKNOWN;
        }
        return;
    }
    scan_auth_t info;
    r->authmode = WIFI_AUTH_UNKNOWN;
    r->group_cipher = r->pairwise_cipher = WIFI_CIPHER_TYPE_UNKNOWN;
    if (!scan_auth(&ap->security, &info)) {
        return;
    }
    r->pairwise_cipher = cipher[info.pairwise];
    r->group_cipher = cipher[info.group];
    if (info.sae) {
        r->authmode = info.psk ? WIFI_AUTH_WPA2_WPA3_PSK : WIFI_AUTH_WPA3_PSK;
    } else if (info.psk) {
        r->authmode = info.wpa ? WIFI_AUTH_WPA_WPA2_PSK : WIFI_AUTH_WPA2_PSK;
    } else if (info.owe) {
        r->authmode = WIFI_AUTH_OWE;
    } else if (info.enterprise) {
        r->authmode = ap->security.rsn ? WIFI_AUTH_WPA2_ENTERPRISE : WIFI_AUTH_WPA_ENTERPRISE;
    } else if (info.wpa) {
        r->authmode = WIFI_AUTH_WPA_PSK;
    }
}

bool idf_scan_record(const station_t *sta, const uint8_t *f, size_t n, int8_t rssi,
                     wifi_ap_record_t *out)
{
    // FCS is already removed. Share the join parser's tag bounds,
    // duplicate checks, receiver validation and primary channel checks.
    join_offer_t ap;
    if (!f || n < HEADER + 12 || (f[1] & (TO_DS | FROM_DS | MORE_FRAG | PROTECTED | ORDER)) ||
        !join_announcement(sta, f, n, &ap)) {
        return false;
    }
    *out = (wifi_ap_record_t){
        .primary = sta->channel, .rssi = rssi, .bandwidth = WIFI_BW20,
        .phy_11b = !!(ap.rates & 15), .phy_11g = !!(ap.rates & 0xff00),
    };
    memcpy(out->bssid, ap.peer, 6);
    memcpy(out->ssid, ap.name + 2, ap.name[1]);
    suites(&ap, out);
    ie_reader_t ies = {f + HEADER + 12, n - HEADER - 12};
    const uint8_t *ie;
    bool country_seen = false;
    while ((ie = ie_next(&ies))) {
        if (ie[0] == 7) {
            if (country_seen || !idf_country_record(ie + 2, ie[1], sta->channel, &out->country)) {
                out->country = (wifi_country_t){0};
            }
            country_seen = true;
        } else if (ie[0] == 45 && ie[1] == 26) {
            out->phy_11n = 1;
        } else if (ie[0] == 61 && ie[1] == 22) {
            unsigned side = ie[3] & 7;
            if (side == 5 && sta->channel <= 9) {
                out->second = WIFI_SECOND_CHAN_ABOVE;
            } else if (side == 7 && sta->channel >= 5) {
                out->second = WIFI_SECOND_CHAN_BELOW;
            }
        } else if (ie[0] == 221 && ie[1] >= 4 && !memcmp(ie + 2, "\x00\x50\xf2\x04", 4)) {
            out->wps = 1;
        }
    }
    if (out->second) {
        out->bandwidth = WIFI_BW40;
    }
    return true;
}

void idf_scan_add(idf_scan_t *scan, const wifi_ap_record_t *r)
{
    const idf_scan_plan_t *p = &scan->plan;
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    if (p->count && !idf_scan_probe_bit(p, r->ssid)) {
        return;
    }
#endif
    if (!scan->list || !r->primary || r->primary > STA_MAX_CHANNEL ||
        !(p->channels & (1u << r->primary)) || (!p->show_hidden && !r->ssid[0]) ||
        (p->ssid[0] && memcmp(p->ssid, r->ssid, sizeof(p->ssid))) ||
        (p->by_bssid && memcmp(p->bssid, r->bssid, 6))) {
        return;
    }
    wifi_ap_record_t *list = scan->list;
    unsigned i;
    for (i = 0; i < scan->count; ++i) {
        if (!memcmp(list[i].bssid, r->bssid, 6)) {
            // A blank beacon must not erase a name learned from a probe.
            if ((!r->ssid[0] && list[i].ssid[0]) ||
                (list[i].rssi >= r->rssi && (list[i].ssid[0] || !r->ssid[0]))) {
                return;
            }
            --scan->count;
            memmove(&list[i], &list[i + 1], (scan->count - i) * sizeof(*list));
            break;
        }
    }
    for (i = 0; i < scan->count && list[i].rssi >= r->rssi; ++i) {}
    if (i == p->capacity) {
        return;
    }
    if (scan->count < p->capacity) {
        ++scan->count;
    }
    memmove(&list[i + 1], &list[i], (scan->count - i - 1) * sizeof(*list));
    list[i] = *r;
}

// Consuming the public records must leave the application time to choose
// one of them. Explicit clearing also discards any retained announcements.
static void release_list(idf_scan_t *scan)
{
    free(scan->list);
    scan->list = NULL;
    scan->count = 0;
    scan->plan = (idf_scan_plan_t){0};
}

void idf_scan_clear(idf_scan_t *scan)
{
    release_list(scan);
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    idf_scan_forget(scan);
#endif
}

esp_err_t idf_scan_fetch(idf_scan_t *scan, wifi_ap_record_t *out, uint16_t *count)
{
    if (!out || (count && !*count)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (count) {
        if (*count > scan->count) {
            *count = scan->count;
        }
        if (*count) {
            memcpy(out, scan->list, *count * sizeof(*out));
        }
        release_list(scan);
        return ESP_OK;
    }
    if (!scan->count) {
        return ESP_FAIL;
    }
    *out = scan->list[0];
    if (--scan->count) {
        memmove(scan->list, scan->list + 1, scan->count * sizeof(*out));
    } else {
        release_list(scan);
    }
    return ESP_OK;
}
