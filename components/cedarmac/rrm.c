// SPDX-License-Identifier: MIT
#include "dot11.h"

enum { REQUEST_TIMEOUT_MS = 1000, HINT_LIFETIME_MS = 30000 };

// Finish exactly once, including a timeout while waiting for the radio
// to wake up. Preserve the dialog counter across association changes.
static void finish(sta_rrm_t *r, const uint8_t *report, size_t len)
{
    bool notify = (r->queued || r->pending) && !r->automatic;
    r->queued = r->pending = r->automatic = false;
    if (notify && r->report) {
        r->report(report, len);
    }
}

void sta_rrm_reset(station_t *s)
{
    sta_rrm_t *r = &s->rrm;
    finish(r, NULL, 0);
    *r = (sta_rrm_t){
        .enabled = r->enabled, .report = r->report, .token = r->token,
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
        .power_quarter_dbm = r->power_quarter_dbm,
#endif
    };
}

bool sta_rrm_request(station_t *s, int64_t now, bool automatic)
{
    sta_rrm_t *r = &s->rrm;
    if (!r->enabled || !r->supported || !s->submit || rrm_busy(r) ||
        s->phase != STA_ASSOCIATED || s->roam.phase || s->btm.phase || s->csa.target || s->csa.verify_ms ||
        !s->ssid_len || s->ssid_len > STA_MAX_SSID || (automatic && now < r->refresh_ms)) {
        return false;
    }
    r->queued = true;
    r->automatic = automatic;
    r->deadline_ms = now + REQUEST_TIMEOUT_MS;
    r->refresh_ms = now + HINT_LIFETIME_MS;
    r->channels = 0;
    if (!++r->token) {
        ++r->token;
    }
    return true;
}

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
void sta_rrm_beacon(station_t *s, uint64_t tsf, int8_t rssi, int64_t now)
{
    sta_rrm_t *r = &s->rrm;
    if (!r->capable || rssi >= 0) {
        return;
    }
    r->channel = s->channel;
    r->beacon_tsf = tsf;
    r->seen_ms = now;
    r->rcpi = measurement_rcpi(rssi);
    if (r->measure.type == CEDARMAC_MEASURE_PASSIVE && !r->fresh &&
        now >= r->begin_ms && now < r->deadline_ms) {
        // Freeze the first in-window sample even if TX stays busy.
        uint64_t elapsed = (now - r->begin_ms) * 1000;
        r->start_tsf = tsf > elapsed ? tsf - elapsed : 0;
        r->parent_tsf = tsf;
        r->passive_rcpi = r->rcpi;
        r->fresh = true;
    }
}

static void measure_request(station_t *s, const uint8_t *body, size_t len, int64_t now, int8_t rssi)
{
    sta_rrm_t *r = &s->rrm;
    measurement_request_t request;
    if (!r->capable || !s->submit || rrm_busy(r) || s->roam.phase || s->btm.phase ||
        s->csa.target || s->csa.verify_ms ||
        !measurement_parse(&request, body, len, s->bssid, s->channel, s->ssid, s->ssid_len) ||
        (request.type == CEDARMAC_MEASURE_LINK && !r->power_quarter_dbm)) {
        return;
    }
    r->measure = request;
    r->request_rssi = rssi;
    r->fresh = false;
    r->begin_ms = r->deadline_ms = now;
    if (request.type == CEDARMAC_MEASURE_PASSIVE && !request.reject) {
        r->deadline_ms += (request.duration_tu * 1024 + 999) / 1000;
    }
}

