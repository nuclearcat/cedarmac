// SPDX-License-Identifier: MIT
#include "station.h"
#include "dot11.h"
#include "join.h"
#include "ie.h"
#include "tx_control.h"

#include <stdlib.h>
#include <string.h>

enum {
    RESPONSE_MS = 500, REQUEST_LIMIT = 4,
    KEY_MS = 12000, REJECT_MS = 2000, KEY_RETRY_MS = 5000,
    SCAN_MIN_MS = 1000, SCAN_MAX_MS = 8000,
    HT_COOLDOWN_MS = 60000,
    AP_CHECK_MS = 3000,
};

static bool release_mpdu(void *ctx, const rx_mpdu_t *frame, int64_t now);

bool sta_init(station_t *s, const uint8_t mac[6], const char *ssid, unsigned channel)
{
    if (!s || !mac || !ssid || !ssid[0] || channel > STA_MAX_CHANNEL ||
        (mac[0] & 1) || same(mac, (const uint8_t[6]){0})) {
        return false;
    }
    size_t n = strnlen(ssid, STA_MAX_SSID + 1);
    if (n > STA_MAX_SSID) {
        return false;
    }
    memset(s, 0, sizeof(*s));
    memcpy(s->mac, mac, sizeof(s->mac));
    memcpy(s->ssid, ssid, n);
    s->ssid_len = n;
    s->configured_channel = channel;
    s->listen_interval = STA_DEFAULT_LISTEN_INTERVAL;
    s->inactive_ms = STA_LINK_TIMEOUT_MS;
#ifdef CONFIG_CEDARMAC_FRAGMENT_THRESHOLD
    s->fragment_threshold = CONFIG_CEDARMAC_FRAGMENT_THRESHOLD;
#endif
    s->mobility.gain = 8;
    s->mobility.threshold = -75;
    s->next_channel = channel ? channel : 1;
    s->phase = STA_SCANNING;
    return true;
}

bool sta_share_channel(station_t *s, uint8_t channel)
{
    if (!s || !sta_in_channels(s->channels ? s->channels : STA_DEFAULT_CHANNELS, channel) ||
        s->ht.secondary ||
        (s->channel && s->channel != channel)) {
        return false;
    }
    s->configured_channel = s->next_channel = channel;
    s->shared_channel = true;
    s->scan_fallback = s->allow_ht40 = false;
    sta_set_scan_sleep(s, false);
    return true;
}

bool sta_secure(station_t *s, personal_mode_t mode, const uint8_t pmk[32], sta_submit_t submit)
{
    if (!s || !submit || s->phase != STA_SCANNING || s->security) {
        return false;
    }
    personal_t *session = personal_create(mode, pmk, s->ft_enabled, dot11_eapol, s);
    if (!session) {
        return false;
    }
    s->security = session;
#ifdef CONFIG_CEDARMAC_WDS
    if (s->wds) {
        personal_require_ccmp(session);
    }
#endif
    s->submit = submit;
    return true;
}

static void select_network(station_t *s, unsigned index)
{
    const sta_network_t *p = s->networks.list + index;
    s->networks.index = index;
    s->ssid_len = strlen(p->ssid);
    memset(s->ssid, 0, sizeof(s->ssid));
    memcpy(s->ssid, p->ssid, s->ssid_len);
    if (!s->shared_channel) {
        uint8_t channel = p->channel;
        if (s->networks.apsta && channel > STA_SCAN_CHANNELS) {
            channel = 0;
        }
        s->configured_channel = channel;
        s->scan_fallback = channel && s->networks.fallback;
    }
    s->channel = 0;
    s->next_channel = s->configured_channel ? s->configured_channel : 1;
    s->probe_sent = s->joined_by_probe = false;
    s->candidates = (sta_candidates_t){0};
    personal_select(s->security, p->mode, p->pmk);
}

bool sta_saved(station_t *s, const sta_network_t *list, size_t count, bool fallback, bool apsta)
{
    if (!s || s->channel || !list || !count || count > STA_MAX_NETWORKS) {
        return false;
    }
    for (unsigned i = 0; i < count; ++i) {
        const sta_network_t *p = &list[i];
        if (!p->ssid || !p->ssid[0] || strnlen(p->ssid, STA_MAX_SSID + 1) > STA_MAX_SSID ||
            p->channel > STA_MAX_CHANNEL || !p->pmk ||
            (apsta && !s->shared_channel && !fallback && p->channel > STA_SCAN_CHANNELS) ||
            (p->mode != PERSONAL_WPA2 && p->mode != PERSONAL_WPA)) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (!strcmp(p->ssid, list[j].ssid)) {
                return false;
            }
        }
    }
    if (!sta_secure(s, list->mode, list->pmk, s->submit)) {
        return false;
    }
    s->networks = (sta_networks_t){
        .list = list, .count = count, .fallback = fallback, .apsta = apsta,
    };
    select_network(s, 0);
    return true;
}

// Give the last working profile one immediate pass after link loss.
// Then try all other profiles once in priority order before sleeping.
static bool next_network(station_t *s)
{
    sta_networks_t *saved = &s->networks;
    if (saved->count < 2) {
        return false;
    }
    saved->tried |= 1u << saved->index;
    for (unsigned i = 0; i < saved->count; ++i) {
        if (!(saved->tried & (1u << i))) {
            select_network(s, i);
            return true;
        }
    }
    saved->tried = 0;
    select_network(s, 0);
    return false;
}

static rx_ba_t *rx_ba(station_t *sta, uint8_t tid)
{
    return rx_ba_find(sta->ba, STA_RX_AGREEMENTS, 0, tid);
}

static void stop_ba(station_t *sta)
{
    for (unsigned i = 0; i < STA_RX_AGREEMENTS; ++i) {
        rx_ba_clear(&sta->ba[i], sta->configure_ba);
    }
}

static void delba(station_t *sta, uint8_t tid, bool initiator, uint8_t reason)
{
    uint8_t del[HEADER + 6 + STA_FCS] = {0};
    dot11_start(sta, del, FC_ACTION, 0, sta->bssid);
    del[24] = 3;
    del[25] = 2;
    del[27] = (tid << 4) | (initiator ? 8 : 0);
    del[28] = reason;
    dot11_submit_action(sta, del, sizeof(del));
}

