// SPDX-License-Identifier: MIT
#include "station.h"
#include "dot11.h"
#include "join.h"
#include <stdlib.h>

enum {
    ROAM_COOLDOWN_MS = 30000, ROAM_LIMIT_MS = 8000, HOME_MS = 60,
    ACTIVE_MS = 80, PASSIVE_MS = 160, TARGET_MS = 300, WEAK_BEACONS = 3,
};

void sta_roam_signal(station_t *s, int8_t rssi)
{
    roam_policy_t *p = &s->mobility;
    p->average = p->measured ? (3 * p->average + 4 * rssi) / 4 : 4 * rssi;
    p->measured = true;
    if (p->average >= 4 * p->threshold) {
        p->weak = 0;
    } else if (p->weak < WEAK_BEACONS) {
        ++p->weak;
    }
}

bool sta_roam_automatic(const station_t *s, int64_t now)
{
    const roam_policy_t *p = &s->mobility;
    return p->enabled && !p->pinned && p->weak >= WEAK_BEACONS && now >= p->next_ms &&
           s->phase == STA_ASSOCIATED && !s->shared_channel && !s->btm.phase && !s->roam.phase;
}

void sta_roam_reset(station_t *s)
{
    free(s->roam.offer);
    s->roam = (roam_scan_t){0};
    s->candidates = (sta_candidates_t){0};
}

bool sta_roam_start(station_t *s, const uint8_t *target, uint16_t channels, int64_t now)
{
    roam_policy_t *p = &s->mobility;
    if (s->phase != STA_ASSOCIATED || s->roam.phase != ROAM_IDLE || !s->submit || !p->tune ||
        p->pinned || s->shared_channel || s->csa.target || s->csa.verify_ms ||
        s->rrm.pending || s->rrm.queued || (s->btm.phase && s->btm.phase != BTM_PICK) ||
        now < s->retry_after_ms || now >= s->deadline_ms || (!target && !p->measured) ||
        (target && ((target[0] & 1) || same(target, s->bssid) || same(target, s->mac) ||
                    same(target, (uint8_t[6]){0})))) {
        return false;
    }
    uint16_t allowed = 0;
    for (unsigned channel = 1; channel <= STA_MAX_CHANNEL; ++channel) {
        if (sta_channel_allowed(s, channel)) {
            allowed |= 1u << channel;
        }
    }
    if (!allowed || (channels & ~allowed)) {
        return false;
    }
    sta_roam_reset(s);
    s->roam = (roam_scan_t){
        .phase = ROAM_HOME, .remaining = channels ? channels : allowed,
        .preferred = now < s->rrm.refresh_ms ? s->rrm.channels : 0,
        .minimum = p->average / 4 + p->gain, .directed = target != NULL,
        .deadline_ms = now, .expires_ms = now + ROAM_LIMIT_MS,
    };
    if (target) {
        memcpy(s->roam.target, target, 6);
    }
    p->next_ms = now + ROAM_COOLDOWN_MS;
    p->weak = 0;
    return true;
}

void sta_roam_receive(station_t *s, const uint8_t *f, size_t len, int8_t rssi, int64_t now)
{
    roam_scan_t *r = &s->roam;
    if (r->phase != ROAM_LISTEN || r->cancel || r->offer || now >= r->deadline_ms ||
        len < HEADER || len > STA_MAX_TX - STA_FCS || !f ||
        (f[0] != FC_BEACON && (f[0] != FC_PROBE_RESP || !r->probe)) ||
        (s->mobility.floor && rssi < s->mobility.floor) ||
        (r->directed ? !same(r->target, f + TA) : rssi < r->minimum) ||
        (s->candidates.confirming && !same(s->candidates.list[0].bssid, f + TA))) {
        return;
    }
    join_offer_t ap;
    if (!join_alternative(s, f, len, r->visiting, &ap)) {
        return;
    }
    if (!r->directed && !s->candidates.confirming) {
        sta_rank(&s->candidates, ap.peer, r->visiting, rssi);
        return;
    }
    // Only one allocation per selection. Keep the existing link on
    // memory pressure and never retain a reference into a DMA buffer.
    r->offer = malloc(len);
    if (r->offer) {
        memcpy(r->offer, f, len);
        r->length = len;
        r->rssi = rssi;
    }
}

static uint8_t visit(station_t *s)
{
    roam_scan_t *r = &s->roam;
    if (!r->remaining) {
        return sta_next_candidate(&s->candidates);
    }
    uint16_t choices = r->remaining & (r->preferred | (1u << s->channel));
    if (!choices) {
        choices = r->remaining;
    }
    unsigned ch = (choices & (1u << s->channel)) ? s->channel : 1;
    while (!(choices & (1u << ch))) {
        ++ch;
    }
    r->remaining &= ~(1u << ch);
    return ch;
}

