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
    *r = (sta_rrm_t){.enabled = r->enabled, .report = r->report, .token = r->token};
}

bool sta_rrm_request(station_t *s, int64_t now, bool automatic)
{
    sta_rrm_t *r = &s->rrm;
    if (!r->enabled || !r->supported || !s->submit || r->queued || r->pending ||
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

void sta_rrm_step(station_t *s, int64_t now, bool ready)
{
    sta_rrm_t *r = &s->rrm;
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

void sta_rrm_response(station_t *s, const uint8_t *body, size_t len, int64_t now)
{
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