bool sta_start_tx_ba(station_t *sta, uint8_t tid, uint16_t seq, int64_t now)
{
    // Only one pending exchange can occupy the control queue. Previously
    // accepted TIDs retain their windows while this request is pending.
    if (tid >= STA_TX_TIDS || seq > 4095 || !sta->submit ||
        sta->phase != STA_ASSOCIATED || !sta->ht.mcs || sta_tx_ba_waiting(sta)) {
        return false;
    }
    tx_ba_t *tx = &sta->tx_ba[tid];
    if (tx->state != BA_IDLE) {
        return false;
    }
    uint8_t req[HEADER + 9 + STA_FCS] = {0};
    dot11_start(sta, req, FC_ACTION, 0, sta->bssid);
    tx_ba_t pending = tx_ba_request(tx, tid, seq, req + HEADER, now);
    if (!dot11_submit_action(sta, req, sizeof(req))) {
        return false;
    }
    *tx = pending;
    return true;
}

void sta_stop_tx_ba(station_t *sta, uint8_t tid)
{
    if (tid < STA_TX_TIDS && tx_ba_stop(&sta->tx_ba[tid])) {
        delba(sta, tid, true, 37); // STA leaving the agreement
    }
}

void sta_set_inactive(station_t *sta, uint16_t seconds)
{
    uint32_t limit = seconds ? (uint32_t)seconds * 1000 : STA_LINK_TIMEOUT_MS;
    if (sta->phase == STA_ASSOCIATED) {
        sta->deadline_ms += (int64_t)limit - sta->inactive_ms;
    }
    sta->inactive_ms = limit;
}

static void discard_key_reply(station_t *s)
{
    free(s->key_reply.frame);
    s->key_reply = (sta_key_reply_t){0};
}

void sta_deinit(station_t *sta)
{
#ifdef CONFIG_CEDARMAC_FRAGMENT
    fragment_clear(&sta->fragment);
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    fragment_tx_clear(&sta->tx_fragment);
#endif
    discard_key_reply(sta);
    sta_rrm_reset(sta);
    sta_btm_reset(sta);
    sta_roam_reset(sta);
    stop_ba(sta);
    personal_destroy(sta->security);
    *sta = (station_t){0};
}

static void poll_agreements(station_t *sta, int64_t now)
{
    for (unsigned tid = 0; tid < STA_TX_TIDS; ++tid) {
        if (tx_ba_poll(&sta->tx_ba[tid], now)) {
            delba(sta, tid, true, 39);
        }
    }
    for (unsigned i = 0; i < STA_RX_AGREEMENTS; ++i) {
        rx_ba_t *ba = &sta->ba[i];
        if (rx_ba_poll(ba, now)) {
            rx_ba_finish(ba, sta->configure_ba, now);
            delba(sta, ba->tid, false, 39);
        }
    }
}

void sta_set_scan_sleep(station_t *s, bool enabled)
{
    s->scan_sleep = enabled;
    if (!enabled) {
        s->scan_backoff_ms = 0;
        if (s->phase == STA_SCAN_WAIT) {
            s->phase = STA_SCANNING;
            s->deadline_ms = 0;
        }
    }
}

static void scan_wait(station_t *s, int64_t now)
{
    unsigned delay = s->scan_backoff_ms ? 2u * s->scan_backoff_ms : SCAN_MIN_MS;
    s->scan_backoff_ms = delay > SCAN_MAX_MS ? SCAN_MAX_MS : delay;
    s->phase = STA_SCAN_WAIT;
    s->channel = 0;
    s->probe_sent = false;
    s->deadline_ms = now + s->scan_backoff_ms;
    // Rejection, key failure and TKIP countermeasures are independent
    // lower bounds. Never shorten them to the scan backoff cap.
    if (s->deadline_ms < s->retry_after_ms) {
        s->deadline_ms = s->retry_after_ms;
    }
}

static void retire_peer(station_t *s, bool keep_candidates)
{
    // RX can still contain frames from the old link. Only STA_TUNE
    // opens a new scan dwell, even if it reuses the same primary.
    s->channel = 0;
    ++s->tx_epoch;
#ifdef CONFIG_CEDARMAC_FRAGMENT
    fragment_clear(&s->fragment);
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    fragment_tx_clear(&s->tx_fragment);
#endif
    discard_key_reply(s);
    sta_rrm_reset(s);
#ifdef CONFIG_CEDARMAC_MBO
    s->mbo.capable = false;
#endif
    s->sa_query = (sa_query_t){0};
    s->ap_clock = 0;
    s->ap_check_ms = 0;
    sta_btm_reset(s);
    // An initial join and a roaming survey share the shortlist. Only
    // the initial join can continue using it across a failed attempt.
    if (!keep_candidates) {
        sta_roam_reset(s);
    }
    s->mobility.measured = false;
    s->mobility.weak = 0;
    s->csa = (channel_switch_t){0};
    stop_ba(s);
    for (unsigned tid = 0; tid < STA_TX_TIDS; ++tid) {
        s->tx_ba[tid] = (tx_ba_t){.token = s->tx_ba[tid].token};
    }
    s->ht = (ht_link_t){0};
    s->aid = 0;
    s->beacon_interval_tu = 0;
    s->probe_sent = false;
    s->joined_by_probe = false;
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    s->directed_result = false;
#endif
    s->supported_rates = 0;
    s->rate = s->disable_11b ? TX_OFDM_6 : TX_CCK_1;
    memset(s->bssid, 0, sizeof(s->bssid));
    s->reassociating = false;
    memset(s->previous_ap, 0, sizeof(s->previous_ap));
    s->phase = STA_SCANNING;
    s->fast_transition = false;
    s->attempts = 0;
}

