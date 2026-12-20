// SPDX-License-Identifier: MIT
#include "dot11.h"
#ifdef CONFIG_CEDARMAC_MBO
#include "ie.h"
#endif
#include <stdlib.h>

enum { QUERY_MS = 1000, REPLY_MS = 300, SURVEY_MS = 8000 };

static void clear(sta_btm_t *b)
{
    free(b->selected.offer);
    *b = (sta_btm_t){.enabled = b->enabled, .supported = b->supported, .sequence = b->sequence};
}

void sta_btm_reset(station_t *s)
{
    clear(&s->btm);
    s->btm.supported = false;
}

static bool available(const station_t *s)
{
    return s->btm.enabled && s->btm.supported && s->submit && s->phase == STA_ASSOCIATED &&
           !s->csa.target && !s->csa.verify_ms;
}

bool sta_btm_query(station_t *s, unsigned reason, const neighbor_list_t *list, int64_t now)
{
    sta_btm_t *b = &s->btm;
    if (!available(s) || reason > 9 || b->phase || s->roam.phase || rrm_busy(&s->rrm) ||
        s->mobility.pinned || s->shared_channel ||
        (list && !neighbors_set(&b->candidates, list->entries, list->count, s->bssid))) {
        return false;
    }
    if (!++b->sequence) {
        ++b->sequence;
    }
    b->token = b->sequence;
    b->reason = reason;
    b->phase = BTM_QUERY;
    b->deadline_ms = now + QUERY_MS;
    return true;
}

#ifdef CONFIG_CEDARMAC_MBO
void sta_mbo_step(station_t *s)
{
    if (!sta_mbo_pending(s) || s->btm.phase || s->roam.phase || rrm_busy(&s->rrm) ||
        s->csa.target || s->csa.verify_ms || s->sa_query.until_ms) {
        return;
    }
    sta_mbo_t *m = &s->mbo;
    uint8_t frame[HEADER + MBO_UPDATE_MAX + STA_FCS];
    uint8_t *p = dot11_start(s, frame, FC_ACTION, 0, s->bssid);
    uint8_t token = m->token + 1;
    if (!token) {
        ++token;
    }
    p += mbo_notify(p, &m->config->channels, token);
    if (dot11_submit_action(s, frame, dot11_end(frame, p))) {
        m->reported = m->config->revision;
        m->token = token;
    }
}
#endif

static void reply(sta_btm_t *b, uint8_t status, int64_t now)
{
    b->status = status;
    b->phase = BTM_REPLY;
    b->deadline_ms = now + REPLY_MS;
}

void sta_btm_request(station_t *s, const uint8_t *p, size_t len, int64_t now)
{
    sta_btm_t *b = &s->btm;
    if (!available(s) || s->roam.phase || len < 7 || len > STA_MAX_TX - HEADER - STA_FCS ||
        p[0] != WNM_ACTION || p[1] != WNM_REQUEST || !p[2] ||
        (b->phase && (b->phase != BTM_WAIT || p[2] != b->token || now >= b->deadline_ms))) {
        return;
    }
    uint8_t mode = p[3];
    size_t pos = 7;
    if (mode & BTM_TERMINATION) {
        if (len - pos < 12 || p[pos] != 4 || p[pos + 1] != 10) {
            return;
        }
        pos += 12;
    }
    if (mode & BTM_ESS_LEAVE) {
        // A session URL is optional information. Never open it.
        if (len == pos || p[pos] > len - pos - 1) {
            return;
        }
        pos += 1u + p[pos];
    }
    neighbor_list_t list;
    if (!neighbors_read(&list, p + pos, len - pos) || (!(mode & BTM_LIST) && list.count)) {
        return;
    }
#ifdef CONFIG_CEDARMAC_MBO
    if (s->mbo.capable) {
        ie_reader_t reader = {p + pos, len - pos};
        const uint8_t *ie;
        mbo_offer_t offer = {0};
        bool found = false;
        while ((ie = ie_next(&reader))) {
            if (mbo_ie(ie)) {
                if (found || !mbo_offer(&offer, ie)) {
                    return;
                }
                found = true;
            }
        }
        if (offer.retry && (mode & BTM_IMMINENT) && !(mode & BTM_TERMINATION)) {
            mbo_config_t *config = s->mbo.config;
            config->blocked_until_ms = offer.delay ? now + offer.delay * 1000 : 0;
            memcpy(config->blocked_bssid, s->bssid, 6);
        }
    }
#endif
    b->token = p[2];
    if (mode & (BTM_ESS_LEAVE | 0xe0) || s->shared_channel || s->mobility.pinned ||
        rrm_busy(&s->rrm) || !s->mobility.tune) {
        reply(b, BTM_DECLINE, now);
        return;
    }
    b->listed = mode & BTM_LIST;
    if ((b->listed && (!list.count || !p[6])) || (!b->listed && (mode & BTM_ABRIDGED))) {
        reply(b, BTM_NO_TARGET, now);
        return;
    }
    // The AP expresses both the candidate lifetime and the disassociation
    // deadline in beacon periods. Neither can extend our own survey limit.
    unsigned periods = b->listed ? p[6] : 0;
    unsigned timer = le16(p + 4);
    if ((mode & BTM_IMMINENT) && timer && (!periods || timer < periods)) {
        periods = timer;
    }
    int64_t duration = periods ? (int64_t)periods * s->beacon_interval_tu * 1024 / 1000 : SURVEY_MS;
    b->valid_ms = now + (duration < SURVEY_MS ? duration : SURVEY_MS);
    b->candidates = list;
    b->phase = BTM_PICK;
}