bool sta_roam_null(const station_t *s)
{
    return s->roam.phase == ROAM_BUFFERING || s->roam.phase == ROAM_WAKING;
}

static void at_home(station_t *s, int64_t now)
{
    roam_scan_t *r = &s->roam;
    if (r->cancel || (!r->remaining && !s->candidates.count)) {
        sta_roam_reset(s);
        return;
    }
    r->phase = ROAM_HOME;
    r->deadline_ms = now + HOME_MS;
}

void sta_roam_ack(station_t *s, bool acked, int64_t now)
{
    roam_scan_t *r = &s->roam;
    if (r->phase == ROAM_BUFFERING) {
        // A missing ACK does not prove the AP missed our PM=1 frame.
        // Clear that state on the home channel even if the visit was aborted.
        r->buffered = true;
        r->cancel |= !acked;
        r->phase = r->cancel ? ROAM_WAKE : ROAM_DEPART;
    } else if (r->phase == ROAM_WAKING) {
        r->buffered = false;
        if (!acked && s->btm.phase == BTM_VERIFY) {
            s->btm.selected.cancel = true;
            s->btm.valid_ms = now;
        }
        r->cancel |= !acked;
        at_home(s, now);
    }
}

static bool send_null(station_t *s, bool buffer)
{
    uint8_t frame[HEADER + STA_FCS] = {0};
    size_t len = sta_null_data(s, frame, buffer);
    return len && s->submit(frame, len);
}

sta_event_t sta_roam_commit(station_t *s, roam_scan_t *visit, int64_t now)
{
    // sta_reassociate retires the survey together with the previous link.
    roam_scan_t selected = *visit;
    visit->offer = NULL;
    sta_event_t e = sta_reassociate(s, selected.offer, selected.length, selected.visiting, now);
    if (e == STA_FOUND) {
        sta_roam_signal(s, selected.rssi);
        if (s->mobility.selected) {
            s->mobility.selected(selected.offer, selected.length, selected.rssi);
        }
    }
    free(selected.offer);
    return e;
}

sta_event_t sta_roam_step(station_t *s, int64_t now, bool ready)
{
    roam_scan_t *r = &s->roam;
    if (r->phase == ROAM_IDLE || sta_roam_null(s)) {
        return STA_IDLE;
    }
    r->cancel |= now >= r->expires_ms || s->csa.target || s->csa.verify_ms;
    if (r->phase == ROAM_HOME && r->cancel) {
        sta_roam_reset(s);
        return STA_IDLE;
    }
    if (!ready) {
        return STA_IDLE;
    }
    if (r->phase == ROAM_HOME && now >= r->deadline_ms) {
        r->visiting = visit(s);
        if (!r->visiting) {
            sta_roam_reset(s);
            return STA_IDLE;
        }
        if (r->visiting != s->channel) {
            if (send_null(s, true)) {
                r->phase = ROAM_BUFFERING;
            } else {
                sta_roam_reset(s);
            }
            return STA_IDLE;
        }
        r->phase = ROAM_DEPART;
    }
    if (r->phase == ROAM_DEPART) {
        if (r->cancel || !s->mobility.tune(r->visiting, true)) {
            r->cancel = true;
            r->phase = ROAM_WAKE;
        } else {
            r->phase = ROAM_LISTEN;
            r->probe = join_probe(s, r->visiting);
            r->deadline_ms = now + (r->directed ? TARGET_MS : r->probe ? ACTIVE_MS : PASSIVE_MS);
            return STA_IDLE;
        }
    }
    if (r->phase == ROAM_LISTEN) {
        if (!r->cancel && r->offer && now < r->deadline_ms) {
            if (s->btm.phase == BTM_VERIFY) {
                s->btm.selected = *r;
                s->btm.selected.deadline_ms = now + TARGET_MS;
                r->offer = NULL;
            } else {
                sta_event_t e = sta_roam_commit(s, r, now);
                if (e != STA_IDLE) {
                    return e;
                }
            }
            r->cancel = true;
        }
        if (!r->cancel && now < r->deadline_ms) {
            return STA_IDLE;
        }
        if (!s->mobility.tune(s->channel, false)) {
            return sta_link_lost(s, now);
        }
        free(r->offer);
        r->offer = NULL;
        r->phase = ROAM_WAKE;
    }
    if (r->phase == ROAM_WAKE) {
        if (!r->buffered) {
            at_home(s, now);
        } else if (send_null(s, false)) {
            r->phase = ROAM_WAKING;
        } else if (now >= r->expires_ms) {
            return sta_link_lost(s, now);
        }
    }
    return STA_IDLE;
}