static sta_event_t leave(station_t *s, sta_event_t cause, uint16_t reason, int64_t now)
{
    bool lost_link = s->phase == STA_ASSOCIATED && cause == STA_DISCONNECTED;
    bool retry_join = s->try_candidates && s->candidates.confirming &&
                      s->phase >= STA_AUTHENTICATING && s->phase <= STA_SECURING &&
                      !s->reassociating && s->roam.phase == ROAM_IDLE;
    int64_t retry = now;
    if (cause == STA_KEY_FAILED) {
        retry += KEY_RETRY_MS;
        if (s->security && personal_blocked_until(s->security) > retry) {
            retry = personal_blocked_until(s->security);
        }
    } else if (cause == STA_REJECTED) {
        retry += REJECT_MS;
    }

    // A failed wide link first falls back to its primary. A failed HT20
    // association can retry at legacy rates with the same security policy.
    if (s->ht.secondary && s->phase != STA_AUTHENTICATING) {
        s->ht20_until_ms = now + HT_COOLDOWN_MS;
    } else if (s->ht.mcs && s->phase == STA_ASSOCIATING) {
        s->legacy_until_ms = now + HT_COOLDOWN_MS;
    }
    if (s->scan_fallback && s->channel) {
        s->next_channel = s->channel;
    }
    retire_peer(s, retry_join);
    personal_reset(s->security);
    s->reason = reason;
    s->retry_after_ms = retry;
    s->deadline_ms = now;
    if (retry_join) {
        if (s->retries_left) {
            --s->retries_left;
        } else if (sta_next_candidate(&s->candidates)) {
            s->retries_left = s->failure_retry_cnt;
        }
        if (s->candidates.confirming) {
            // Release the previous peer first. No reception is accepted
            // until the retry delay expires and a new dwell opens.
            s->confirm_pending = true;
            s->deadline_ms = retry;
            return STA_RETRY_JOIN;
        }
    }
    // Give an established link one immediate recovery pass. A failed
    // join counts even when a visible AP keeps answering our probes.
    if (!lost_link) {
        bool another = next_network(s);
        if (s->scan_sleep && !another) {
            scan_wait(s, now);
        } else if (s->networks.count > 1 && retry > now) {
            if (s->scan_sleep) {
                s->phase = STA_SCAN_WAIT;
            }
            s->deadline_ms = retry;
        }
    }
    return cause;
}

sta_event_t sta_link_lost(station_t *s, int64_t now)
{
    return leave(s, STA_DISCONNECTED, 0, now);
}

static sta_event_t connected(station_t *s, int64_t now)
{
    s->candidates = (sta_candidates_t){0};
    s->retries_left = 0;
    personal_save_sae(s->security, s->mac, s->ssid, s->ssid_len);
    memset(s->last_seq, 0xff, sizeof(s->last_seq));
    s->phase = STA_ASSOCIATED;
    if (s->mobility.next_ms < now + 5000) {
        s->mobility.next_ms = now + 5000;
    }
    s->reassociating = false;
    s->networks.tried = 0;
    s->scan_backoff_ms = 0;
    s->deadline_ms = now + s->inactive_ms;
    return STA_CONNECTED;
}

#ifdef CEDARMAC_SAVED_SCAN
static uint16_t saved_channels(const station_t *s, unsigned i)
{
    const sta_networks_t *saved = &s->networks;
    if (saved->tried & (1u << i)) {
        return 0;
    }
    if (s->shared_channel) {
        return 1u << s->configured_channel;
    }
    unsigned hint = saved->list[i].channel;
    if (!hint || (saved->apsta && hint > STA_SCAN_CHANNELS)) {
        return STA_DEFAULT_CHANNELS;
    }
    return (1u << hint) | (saved->fallback ? STA_DEFAULT_CHANNELS : 0);
}

static void saved_begin(station_t *s)
{
    sta_networks_t *saved = &s->networks;
    memset(&saved->batch, 0, sizeof(saved->batch));
    for (unsigned i = 0; i < saved->count; ++i) {
        saved->batch.channels |= saved_channels(s, i);
    }
    // A channel switch on the previous link can leave the next pass
    // pointing outside the union. The wrap point must be reachable.
    if (!sta_in_channels(saved->batch.channels, s->next_channel)) {
        s->next_channel = __builtin_ctz(saved->batch.channels);
    }
}

static void saved_visit(station_t *s)
{
    sta_networks_t *saved = &s->networks;
    saved->batch.eligible = 0;
    for (unsigned i = 0; i < saved->count; ++i) {
        if (sta_in_channels(saved_channels(s, i), s->channel)) {
            saved->batch.eligible |= 1u << i;
        }
    }
    saved->batch.pending = s->scan_mode == STA_SCAN_DIRECTED && s->channel <= STA_SCAN_CHANNELS ?
                           saved->batch.eligible : 0;
}

// Preserve the current profile's normal first-match or strongest-AP
// policy. Other profiles keep only BSSID, channel and signal until a
// fresh, single-profile confirmation with the selected credentials.
static bool saved_current(station_t *s, const uint8_t *f, size_t len, int8_t rssi)
{
    sta_networks_t *saved = &s->networks;
    join_offer_t ap;
    if (!join_announcement(s, f, len, &ap) || !ap.name[1] || !ap.privacy ||
        !ap.interval || !ap.rates) {
        return false;
    }
    unsigned eligible = saved->batch.eligible;
    if (f[0] == FC_PROBE_RESP) {
        eligible &= ~saved->batch.pending;
    }
    while (eligible) {
        unsigned i = __builtin_ctz(eligible);
        eligible &= eligible - 1;
        const sta_network_t *entry = &saved->list[i];
        if (strlen(entry->ssid) != ap.name[1] || memcmp(entry->ssid, ap.name + 2, ap.name[1])) {
            continue;
        }
        if (i == saved->index) {
            return true;
        }
        if (personal_saved_compatible(s->security, entry->mode, &ap.security)) {
            sta_rank(&saved->batch.reserve[i], ap.peer, s->channel, s->strongest ? rssi : 0);
        }
        break;
    }
    return false;
}
#endif

static uint8_t following_channel(const station_t *s)
{
#ifdef CEDARMAC_SAVED_SCAN
    if (s->networks.count > 1) {
        unsigned mask = s->networks.batch.channels;
        unsigned higher = mask & ~((1u << (s->channel + 1)) - 1u);
        return __builtin_ctz(higher ? higher : mask);
    }
#endif
    if (s->configured_channel && !s->scan_fallback) {
        return s->configured_channel;
    }
    uint16_t allowed = s->channels;
    if (!allowed) {
        allowed = STA_DEFAULT_CHANNELS;
        if (s->configured_channel) {
            allowed |= 1u << s->configured_channel;
        }
    }
    unsigned following = allowed & ~((1u << (s->channel + 1)) - 1u);
    return __builtin_ctz(following ? following : allowed);
}