static bool next_candidate(station_t *s, int64_t now)
{
    sta_btm_t *b = &s->btm;
    if (!b->listed) {
        // Without a list, use normal signal hysteresis for one full survey.
        b->listed = true;
        return sta_roam_start(s, NULL, 0, now);
    }
    cedarmac_neighbor_t *best = NULL;
    unsigned highest = 0;
    for (unsigned i = 0; i < b->candidates.count; ++i) {
        cedarmac_neighbor_t *n = &b->candidates.entries[i];
        unsigned rank = n->has_preference ? n->preference : 1;
#ifdef CONFIG_CEDARMAC_MBO
        if (s->mbo.capable && rank && n->channel <= MBO_CHANNEL_MAX) {
            // Keep the AP's ordering within each local preference class.
            const cedarmac_mbo_channels_t *c = &s->mbo.config->channels;
            if (!(c->reported & (1u << n->channel))) {
                rank += 256;
            } else if (!c->preference[n->channel]) {
                continue;
            } else if (c->preference[n->channel] == 255) {
                rank += 512;
            }
        }
#endif
        if (rank > highest && !same(n->bssid, s->bssid) && !same(n->bssid, s->mac) &&
            sta_channel_allowed(s, n->channel)) {
            highest = rank;
            best = n;
        }
    }
    if (!best) {
        return false;
    }
    best->has_preference = true;
    best->preference = 0; // Each address gets one fresh visit.
    return sta_roam_start(s, best->bssid, 1u << best->channel, now);
}

static bool send_action(station_t *s, bool query)
{
    const sta_btm_t *b = &s->btm;
    uint8_t frame[HEADER + 4 + CEDARMAC_MAX_NEIGHBORS * NEIGHBOR_MAX_LEN + STA_FCS];
    uint8_t *p = dot11_start(s, frame, FC_ACTION, 0, s->bssid);
    *p++ = WNM_ACTION;
    *p++ = query ? WNM_QUERY : WNM_RESPONSE;
    *p++ = b->token;
    if (query) {
        *p++ = b->reason;
        p += neighbors_write(&b->candidates, p);
    } else {
        *p++ = b->status;
        *p++ = 0; // No termination delay requested.
        if (b->status == BTM_ACCEPT) {
            memcpy(p, b->selected.offer + TA, 6);
            p += 6;
        }
#ifdef CONFIG_CEDARMAC_MBO
        else if (s->mbo.capable) {
            p += mbo_transition(p, true);
        }
#endif
    }
    return dot11_submit_action(s, frame, dot11_end(frame, p));
}

void sta_btm_ack(station_t *s, bool acked)
{
    sta_btm_t *b = &s->btm;
    if (b->phase == BTM_ACK) {
        if (acked && b->status == BTM_ACCEPT) {
            b->phase = BTM_MOVE;
        } else {
            clear(b);
        }
    }
}

sta_event_t sta_btm_step(station_t *s, int64_t now, bool available_radio, bool ready)
{
    sta_btm_t *b = &s->btm;
    if (!b->phase || b->phase == BTM_ACK) {
        return STA_IDLE;
    }
    if (!available(s)) {
        if (b->phase == BTM_VERIFY) {
            s->roam.cancel = true;
        }
        clear(b);
        return STA_IDLE;
    }
    if (b->phase == BTM_QUERY || b->phase == BTM_WAIT) {
        if (now >= b->deadline_ms || !available_radio) {
            clear(b);
        } else if (b->phase == BTM_QUERY && ready && send_action(s, true)) {
            b->phase = BTM_WAIT;
            b->deadline_ms = now + QUERY_MS;
        }
        return STA_IDLE;
    }
    if (b->phase == BTM_VERIFY) {
        if (s->roam.phase) {
            s->roam.cancel |= !available_radio || now >= b->valid_ms;
            return STA_IDLE;
        }
        if (b->selected.offer) {
            reply(b, b->selected.cancel ? BTM_DECLINE : BTM_ACCEPT, now);
        } else {
            b->phase = BTM_PICK;
        }
    }
    if (b->phase == BTM_PICK) {
        if (available_radio && now < b->valid_ms && next_candidate(s, now)) {
            b->phase = BTM_VERIFY;
            if (s->roam.expires_ms > b->valid_ms) {
                s->roam.expires_ms = b->valid_ms;
            }
            return STA_IDLE;
        }
        reply(b, available_radio ? BTM_NO_TARGET : BTM_DECLINE, now);
    }
    if (now >= b->deadline_ms) {
        clear(b);
    } else if (b->phase == BTM_REPLY) {
        if (!b->status && (now >= b->valid_ms || now >= b->selected.deadline_ms || !available_radio)) {
            b->status = BTM_NO_TARGET;
        }
        if (ready && send_action(s, false)) {
            b->phase = BTM_ACK;
        }
    } else if (b->phase == BTM_MOVE) {
        if (!available_radio || now >= b->valid_ms || now >= b->selected.deadline_ms) {
            clear(b);
        } else if (ready) {
            // Return to the target only after the old AP acknowledged
            // the acceptance. A lost response leaves the link in place.
            if (s->mobility.tune(b->selected.visiting, true)) {
                sta_event_t event = sta_roam_commit(s, &b->selected, now);
                if (event != STA_IDLE) {
                    return event;
                }
            }
            clear(b);
            if (!s->mobility.tune(s->channel, false)) {
                return sta_link_lost(s, now);
            }
        }
    }
    return STA_IDLE;
}