static void measure_step(station_t *s, int64_t now, bool ready)
{
    sta_rrm_t *r = &s->rrm;
    measurement_request_t *req = &r->measure;
    if (s->phase != STA_ASSOCIATED || s->csa.target || now >= r->deadline_ms + REQUEST_TIMEOUT_MS) {
        *req = (measurement_request_t){0};
        return;
    }
    if (now < r->deadline_ms || !ready) {
        return;
    }
    cedarmac_measurement_t sample = {.rsni = 255};
    bool valid;
    if (req->type == CEDARMAC_MEASURE_LINK) {
        sample.tx_power_dbm = r->power_quarter_dbm() / 4;
        // Match ESP-IDF's link margin reference of -96 dBm.
        sample.margin_db = r->request_rssi < 0 ? r->request_rssi + 96 : 0;
        sample.rcpi = measurement_rcpi(r->request_rssi);
        valid = true;
    } else {
        bool passive = req->type == CEDARMAC_MEASURE_PASSIVE;
        valid = passive ? r->fresh : r->channel == s->channel && now >= r->seen_ms &&
                                    now - r->seen_ms < 3 * s->beacon_interval_tu * 1024 / 1000;
        sample.channel = s->channel;
        sample.phy = s->ht.mcs ? 7 : 6; // HT or ERP
        sample.rcpi = r->rcpi;
        sample.parent_tsf = r->beacon_tsf;
        if (passive && valid) {
            sample.start_tsf = r->start_tsf;
            sample.rcpi = r->passive_rcpi;
            sample.parent_tsf = r->parent_tsf;
            sample.duration_tu = req->duration_tu;
        }
        memcpy(sample.bssid, s->bssid, 6);
    }
    uint8_t f[HEADER + RM_REPORT_MAX + STA_FCS];
    uint8_t *body = dot11_start(s, f, FC_ACTION, 0, s->bssid);
    size_t n = measurement_reply(body, req, valid ? &sample : NULL);
    if (dot11_submit_action(s, f, dot11_end(f, body + n))) {
        *req = (measurement_request_t){0};
    }
}
#endif

void sta_rrm_step(station_t *s, int64_t now, bool ready)
{
    sta_rrm_t *r = &s->rrm;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    if (r->measure.type) {
        measure_step(s, now, ready);
        return;
    }
#endif
    if (!r->queued && !r->pending) {
        return;
    }
    if (now >= r->deadline_ms || s->csa.target || s->phase != STA_ASSOCIATED) {
        finish(r, NULL, 0);
    } else if (r->queued && ready) {
        uint8_t f[HEADER + 5 + STA_MAX_SSID + STA_FCS];
        uint8_t *p = dot11_start(s, f, FC_ACTION, 0, s->bssid);
        *p++ = RM_ACTION;
        *p++ = RM_REQUEST;
        *p++ = r->token;
        *p++ = 0; // Request neighbors in the current ESS.
        *p++ = s->ssid_len;
        memcpy(p, s->ssid, s->ssid_len);
        if (dot11_submit_action(s, f, dot11_end(f, p + s->ssid_len))) {
            r->queued = false;
            r->pending = true;
            r->deadline_ms = now + REQUEST_TIMEOUT_MS;
        }
    }
}

void sta_rrm_response(station_t *s, const uint8_t *body, size_t len, int64_t now, int8_t rssi)
{
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    if (len >= 2 && body[1] != RM_RESPONSE) {
        measure_request(s, body, len, now, rssi);
        return;
    }
#else
    (void)rssi;
#endif
    sta_rrm_t *r = &s->rrm;
    neighbor_list_t list;
    if (!r->pending || now >= r->deadline_ms || len < 3 || len > STA_MAX_TX - HEADER - STA_FCS ||
        body[0] != RM_ACTION || body[1] != RM_RESPONSE || body[2] != r->token ||
        !neighbors_read(&list, body + 3, len - 3)) {
        return;
    }
    for (unsigned i = 0; i < list.count; ++i) {
        const cedarmac_neighbor_t *n = &list.entries[i];
        if (!same(n->bssid, s->mac) && !same(n->bssid, s->bssid) &&
            sta_channel_allowed(s, n->channel) && (!n->has_preference || n->preference)) {
            r->channels |= 1u << n->channel;
        }
    }
    r->refresh_ms = now + HINT_LIFETIME_MS;
    finish(r, body + 2, len - 2);
}