bool sta_channel_allowed(const station_t *s, uint8_t channel)
{
    if (!channel || channel > STA_MAX_CHANNEL || (s->channels && !sta_in_channels(s->channels, channel))) {
        return false;
    }
    if (s->shared_channel || (s->configured_channel && !s->scan_fallback)) {
        return channel == s->configured_channel;
    }
    return s->channels || channel <= STA_SCAN_CHANNELS || channel == s->configured_channel;
}

static void announce(station_t *s, const uint8_t *f, size_t len, int64_t now)
{
    channel_switch_t next;
    if (s->phase != STA_ASSOCIATED || s->shared_channel || s->csa.verify_ms ||
        !channel_announcement(&next, f + HEADER, len - HEADER, f[0] == FC_BEACON,
                              s->beacon_interval_tu, now) ||
        next.target == s->channel || !sta_channel_allowed(s, next.target)) {
        return;
    }
    if (s->csa.target) {
        if (next.target != s->csa.target) {
            return;
        }
        // Repeated announcements cannot postpone the switch or end
        // a quiet period early. A count of zero can bring it forward.
        next.quiet |= s->csa.quiet;
        if (next.due_ms > s->csa.due_ms) {
            next.due_ms = s->csa.due_ms;
        }
    }
    s->csa = next;
}

bool sta_tx_paused(const station_t *s, int64_t now)
{
    return s->csa.verify_ms || (s->csa.target && (s->csa.quiet || now >= s->csa.due_ms));
}

sta_event_t sta_switched(station_t *s, bool tuned, int64_t now)
{
    if (s->phase != STA_ASSOCIATED || !s->csa.target || now < s->csa.due_ms) {
        return STA_IDLE;
    }
    if (!tuned) {
        return leave(s, STA_DISCONNECTED, 0, now);
    }
    s->channel = s->next_channel = s->csa.target;
    // Preserve AID, replay windows, key material and packet numbers.
    // A new primary alone is insufficient to authorize a secondary.
    s->ht.secondary = 0;
    s->ht.short40 = false;
    int64_t grace = (s->beacon_interval_tu * 4096u + 999) / 1000;
    if (grace < 500) {
        grace = 500;
    }
    s->csa = (channel_switch_t){.verify_ms = now + grace};
    return STA_IDLE;
}

bool sta_pass_complete(const station_t *s, int64_t now)
{
    if (s->phase != STA_SCANNING || !s->channel || now < s->deadline_ms) {
        return false;
    }
    return s->candidates.confirming ? s->candidates.count <= 1 :
           s->next_channel == s->scan_first_channel && !s->candidates.count;
}

static void query_action(station_t *s, int64_t now, const uint8_t *body, size_t len)
{
    uint8_t f[HEADER + 4 + STA_FCS] = {0};
    uint8_t *out = dot11_start(s, f, FC_ACTION, 0, s->bssid);
    if (body ? sa_query_reply(&s->sa_query, now, body, len, out) :
               sa_query_request(&s->sa_query, now, out)) {
        dot11_submit_action(s, f, sizeof(f));
    }
}

static void request_phase(station_t *s, sta_phase_t phase, int64_t now)
{
    s->phase = phase;
    s->deadline_ms = now;
    s->attempts = 0;
    s->reason = 0;
    s->retrying_sae = false;
}

static bool restart_sae(station_t *s, int64_t now)
{
    if (!personal_retry_sae(s->security, s->mac, s->ssid, s->ssid_len)) {
        return false;
    }
    request_phase(s, STA_AUTHENTICATING, now);
    s->retrying_sae = true;
    return true;
}

static sta_event_t confirm_candidate(station_t *s, int64_t now)
{
    // Keep next_channel at the wrap point until confirmation succeeds
    // or every candidate has had a fresh dwell.
    s->phase = STA_SCANNING;
    s->channel = s->candidates.list[0].channel;
    s->next_channel = s->scan_first_channel;
    s->probe_sent = s->confirm_pending = false;
    s->deadline_ms = now + STA_PASSIVE_DWELL_MS;
    return STA_TUNE;
}

sta_event_t sta_tick(station_t *s, int64_t now)
{
#ifdef CONFIG_CEDARMAC_MBO
    if (s->mbo.config && now >= s->mbo.config->blocked_until_ms) {
        s->mbo.config->blocked_until_ms = 0;
    }
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT
    fragment_expire(&s->fragment, now);
#endif
    if (s->sa_query.until_ms) {
        if (now >= s->sa_query.until_ms) {
            return leave(s, STA_DISCONNECTED, 2, now);
        }
        query_action(s, now, NULL, 0);
    }
    if (s->phase == STA_ASSOCIATED && s->roam.phase <= ROAM_HOME) {
        poll_agreements(s, now);
    }
    if (s->security) {
        personal_poll();
        if (personal_failed(s->security)) {
            return leave(s, STA_KEY_FAILED, 0, now);
        }
        if (s->key_reply.frame) {
            if (now >= s->key_reply.until_ms || now >= s->deadline_ms) {
                return leave(s, STA_KEY_FAILED, 0, now);
            }
            if (!s->submit(s->key_reply.frame, s->key_reply.len)) {
                return STA_IDLE;
            }
            discard_key_reply(s);
            // The supplicant can finish before the radio accepts M4.
            return personal_ready(s->security) ? connected(s, now) : STA_IDLE;
        }
    }
    if (s->phase == STA_ASSOCIATED) {
        if (s->ap_check_ms && now >= s->ap_check_ms) {
            return leave(s, STA_DISCONNECTED, 2, now);
        }
        if (s->csa.verify_ms && now >= s->csa.verify_ms) {
            return leave(s, STA_DISCONNECTED, 0, now);
        }
        if (s->csa.target && now >= s->csa.due_ms && now < s->deadline_ms) {
            return STA_SWITCH_CHANNEL;
        }
    }
    if (now < s->deadline_ms) {
#ifdef CEDARMAC_SAVED_SCAN
        if (s->phase == STA_SCANNING && s->networks.batch.pending && !s->candidates.confirming) {
            sta_probe(s, now);
        }
#endif
        return STA_IDLE;
    }
    switch (s->phase) {
    case STA_SCAN_WAIT:
    case STA_SCANNING:
        if (s->confirm_pending) {
            return confirm_candidate(s, now);
        }
        // A pass ends after the final dwell, wherever the pass started.
        // This also covers a fixed channel and fallback from 12 or 13.
        if (s->channel && s->next_channel == s->scan_first_channel) {
            for (;;) {
                if (sta_next_candidate(&s->candidates)) {
                    s->retries_left = s->failure_retry_cnt;
                    return confirm_candidate(s, now);
                }
                if (!next_network(s)) {
                    if (s->scan_sleep) {
                        scan_wait(s, now);
                        return STA_IDLE;
                    }
                    break;
                }
#ifdef CEDARMAC_SAVED_SCAN
                s->candidates = s->networks.batch.reserve[s->networks.index];
#else
                break;
#endif
            }
        }
        if (!s->channel) {
#ifdef CEDARMAC_SAVED_SCAN
            if (s->networks.count > 1) {
                saved_begin(s);
            }
#endif
            s->scan_first_channel = s->next_channel;
        }
        s->phase = STA_SCANNING;
        s->probe_sent = false;
        s->channel = s->next_channel;
        s->next_channel = following_channel(s);
#ifdef CEDARMAC_SAVED_SCAN
        if (s->networks.count > 1) {
            saved_visit(s);
        }
#endif
        s->deadline_ms = now + STA_PASSIVE_DWELL_MS;
        return STA_TUNE;
    case STA_AUTHENTICATING:
    case STA_ASSOCIATING:
        if (s->attempts >= REQUEST_LIMIT && !restart_sae(s, now)) {
            return leave(s, STA_NO_RESPONSE, 0, now);
        }
        ++s->attempts;
        s->deadline_ms = now + (personal_sae_sequence(s->security) ? 1000 : RESPONSE_MS);
        return STA_SEND_REQUEST;
    case STA_SECURING:
        return leave(s, STA_KEY_FAILED, 0, now);
    case STA_ASSOCIATED:
        return leave(s, STA_DISCONNECTED, 0, now);
    }
    return STA_IDLE;
}

static sta_event_t accept_offer(station_t *s, const join_offer_t *ap, int64_t now)
{
#ifdef CONFIG_CEDARMAC_MBO
    if (s->mbo.config && (ap->mbo.disallowed || (s->mbo.config->blocked_until_ms > now &&
        same(ap->peer, s->mbo.config->blocked_bssid)))) {
        return STA_IDLE;
    }
#endif
    uint16_t supported = ap->rates;
    if (s->disable_11b) {
        supported &= TX_OFDM_MASK;
        if (!supported) {
            return STA_INCOMPATIBLE;
        }
    }
    if (s->security) {
        if (!ap->privacy || !(s->fast_transition ?
            personal_ft_start(s->security, &ap->security, ap->peer) :
            personal_prepare(s->security, &ap->security, s->mac, ap->peer, s->ssid, s->ssid_len))) {
            return STA_INCOMPATIBLE;
        }
    } else if (ap->privacy || ap->security.rsn || ap->security.wpa) {
        return STA_PROTECTED;
    }

    memcpy(s->bssid, ap->peer, sizeof(s->bssid));
    s->beacon_interval_tu = ap->interval;
    s->rrm.supported = s->rrm.enabled && ap->neighbors;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    s->rrm.capable = s->rrm.enabled && ap->radio_measurement;
#endif
    s->btm.supported = s->btm.enabled && ap->btm;
#ifdef CONFIG_CEDARMAC_MBO
    s->mbo.capable = s->mbo.config && ap->mbo.present &&
                     (!s->security || personal_negotiated_pmf(s->security));
    if (s->mbo.capable) {
        s->mbo.reported = s->mbo.config->revision;
    }
#endif
    s->supported_rates = supported;
    uint16_t basic = ap->basic & supported;
    s->rate = tx_basic_rate(basic ? basic : supported);
    bool eligible = s->ht_enabled && now >= s->legacy_until_ms &&
                    (!s->security || personal_allows_ht(s->security));
    s->ht = eligible ? ap->ht : (ht_link_t){0};
    if (now < s->ht20_until_ms) {
        s->ht.secondary = 0;
        s->ht.short40 = false;
    }
    request_phase(s, STA_AUTHENTICATING, now);
    return STA_FOUND;
}

sta_event_t sta_reassociate(station_t *s, const uint8_t *f, size_t len, uint8_t channel, int64_t now)
{
    join_offer_t ap;
    if (!join_alternative(s, f, len, channel, &ap)) {
        return STA_IDLE;
    }
    uint8_t old[6];
    memcpy(old, s->bssid, 6);
    // The old TX epoch and agreements end here. A fast transition keeps
    // the supplicant's domain state until the new keys are confirmed.
    retire_peer(s, false);
    s->fast_transition = personal_uses_ft(s->security);
    s->retry_after_ms = now;
    s->channel = s->next_channel = channel;
    if (accept_offer(s, &ap, now) != STA_FOUND) {
        return leave(s, STA_KEY_FAILED, 0, now);
    }
    memcpy(s->previous_ap, old, 6);
    s->reassociating = true;
    s->joined_by_probe = f[0] == FC_PROBE_RESP;
    return STA_FOUND;
}

static sta_event_t refresh_link(station_t *s, const join_offer_t *ap, int64_t now)
{
    const ht_link_t *ht = &ap->ht;
    bool secure = ap->privacy || ap->security.rsn || ap->security.wpa;
    bool narrow = s->ht.secondary && !ht->secondary && ap->primary_known &&
                  (!s->csa.target || s->csa.target == s->channel);
    if (secure != (s->security != NULL) || (s->ht.mcs & ~ht->mcs) ||
        (s->ht.secondary && ht->secondary != s->ht.secondary && !narrow) ||
        (s->ht.short20 && !ht->short20) || (s->ht.short40 && !ht->short40 && !narrow)) {
        // A changed mode must be negotiated before we use it.
        return leave(s, STA_DISCONNECTED, 0, now);
    }
    if (narrow && !s->csa.target) {
        // The AP withdrew its secondary on the current primary. Reuse
        // the CSA drain, retune and beacon verification, preserving keys.
        s->csa = (channel_switch_t){.target = s->channel, .quiet = true, .due_ms = now};
    }
    if (s->ht.mcs) {
        s->ht.uapsd &= ht->uapsd;
        memcpy(s->ht.edca, ht->edca, sizeof(s->ht.edca));
        s->ht.ampdu_params = ht->ampdu_params;
    }
    s->deadline_ms = now + s->inactive_ms;
    s->beacon_interval_tu = ap->interval;
    if (s->on_beacon) {
        s->on_beacon(ap->tim);
    }
    return STA_IDLE;
}

static sta_event_t select_offer(station_t *s, const join_offer_t *ap, bool probe, int8_t rssi, int64_t now)
{
    sta_event_t event = accept_offer(s, ap, now);
    if (event == STA_FOUND) {
        sta_roam_signal(s, rssi);
        if (!s->try_candidates) {
            s->candidates = (sta_candidates_t){0};
        } else if (!s->strongest && !s->candidates.confirming) {
            // Fast scan joins immediately. Keep only this BSSID for retries
            // and never refill the budget when confirming it again.
            sta_rank(&s->candidates, ap->peer, s->channel, rssi);
            sta_next_candidate(&s->candidates);
            s->retries_left = s->failure_retry_cnt;
        }
        s->joined_by_probe = probe;
        s->probe_sent = false;
    }
    return event;
}

#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
// The caller chose one AP from an explicit scan. Require an advertised
// primary and rerun the same checks and negotiation as a live offer.
bool sta_join_scanned(station_t *s, const uint8_t *f, size_t len, int8_t rssi, int64_t now)
{
    join_offer_t ap;
    return s->phase == STA_SCANNING && now >= s->retry_after_ms &&
           join_offer(s, f, len, &ap) && ap.primary_known && join_compatible(s, &ap) &&
           select_offer(s, &ap, f[0] == FC_PROBE_RESP, rssi, now) == STA_FOUND;
}
#endif

static sta_event_t handle_offer(station_t *s, const uint8_t *f, size_t len, int64_t now, int8_t rssi)
{
    bool scanning = s->phase == STA_SCANNING;
    bool probe = f[0] == FC_PROBE_RESP;
    if (scanning) {
        if (now < s->retry_after_ms || (probe && !s->probe_sent) ||
            ((probe || s->strongest || s->candidates.confirming) && now >= s->deadline_ms) ||
            (s->candidates.confirming && !same(s->candidates.list[0].bssid, f + TA))) {
            return STA_IDLE;
        }
    } else if (probe || s->phase != STA_ASSOCIATED || !same(f + TA, s->bssid)) {
        return STA_IDLE;
    }
#ifdef CEDARMAC_SAVED_SCAN
    if (scanning && s->networks.count > 1 && !s->candidates.confirming &&
        (now >= s->deadline_ms || !saved_current(s, f, len, rssi))) {
        return STA_IDLE;
    }
#endif
    join_offer_t ap;
    if (!join_offer(s, f, len, &ap)) {
        return STA_IDLE;
    }
    if (!scanning) {
        if (s->csa.verify_ms && !ap.primary_known) {
            return STA_IDLE;
        }
        sta_event_t result = refresh_link(s, &ap, now);
        if (result == STA_IDLE) {
            sta_roam_signal(s, rssi);
            s->csa.verify_ms = 0;
            announce(s, f, len, now);
            // Only a validated beacon of the associated BSS sets TSF.
            uint64_t timestamp = 0;
            for (unsigned i = 0; i < 8; ++i) {
                timestamp |= (uint64_t)f[HEADER + i] << (i * 8);
            }
            // A restarted AP counts from zero and has no keys for this
            // link. It can return before any beacon counts as missed.
            // Beacons are unsigned, so let the AP prove it kept them.
            // Without SA Query, only its data can show that.
            if (timestamp < s->ap_clock) {
                if (personal_uses_pmf(s->security)) {
                    sa_query_start(&s->sa_query, now);
                    query_action(s, now, NULL, 0);
                } else if (!s->ap_check_ms) {
                    s->ap_check_ms = now + AP_CHECK_MS;
                }
            }
            s->ap_clock = timestamp;
            if (s->sync_clock) {
                s->sync_clock(timestamp, rssi);
            }
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
            sta_rrm_beacon(s, timestamp, rssi, now);
#endif
        }
        return result;
    }
    if (s->strongest) {
        if (!ap.interval || !ap.rates || (s->disable_11b && !(ap.rates & TX_OFDM_MASK))) {
            return STA_IDLE;
        }
        unsigned rank = join_rank(s, &ap);
        if (!s->candidates.confirming) {
            if (rank) {
                sta_rank_offer(&s->candidates, ap.peer, s->channel, rssi, s->sort_security ? rank : 0);
            }
            return STA_IDLE;
        }
        if (s->sort_security && rank < s->candidates.list[0].rank) {
            return STA_INCOMPATIBLE;
        }
    }
    return select_offer(s, &ap, probe, rssi, now);
}

static sta_event_t handle_reply(station_t *s, const uint8_t *f, size_t len, int64_t now)
{
    join_reply_t reply;
    if (!join_reply(s, f, len, &reply)) {
        return STA_IDLE;
    }
    if (s->phase == STA_AUTHENTICATING && personal_sae_sequence(s->security)) {
        if (reply.status && reply.status != CEDAR_SAE_HASH && reply.status != CEDAR_SAE_TOKEN) {
            return leave(s, STA_REJECTED, reply.status, now);
        }
        if (!personal_sae_response(s->security, reply.status, reply.ies, reply.ies_len)) {
            return leave(s, STA_KEY_FAILED, 0, now);
        }
        if (reply.status == CEDAR_SAE_TOKEN) {
            // Keep the request count bounded across repeated token challenges.
            s->deadline_ms = now;
        } else {
            request_phase(s, personal_sae_sequence(s->security) ? STA_AUTHENTICATING :
                                                                 STA_ASSOCIATING, now);
        }
        return STA_IDLE;
    }
    if (reply.status == 30 && s->phase == STA_ASSOCIATING && s->attempts < REQUEST_LIMIT) {
        ie_reader_t r = {reply.ies, reply.ies_len};
        const uint8_t *ie;
        while ((ie = ie_next(&r))) {
            if (ie[0] == 56 && ie[1] == 5 && ie[2] == 3 && !le16(ie + 5)) {
                uint16_t tu = le16(ie + 3);
                if (tu && tu <= 5000) {
                    s->deadline_ms = now + ((uint32_t)tu * 1024 + 999) / 1000;
                    return STA_IDLE;
                }
            }
        }
    }
    if (reply.status) {
        if ((reply.status == 53 || reply.status == 40 ||
             (s->phase == STA_AUTHENTICATING && reply.status == 13)) && restart_sae(s, now)) {
            return STA_IDLE;
        }
        return leave(s, STA_REJECTED, reply.status, now);
    }
    if (s->phase == STA_AUTHENTICATING) {
        if (s->fast_transition && !personal_ft_authenticated(s->security, reply.ies, reply.ies_len)) {
            return leave(s, STA_KEY_FAILED, 0, now);
        }
        request_phase(s, STA_ASSOCIATING, now);
        return STA_IDLE;
    }

    s->aid = reply.aid;
    s->ht = reply.ht;
    s->attempts = 0;
    if (!s->security) {
        return connected(s, now);
    }
    s->phase = STA_SECURING;
    s->deadline_ms = now + KEY_MS;
    if (!personal_associated(s->security, reply.ies, reply.ies_len)) {
        return leave(s, STA_KEY_FAILED, 0, now);
    }
    return s->fast_transition ? connected(s, now) : STA_HANDSHAKE;
}

static sta_event_t deliver_frame(station_t *s, const rx_mpdu_t *mpdu, int64_t now)
{
    // A buffered copy may already have its MIC removed under an older key.
    if (mpdu->epoch != s->tx_epoch) {
        return STA_IDLE;
    }
    sta_event_t result = dot11_data(s, mpdu->bytes, mpdu->len, now, mpdu->stripped);
    if (result == STA_CONNECTED) {
        return connected(s, now);
    }
    if (result == STA_DATA) {
        s->deadline_ms = now + s->inactive_ms;
        // A restarted open AP can send broadcasts, but it does not
        // address a station it has forgotten.
        if (s->security || !(mpdu->bytes[RA] & 1)) {
            s->ap_check_ms = 0;
        }
        if (s->observe) {
            s->observe(mpdu->bytes, mpdu->phy);
        }
    }
    return result;
}

static bool release_mpdu(void *ctx, const rx_mpdu_t *frame, int64_t now)
{
    return deliver_frame(ctx, frame, now) == STA_DATA;
}

static void block_ack(station_t *sta, const uint8_t *f, size_t len, int64_t now)
{
    if (f[25] == 2 && len >= HEADER + 6) {
        // Only the originator can end our receive agreement.
        uint8_t tid = f[27] >> 4;
        if (f[27] & 8) {
            rx_ba_t *ba = rx_ba(sta, tid);
            if (ba) {
                rx_ba_finish(ba, sta->configure_ba, now);
            }
        } else if (tid < STA_TX_TIDS) {
            tx_ba_stop(&sta->tx_ba[tid]);
        }
        return;
    }
    if (f[25] == 1 && len >= HEADER + 9) {
        uint8_t tid = (le16(f + 29) >> 2) & 15;
        if (tid < STA_TX_TIDS && tx_ba_response(&sta->tx_ba[tid], f + HEADER, now)) {
            delba(sta, tid, true, 37);
        }
        return;
    }
    if (f[25] != 0 || len < HEADER + 9) {
        return;
    }
    uint8_t reply[HEADER + 9 + STA_FCS] = {0};
    dot11_start(sta, reply, FC_ACTION, 0, sta->bssid);
    rx_ba_policy_t policy = {
        .slots = sta->ba, .count = STA_RX_AGREEMENTS, .configure = sta->configure_ba,
        .release = release_mpdu, .ctx = sta,
    };
    rx_ba_t *created = rx_ba_answer(&policy, 0, f, reply + HEADER, now);
    if (!dot11_submit_action(sta, reply, sizeof(reply)) && created) {
        rx_ba_clear(created, sta->configure_ba);
    }
}

static void handle_bar(station_t *s, const uint8_t *f, size_t len, int64_t now)
{
    if (len != 20 || (f[1] & (TO_DS | FROM_DS | PROTECTED)) ||
        !same(f + RA, s->mac) || !same(f + TA, s->bssid)) {
        return;
    }
    uint16_t control = le16(f + 16);
    rx_ba_bar(rx_ba(s, control >> 12), control, le16(f + 18), now);
}

static sta_event_t handle_data(station_t *s, const uint8_t *f, size_t len,
                               int64_t now, size_t stripped, rx_phy_t phy)
{
    size_t end = data_address_end(f);
    if (len > end + 2 + CEDARMAC_MAX_AMSDU + 16) {
        return STA_IDLE;
    }
    bool from_ap = (f[1] & (TO_DS | FROM_DS)) == FROM_DS;
#ifdef CONFIG_CEDARMAC_WDS
    from_ap |= s->wds && end == 30;
#endif
    if (!from_ap) {
        return STA_IDLE;
    }
    rx_mpdu_t frame = {
        .bytes = f, .epoch = s->tx_epoch, .len = len, .stripped = stripped, .phy = phy,
    };
    rx_ba_t *ba = f[0] == FC_QOS_DATA && len >= end + 2 + 8 ?
                  rx_ba(s, f[end] & 15) : NULL;
    if (!ba || !same(f + RA, s->mac) || !same(f + TA, s->bssid)) {
        return deliver_frame(s, &frame, now);
    }
    // Authentication must precede queue insertion. Commit replay counters
    // only after the reorder window has released the frame in sequence.
    if (s->security ? !personal_check_qos(s->security, f, len, stripped) : (f[1] & PROTECTED)) {
        return STA_IDLE;
    }
    ba->last_ms = now;
    uint16_t seq = le16(f + SEQUENCE) >> 4;
    return rx_window_push(&ba->window, seq, &frame, now) ? STA_DATA : STA_IDLE;
}

static sta_event_t management(station_t *s, const uint8_t *f, size_t len, int64_t now,
                              int8_t rssi, size_t stripped)
{
    bool robust = f[0] == FC_DISASSOC || f[0] == FC_DEAUTH || f[0] == FC_ACTION;
    bool pmf = personal_uses_pmf(s->security);
    if ((f[1] & (TO_DS | FROM_DS)) || ((f[1] & PROTECTED) && (!pmf || !robust))) {
        return STA_IDLE;
    }
    switch (f[0]) {
    case FC_BEACON:
    case FC_PROBE_RESP:
        return handle_offer(s, f, len, now, rssi);
    case FC_AUTH:
    case FC_ASSOC_RESP:
    case FC_REASSOC_RESP:
        return handle_reply(s, f, len, now);
    case FC_DISASSOC:
    case FC_DEAUTH:
    case FC_ACTION:
        if (s->phase == STA_SCANNING || len < HEADER + 2 ||
            !same(f + TA, s->bssid) || !same(f + ADDR3, s->bssid)) {
            return STA_IDLE;
        }
        bool ours = same(f + RA, s->mac);
        if (!ours && !is_broadcast(f + RA)) {
            return STA_IDLE;
        }
        if (pmf) {
            if (ours && !(f[1] & PROTECTED)) {
                // Class 2/3 errors may mean the AP lost its keys. Confirm
                // the existing association before acting on an unsigned error.
                if (s->phase == STA_ASSOCIATED && f[0] != FC_ACTION &&
                    (le16(f + HEADER) == 6 || le16(f + HEADER) == 7)) {
                    sa_query_start(&s->sa_query, now);
                    query_action(s, now, NULL, 0);
                }
                return STA_IDLE;
            }
            f = personal_open_mgmt(s->security, f, &len, stripped);
            if (!f) {
                return STA_IDLE;
            }
            if (f[0] == FC_ACTION && f[HEADER] == SA_QUERY && ours) {
                query_action(s, now, f + HEADER, len - HEADER);
                return STA_IDLE;
            }
        }
        if (f[0] == FC_ACTION) {
            if (ours && s->phase == STA_ASSOCIATED && f[HEADER] == RM_ACTION) {
                sta_rrm_response(s, f + HEADER, len - HEADER, now, rssi);
            }
            if (ours && s->phase == STA_ASSOCIATED && f[HEADER] == WNM_ACTION) {
                sta_btm_request(s, f + HEADER, len - HEADER, now);
            }
            if ((ours || is_broadcast(f + RA)) && (f[HEADER] == 0 || f[HEADER] == 4)) {
                announce(s, f, len, now);
            }
            if (ours && s->phase == STA_ASSOCIATED && s->ht.mcs && s->submit && f[HEADER] == 3) {
                block_ack(s, f, len, now);
            }
        } else if (ours || is_broadcast(f + RA)) {
            // ESP-IDF may send both status 53 and reason 49 for a stale
            // PMKID. Ignore the duplicate only during the replacement commit.
            if (ours && le16(f + HEADER) == 49) {
                if ((s->phase == STA_AUTHENTICATING && s->retrying_sae) ||
                    (s->phase == STA_ASSOCIATING && s->attempts && restart_sae(s, now))) {
                    return STA_IDLE;
                }
            }
            return leave(s, STA_DISCONNECTED, le16(f + HEADER), now);
        }
        break;
    }
    return STA_IDLE;
}

sta_event_t sta_receive_hw(station_t *s, const uint8_t *f, size_t len,
                           int64_t now, size_t stripped, rx_phy_t phy)
{
    if (s->phase == STA_SCAN_WAIT || !f || len < 2 + STA_FCS || (f[1] & ORDER) ||
        (stripped && (!(f[1] & PROTECTED) || (stripped != 4 && stripped != 8)))) {
        return STA_IDLE;
    }
    len -= STA_FCS;
    if (s->roam.phase == ROAM_LISTEN) {
        sta_roam_receive(s, f, len, phy.rssi, now);
        if (s->roam.visiting != s->channel) {
            return STA_IDLE;
        }
    }
    if (f[0] == FC_BAR && !(f[1] & MORE_FRAG)) {
        handle_bar(s, f, len, now);
        return STA_IDLE;
    }
    if (len < HEADER) {
        return STA_IDLE;
    }
    if ((f[1] & MORE_FRAG) || (f[SEQUENCE] & 15)) {
#ifdef CONFIG_CEDARMAC_FRAGMENT
        if (s->phase != STA_ASSOCIATED || !s->deliver || !fragment_eligible(f, len, phy.aggregate) ||
            !!(f[1] & PROTECTED) != !!s->security || (s->security && !personal_allows_ht(s->security)) ||
            (f[0] == FC_QOS_DATA && rx_ba(s, f[HEADER] & 7))) {
            return STA_IDLE;
        }
#else
        return STA_IDLE;
#endif
    }
#ifdef CONFIG_CEDARMAC_UAPSD
    if (f[0] == FC_QOS_NULL) {
        if (s->phase == STA_ASSOCIATED && s->ht.uapsd && s->observe && len == QOS_HEADER &&
            (f[1] & (FROM_DS | TO_DS | PROTECTED)) == FROM_DS && !phy.aggregate &&
            same(f + RA, s->mac) && same(f + TA, s->bssid) &&
            (f[HEADER] & (WMM_EOSP | 0x88)) == WMM_EOSP &&
            (s->ht.uapsd & wmm_uapsd_bit(f[HEADER] & 15))) {
            s->observe(f, phy);
        }
        return STA_IDLE;
    }
#endif
    if (f[0] == FC_DATA || f[0] == FC_QOS_DATA) {
        return handle_data(s, f, len, now, stripped, phy);
    }
    return management(s, f, len, now, phy.rssi, stripped);
}

sta_event_t sta_receive(station_t *sta, const uint8_t *f, size_t len, int64_t now)
{
    return sta_receive_hw(sta, f, len, now, 0, (rx_phy_t){0});
}
