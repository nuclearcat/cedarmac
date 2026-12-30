// SPDX-License-Identifier: MIT
// Standalone infrastructure BSS. One radio task owns RX, TX and client state.
#include "softap.h"
#include "ap_auth.h"
#include "wmac.h"
#include "dot11.h"
#include "ie.h"
#include "tx_control.h"
#include "wmm.h"
#ifdef CONFIG_CEDARMAC_AP_WDS
#include "wds.h"
#endif

#include <stdlib.h>

enum {
    PS_POLL = 0xa4, ESS = 1, PRIVACY = 0x10, EAPOL = 0x888e,
    AUTH_US = 5000000, IDLE_US = 300000000, REJECT_US = 100000,
    JOIN_GRACE_US = 500000, HANDSHAKE_GRACE_US = 2000000, SAE_GRACE_US = 2000000,
    SAE_TOKEN_EXT = 93,
    REASON_PREVIOUS_AUTH = 2, REASON_LEAVING = 3, REASON_INACTIVE = 4, REASON_NOT_ASSOCIATED = 7,
    REASON_KEY_TIMEOUT = 15,
#ifdef CONFIG_CEDARMAC_MBO
    MBO_SPACE = MBO_AP_LEN,
#else
    MBO_SPACE = 0,
#endif
    CONTROL_LIMIT = 12, DATA_LIMIT = 4, MAX_RSN = 80, MGMT_LEN = 288 + MBO_SPACE, KEY_US = 12000000,
    BTM_VALID_BEACONS = 50,
    PUBLIC_ACTION = 4, BSS_COEX = 0, BSS_COEX_IE = 72, COEX_INTOLERANT = 2, COEX_REQUEST_20 = 4,
};
_Static_assert((int)SOFTAP_MAX_CLIENTS <= (int)WMAC_AP_CLIENTS, "Missing AP pairwise key slots");

static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};
static const uint8_t rates[] = {0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36};
static const uint8_t extended[] = {48, 72, 96, 108};
static const uint8_t snap[] = {0xaa, 0xaa, 3, 0, 0, 0};
// Fixed fields, SSID, rates, DS, TIM, Country, CSA, ERP, RSN, extended rates and WMM.
_Static_assert(HEADER + 12 + 2 + STA_MAX_SSID + 2 + sizeof(rates) + 3 + 7 + 8 + 5 + 3 +
               MAX_RSN + 2 + sizeof(extended) + 1 + HT_BSS_LEN + RM_IE_LEN + BTM_IE_LEN +
               WMM_PARAM_LEN + MBO_SPACE <= MGMT_LEN,
               "AP management frame too large");
_Static_assert(HEADER + 7 + CEDARMAC_MAX_NEIGHBORS * NEIGHBOR_MAX_LEN <= MGMT_LEN,
               "AP neighbor report too large");

// One in-flight FT exchange per client. The request body and reply
// contain only bytes already exchanged over the air.
typedef struct {
    int64_t until;
    uint16_t seq, request_len, reply_len;
    uint8_t type;
    uint8_t bytes[];
} ft_exchange_t;

// Pending SAE commits do not occupy AIDs or change live pairwise keys.
typedef struct {
    cedar_sae_t *exchange;
    int64_t until;
    uint8_t mac[6];
    bool h2e;
} sae_pending_t;

typedef struct {
    uint8_t mac[6], aid;
    bool associated, online, asleep, polled, wmm, btm, fast, pending_btm;
    sa_query_t sa_query;
    cedarmac_transition_t transition;
#ifdef CONFIG_CEDARMAC_MBO
    cedarmac_mbo_peer_t mbo;
#endif
    int64_t transition_until;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    uint8_t rm_capabilities;
    bool pending_rm;
    int8_t power_dbm;
    int64_t measure_until;
    cedarmac_measurement_t measurement;
#endif
    tx_sequences_t sequences;
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    uint8_t eligible_tids;
    tx_ba_t tx_ba[8];
#endif
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    uint8_t max_sp, service_left, trigger_tid, delivery_queued;
    uint16_t trigger_seq;
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT
    fragment_rx_t *fragment;
#endif
    uint16_t assoc_seq, rx_seq[17];
    uint16_t supported, leave_reason;
    ht_link_t ht;
    tx_rates_t rates;
    tx_feedback_t feedback;
    int64_t last_rx, admitted;
    ft_exchange_t *ft;
#ifdef CONFIG_CEDARMAC_AP_STATS
    cedarmac_ap_stats_t stats;
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    uint64_t finish[WMM_AC_COUNT];
    int64_t refill_us;
    uint32_t credit;
#endif
#endif
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    cedarmac_link_quality_t quality;
#endif
} client_t;

typedef enum { AP_CONTROL, AP_REKEY, AP_PAYLOAD } packet_kind_t;

typedef struct packet {
    struct packet *next;
    uint8_t aid; // 0 for group delivery and unassociated recipients.
#ifdef CONFIG_CEDARMAC_AP_RELAY
    uint8_t origin; // Source AID, zero for locally generated traffic.
#endif
    packet_kind_t kind;
    size_t len;
    uint8_t bytes[];
} packet_t;

struct softap {
    uint8_t mac[6], ssid[STA_MAX_SSID], ssid_len, channel, secondary, limit;
    uint16_t channels;
    uint8_t country[6];
    bool hidden, wmm, ht20, disable_11b, ft, uapsd;
#ifdef CONFIG_CEDARMAC_AP_WDS
    const cedarmac_ap_wds_config_t *wds;
#endif
#ifdef CONFIG_CEDARMAC_AP_RELAY
    bool relay;
#endif
    bool sae_only;
    cedar_sae_pwe_t pwe;
    sae_pending_t pending_sae[SOFTAP_MAX_CLIENTS];
    ap_auth_t *auth;
    const uint8_t *rsn;
    size_t rsn_len;
    client_t clients[SOFTAP_MAX_CLIENTS];
    neighbor_list_t neighbors;
#ifdef CONFIG_CEDARMAC_MBO
    cedarmac_mbo_policy_t mbo;
    bool mbo_allowed;
#endif
    bool btm;
    uint8_t btm_token;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    uint8_t measure_token;
#endif
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    rx_ba_config_t configure_ba;
    rx_ba_t ba[WMAC_AP_BA_SLOTS];
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    bool tx_ampdu;
    uint8_t tx_token;
#endif
    void (*observe)(unsigned aid, const rx_mpdu_t *frame);
    sta_deliver_t deliver;
    void (*event)(softap_event_t, unsigned);
    void (*on_probe)(const uint8_t mac[6]);
    int64_t next_beacon, beacon_us;
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    int64_t tsf_origin;
#endif
    uint8_t dtim_period, dtim_origin, target;
    int64_t switch_at, inactive_us, next_reject;
    uint32_t epoch;
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    uint16_t fragment_threshold;
    fragment_tx_t *tx_fragment;
#endif
#if defined(CONFIG_CEDARMAC_AP_STATS) || defined(CONFIG_CEDARMAC_LINK_QUALITY)
    uint32_t association;
#endif
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    int64_t (*clock_us)(void);
    uint64_t floor[WMM_AC_COUNT];
#endif
    packet_t *queue;
    unsigned control, pending[SOFTAP_MAX_CLIENTS + 1], group_ready, bypasses;
};

static bool send_key(void *ctx, unsigned aid, const uint8_t *data, size_t len, bool encrypt);
static void query_action(softap_t *ap, client_t *c, int64_t now, const uint8_t *body, size_t len);

static bool unicast(const uint8_t *a)
{
    return !(a[0] & 1) && !same(a, (const uint8_t[6]){0});
}

softap_t *softap_create(const softap_config_t *cfg)
{
    unsigned iface = WMAC_AP_INTERFACE;
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (cfg && cfg->virtual_ap) {
        iface = 0;
    }
#endif
    if (!cfg || !unicast(cfg->mac) || !cfg->ssid || !cfg->ssid[0] ||
#ifdef CONFIG_CEDARMAC_AP_WDS
        (cfg->wds && !wds_ap_valid(cfg->wds, cfg->mac)) ||
#endif
        !sta_in_channels(cfg->channels ? cfg->channels : STA_DEFAULT_CHANNELS, cfg->channel) ||
        !softap_timing_valid(cfg->beacon_interval, cfg->dtim_period, cfg->gtk_rekey_interval) ||
        (cfg->mobility_domain && (cfg->pwe ? cfg->pmk || !cfg->ft_local : !cfg->pmk)) ||
        (cfg->pmf && !cfg->pmk && !cfg->pwe && !cfg->owe) || (!!cfg->pwe != !!cfg->password) ||
        ((cfg->pmk || cfg->pwe || cfg->owe) && cfg->max_clients > wmac_bss_capacity(iface)) ||
        !cfg->max_clients || cfg->max_clients > SOFTAP_MAX_CLIENTS) {
        return NULL;
    }
    uint16_t channels = cfg->channels ? cfg->channels : STA_DEFAULT_CHANNELS;
    if (cfg->secondary && (!cfg->ht20 || !cfg->wmm ||
        cfg->secondary != ht_secondary(cfg->channel, channels))) {
        return NULL;
    }
    size_t len = strnlen(cfg->ssid, STA_MAX_SSID + 1);
    if (len > STA_MAX_SSID) {
        return NULL;
    }
    softap_t *ap = calloc(1, sizeof(*ap));
    if (ap) {
        memcpy(ap->mac, cfg->mac, 6);
        memcpy(ap->ssid, cfg->ssid, len);
        ap->ssid_len = len;
        ap->channel = cfg->channel;
        ap->channels = channels;
        ap->secondary = cfg->secondary;
        ap->limit = cfg->max_clients;
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
        ap->fragment_threshold = cfg->fragment_threshold;
#endif
        ap->inactive_us = IDLE_US;
        ap->beacon_us = (cfg->beacon_interval ? cfg->beacon_interval : SOFTAP_BEACON_TU) * 1024;
        ap->dtim_period = cfg->dtim_period ? cfg->dtim_period : 1;
        ap->hidden = cfg->hidden;
#ifdef CONFIG_CEDARMAC_AP_WDS
        ap->wds = cfg->wds;
#endif
#ifdef CONFIG_CEDARMAC_AP_RELAY
        ap->relay = cfg->relay;
#endif
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
        ap->clock_us = cfg->clock_us;
#endif
        ap->wmm = cfg->wmm;
#ifdef CONFIG_CEDARMAC_AP_UAPSD
        ap->uapsd = cfg->uapsd && ap->wmm;
#endif
        ap->ht20 = cfg->ht20 && cfg->wmm;
        ap->disable_11b = cfg->disable_11b;
        ap->ft = cfg->mobility_domain != NULL;
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
        ap->configure_ba = cfg->configure_ba;
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
        ap->tx_ampdu = cfg->tx_ampdu && ap->ht20;
#endif
        ap->observe = cfg->observe;
        ap->deliver = cfg->deliver;
        ap->event = cfg->event;
#ifdef CONFIG_CEDARMAC_MBO
        ap->mbo_allowed = (!cfg->pmk && !cfg->pwe && !cfg->owe) || cfg->pmf == CEDAR_PMF_REQUIRED;
#endif
        ap->on_probe = cfg->on_probe;
        ap->pwe = cfg->pwe;
        ap->sae_only = cfg->pwe && !cfg->pmk;
        if (cfg->pmk || cfg->pwe || cfg->owe) {
            ap_auth_config_t policy = {
                .mac = ap->mac, .pmk = cfg->pmk, .ssid = cfg->ssid, .iface = iface,
                .domain = cfg->mobility_domain, .ft_local = cfg->ft_local, .pmf = cfg->pmf,
                .pwe = cfg->pwe, .password = cfg->password, .owe = cfg->owe,
                .gtk_rekey_interval = cfg->gtk_rekey_interval,
            };
            ap->auth = ap_auth_create(&policy, send_key, ap);
            if (ap->auth) {
                ap->rsn = ap_auth_ie(ap->auth, &ap->rsn_len);
            }
            if (!ap->rsn || ap->rsn_len < 2 || ap->rsn_len > MAX_RSN) {
                softap_destroy(ap);
                return NULL;
            }
        }
    }
    return ap;
}

static void notify(softap_t *ap, client_t *c, softap_event_t event)
{
    if (ap->event) {
        ap->event(event, c->aid);
    }
}

static client_t *find(softap_t *ap, const uint8_t *addr)
{
    for (unsigned i = 0; i < ap->limit; ++i) {
        if (ap->clients[i].aid && same(ap->clients[i].mac, addr)) {
            return &ap->clients[i];
        }
    }
    return NULL;
}

// Management frames identify the radio peer directly. Only Ethernet
// destinations may resolve to a station on behalf of another address.
static client_t *destination(softap_t *ap, const uint8_t *addr)
{
#ifdef CONFIG_CEDARMAC_AP_WDS
    const uint8_t *via = wds_ap_station(ap->wds, addr);
    if (via) {
        return find(ap, via);
    }
#endif
    return find(ap, addr);
}

#ifdef CONFIG_CEDARMAC_AP_UAPSD
static bool delivery_enabled(const client_t *c, const packet_t *p)
{
    return p->kind == AP_PAYLOAD && p->bytes[0] == FC_QOS_DATA &&
           (c->ht.uapsd & wmm_uapsd_bit(p->bytes[data_address_end(p->bytes)]));
}
#endif

static unsigned legacy_pending(const softap_t *ap, const client_t *c)
{
    unsigned n = ap->pending[c->aid];
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    n -= c->delivery_queued;
#endif
    return n;
}

static bool pending_action(const client_t *c)
{
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    if (c->pending_rm) {
        return true;
    }
#endif
    return c->pending_btm;
}

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
static bool measuring(client_t *c, int64_t now)
{
    if (c->measurement.type && c->measurement.status == CEDARMAC_MEASURE_PENDING) {
        if (now < c->measure_until) {
            return true;
        }
        c->measurement.status = CEDARMAC_MEASURE_TIMEOUT;
        c->pending_rm = false;
    }
    return false;
}
#endif

static bool indicate_traffic(const softap_t *ap, unsigned aid)
{
    const client_t *c = &ap->clients[aid - 1];
    if (pending_action(c)) {
        return true;
    }
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    // With mixed delivery only the legacy ACs are indicated in the TIM.
    if (c->ht.uapsd && c->ht.uapsd != WMM_UAPSD_ALL) {
        return legacy_pending(ap, c) != 0;
    }
#endif
    return ap->pending[aid] != 0;
}

static bool queue_from(softap_t *ap, unsigned aid, packet_kind_t kind, const uint8_t *f,
                       size_t len, unsigned origin)
{
    bool data = kind != AP_CONTROL;
    unsigned *count = data ? &ap->pending[aid] : &ap->control;
    // Leave room for authentication and association during discovery.
    unsigned limit = data ? DATA_LIMIT : f[0] == FC_PROBE_RESP ? 2 : CONTROL_LIMIT;
    if (*count >= limit || len > STA_MAX_TX - STA_FCS) {
        return false;
    }
    packet_t *p = malloc(sizeof(*p) + len);
    if (!p) {
        return false;
    }
    *p = (packet_t){.aid = aid, .kind = kind, .len = len};
#ifdef CONFIG_CEDARMAC_AP_RELAY
    p->origin = origin;
#else
    (void)origin;
#endif
    memcpy(p->bytes, f, len);
    packet_t **at = &ap->queue;
    while (*at && (data || (*at)->kind == AP_CONTROL)) {
        at = &(*at)->next;
    }
    p->next = *at;
    *at = p;
    ++*count;
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    if (aid && delivery_enabled(&ap->clients[aid - 1], p)) {
        ++ap->clients[aid - 1].delivery_queued;
    }
#endif
    return true;
}

static bool enqueue(softap_t *ap, unsigned aid, packet_kind_t kind, const uint8_t *f, size_t len)
{
    return queue_from(ap, aid, kind, f, len, 0);
}

static void discard(softap_t *ap, packet_t **at)
{
    packet_t *p = *at;
    if (p->kind != AP_CONTROL) {
        --ap->pending[p->aid];
#ifdef CONFIG_CEDARMAC_AP_UAPSD
        if (p->aid && delivery_enabled(&ap->clients[p->aid - 1], p)) {
            --ap->clients[p->aid - 1].delivery_queued;
        }
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
        if (p->aid && p->kind == AP_PAYLOAD) {
            --ap->clients[p->aid - 1].stats.depth;
        }
#endif
        if (!p->aid && ap->group_ready) {
            --ap->group_ready;
        }
    } else {
        --ap->control;
    }
    *at = p->next;
    free(p);
}

static void clear_sae(sae_pending_t *slot)
{
    if (slot) {
        cedar_sae_destroy(slot->exchange);
        *slot = (sae_pending_t){0};
    }
}

static sae_pending_t *pending_sae(softap_t *ap, const uint8_t mac[6], bool allocate, int64_t now)
{
    sae_pending_t *empty = NULL;
    for (unsigned i = 0; i < ap->limit; ++i) {
        sae_pending_t *slot = &ap->pending_sae[i];
        if (slot->exchange && now >= slot->until) {
            clear_sae(slot);
        }
        if (!slot->exchange) {
            empty = slot;
        } else if (same(mac, slot->mac)) {
            return slot;
        }
    }
    return allocate ? empty : NULL;
}

// A new commit costs the AP two scalar multiplications. Ask for a token
// once unproven exchanges fill half the table.
static bool sae_crowded(const softap_t *ap)
{
    unsigned unproven = 0;
    for (unsigned i = 0; i < ap->limit; ++i) {
        const sae_pending_t *slot = &ap->pending_sae[i];
        unproven += slot->exchange && !cedar_sae_keys(slot->exchange);
    }
    return unproven && 2 * unproven >= ap->limit;
}

// Anyone can send a commit. Replace the oldest one still waiting for its
// confirm, but leave a slow client enough time to compute the reply.
static sae_pending_t *reclaim_sae(softap_t *ap, int64_t now)
{
    sae_pending_t *oldest = NULL;
    for (unsigned i = 0; i < ap->limit; ++i) {
        sae_pending_t *slot = &ap->pending_sae[i];
        if (slot->exchange && !cedar_sae_keys(slot->exchange) &&
            slot->until - now <= AUTH_US - SAE_GRACE_US && (!oldest || slot->until < oldest->until)) {
            oldest = slot;
        }
    }
    clear_sae(oldest);
    return oldest;
}

static void clear_exchange(client_t *c)
{
    free(c->ft);
    c->ft = NULL;
}

static void retire_client(softap_t *ap, client_t *c, uint16_t reason)
{
    // Only an authentication reply can be in flight before association.
    // An abandoned join must not cancel retries for the other clients.
    ap->epoch += c->associated;
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    for (unsigned i = 0; i < WMAC_AP_BA_SLOTS; ++i) {
        if (ap->ba[i].aid == c->aid) {
            rx_ba_clear(&ap->ba[i], ap->configure_ba);
        }
    }
#endif
    // Group frames queued under an old membership must not reach new peers.
    for (packet_t **at = &ap->queue; *at;) {
        packet_t *p = *at;
        bool remove = p->aid == c->aid || (c->online && p->kind == AP_PAYLOAD && !p->aid);
#ifdef CONFIG_CEDARMAC_AP_RELAY
#ifdef CONFIG_CEDARMAC_AP_STATS
        if (p->origin == c->aid && p->aid) {
            ++ap->clients[p->aid - 1].stats.source_left;
        }
#endif
        remove |= p->origin == c->aid;
#endif
        if (remove) {
            discard(ap, at);
        } else {
            at = &p->next;
        }
    }
    c->leave_reason = reason;
    notify(ap, c, AP_LEFT);
#ifdef CONFIG_CEDARMAC_FRAGMENT
    fragment_clear(&c->fragment);
#endif
    clear_exchange(c);
    *c = (client_t){0};
}

static void forget(softap_t *ap, client_t *c, uint16_t reason)
{
    if (ap->auth) {
        ap_auth_drop(ap->auth, c->aid);
    }
    retire_client(ap, c, reason);
}

void softap_destroy(softap_t *ap)
{
    if (ap) {
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
        for (unsigned i = 0; i < WMAC_AP_BA_SLOTS; ++i) {
            rx_ba_clear(&ap->ba[i], ap->configure_ba);
        }
#endif
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
        fragment_tx_clear(&ap->tx_fragment);
#endif
        if (ap->auth) {
            ap_auth_destroy(ap->auth);
        }
        for (unsigned i = 0; i < ap->limit; ++i) {
#ifdef CONFIG_CEDARMAC_FRAGMENT
            fragment_clear(&ap->clients[i].fragment);
#endif
            clear_exchange(&ap->clients[i]);
            clear_sae(&ap->pending_sae[i]);
        }
        while (ap->queue) {
            discard(ap, &ap->queue);
        }
        free(ap);
    }
}

uint32_t softap_epoch(const softap_t *ap)
{
    return ap->epoch;
}

bool softap_client(const softap_t *ap, unsigned aid, softap_client_t *out)
{
    if (!ap || !out || !aid || aid > ap->limit || !ap->clients[aid - 1].aid) {
        return false;
    }
    const client_t *c = &ap->clients[aid - 1];
    *out = (softap_client_t){
        .associated = c->associated, .online = c->online, .ht = c->ht.mcs != 0,
        .pmf = ap_auth_uses_pmf(ap->auth, aid),
        .ft = !c->online || !ap->auth || !ap_auth_uses_ft(ap->auth, aid) ? CEDARMAC_FT_NONE :
              c->fast ? CEDARMAC_FT_HANDOFF : CEDARMAC_FT_INITIAL,
        .rates = c->supported, .leave_reason = c->leave_reason,
    };
    memcpy(out->mac, c->mac, 6);
    return true;
}

#ifdef CONFIG_CEDARMAC_LINK_QUALITY
cedarmac_link_quality_t *softap_quality(softap_t *ap, unsigned aid)
{
    if (!ap || !aid || aid > ap->limit || !ap->clients[aid - 1].online) {
        return NULL;
    }
    return &ap->clients[aid - 1].quality;
}

void softap_quality_tx(softap_t *ap, const softap_tx_t *meta, uint8_t rate,
                       unsigned retries, bool acked, int64_t now)
{
    cedarmac_link_quality_t *q = softap_quality(ap, meta->aid);
    if (q && q->association == meta->association) {
        link_tx(q, rate, meta->wide && rate >= TX_HT, retries, acked, !acked, now);
    }
}
#endif

#ifdef CONFIG_CEDARMAC_AP_STATS
bool softap_peer_stats(const softap_t *ap, unsigned aid, cedarmac_ap_stats_t *out)
{
    if (!ap || !out || !aid || aid > ap->limit || !ap->clients[aid - 1].online) {
        return false;
    }
    const client_t *c = &ap->clients[aid - 1];
    *out = c->stats;
    out->asleep = c->asleep;
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    out->uapsd = c->ht.uapsd;
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    for (unsigned tid = 0; tid < 8; ++tid) {
        if (c->tx_ba[tid].state == BA_ACTIVE) {
            out->tx_ba_active |= 1u << tid;
        }
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    for (unsigned i = 0; i < WMAC_AP_BA_SLOTS; ++i) {
        const rx_ba_t *ba = &ap->ba[i];
        if (ba->window.size && ba->aid == aid) {
            out->rx_ba_active |= 1u << ba->tid;
        }
    }
#endif
    out->group_generation = ap_auth_group_generation(ap->auth);
    return true;
}

// Another client leaving changes the BSS epoch. A delivery still belongs
// to this association, but a reused AID must never inherit its result.
static cedarmac_ap_stats_t *tx_stats(softap_t *ap, const softap_tx_t *meta)
{
    if (!meta->aid || meta->aid > ap->limit) {
        return NULL;
    }
    client_t *c = &ap->clients[meta->aid - 1];
    return c->online && c->stats.association == meta->association ? &c->stats : NULL;
}

#ifdef CONFIG_CEDARMAC_AP_AIRTIME
// One kbit/s earns one thousandth of a bit per microsecond. Limit
// accumulated credit to four maximum Ethernet packets, matching the
// per-client queue. A debit happens only after successful admission.
enum { BYTE_COST = 8000, BURST = DATA_LIMIT * STA_MAX_ETHERNET * BYTE_COST };

bool softap_peer_limit(softap_t *ap, unsigned aid, uint32_t association, uint32_t kbps)
{
    if (!ap || !ap->clock_us || !aid || aid > ap->limit) {
        return false;
    }
    client_t *c = &ap->clients[aid - 1];
    if (!c->online || c->stats.association != association) {
        return false;
    }
    if (kbps != c->stats.limit_kbps) {
        if (!c->stats.limit_kbps) {
            c->credit = BURST;
        }
        c->stats.limit_kbps = kbps;
        c->refill_us = ap->clock_us();
    }
    return true;
}

static bool allow_payload(client_t *c, int64_t now, size_t len)
{
    if (now > c->refill_us) {
        uint64_t elapsed = now - c->refill_us;
        // Bound elapsed before multiplying, even at UINT32_MAX kbit/s.
        uint64_t available = elapsed >= BURST ? BURST :
                             elapsed * c->stats.limit_kbps + c->credit;
        c->credit = available > BURST ? BURST : available;
        c->refill_us = now;
    }
    if (c->credit < len * BYTE_COST) {
        ++c->stats.limited;
        return false;
    }
    return true;
}

// Charge each successful DMA launch, including retries at fallback rates.
// A client returning from idle starts at the current service floor instead
// of accumulating credit while it had no deliverable frames.
static uint64_t service_time(const softap_t *ap, unsigned aid, wmm_ac_t ac)
{
    uint64_t served = ap->clients[aid - 1].finish[ac];
    return served < ap->floor[ac] ? ap->floor[ac] : served;
}

static void charge_airtime(softap_t *ap, const softap_tx_t *meta, unsigned attempt)
{
    client_t *c = &ap->clients[meta->aid - 1];
    uint8_t rate = tx_attempt_rate(meta->rates, attempt, meta->wire_len);
    uint32_t us = tx_airtime_us(rate, meta->wide, meta->wire_len);
    unsigned ac = meta->ac;
    if (!attempt) {
        ap->floor[ac] = service_time(ap, c->aid, ac);
    }
    c->finish[ac] = service_time(ap, c->aid, ac) + us;
    c->stats.airtime_us += us;
}
#endif

void softap_tx_submission(softap_t *ap, const softap_tx_t *meta, unsigned attempt, bool started)
{
    if (started && meta->tim && meta->epoch == ap->epoch) {
        for (unsigned aid = 1; aid <= ap->limit; ++aid) {
            if (meta->tim & (1u << aid)) {
                ++ap->clients[aid - 1].stats.tim_beacons;
            }
        }
    }
    cedarmac_ap_stats_t *s = tx_stats(ap, meta);
    if (s) {
        s->in_flight = started;
        if (started) {
            ++s->attempts;
            s->retries += attempt != 0;
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
            charge_airtime(ap, meta, attempt);
#endif
        } else {
            ++s->tx_errors;
        }
    }
}
#endif

void softap_set_inactive(softap_t *ap, uint16_t seconds)
{
    ap->inactive_us = seconds ? (int64_t)seconds * 1000000 : IDLE_US;
}

static void open_port(softap_t *ap, client_t *c)
{
    if (c->associated && !c->online && (!ap->auth || ap_auth_ready(ap->auth, c->aid))) {
        c->online = true;
#if defined(CONFIG_CEDARMAC_AP_STATS) || defined(CONFIG_CEDARMAC_LINK_QUALITY)
        ++ap->association;
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
        c->stats.association = ap->association;
#endif
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
        c->quality = (cedarmac_link_quality_t){.association = ap->association};
#endif
        notify(ap, c, AP_ONLINE);
    }
}

static uint8_t *header(const softap_t *ap, uint8_t *f, uint8_t type, const uint8_t *dest)
{
    memset(f, 0, HEADER);
    f[0] = type;
    memcpy(f + RA, dest, 6);
    memcpy(f + TA, ap->mac, 6);
    memcpy(f + ADDR3, ap->mac, 6);
    return f + HEADER;
}

#if defined(CONFIG_CEDARMAC_AP_TX_AMPDU) || defined(CONFIG_CEDARMAC_AP_RX_AMPDU)
static void delba(softap_t *ap, client_t *c, uint8_t tid, bool initiator, uint16_t reason)
{
    uint8_t del[HEADER + 6];
    uint8_t *body = header(ap, del, FC_ACTION, c->mac);
    body[0] = 3;
    body[1] = 2;
    put16(body + 2, (tid << 12) | (initiator ? 1 << 11 : 0));
    put16(body + 4, reason);
    enqueue(ap, c->aid, AP_CONTROL, del, sizeof(del));
}
#endif

void softap_tick(softap_t *ap, int64_t now)
{
    if (ap->auth) {
        personal_poll();
    }
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
#ifdef CONFIG_CEDARMAC_FRAGMENT
        fragment_expire(&c->fragment, now / 1000);
#endif
        if (ap->pending_sae[i].exchange && now >= ap->pending_sae[i].until) {
            clear_sae(&ap->pending_sae[i]);
        }
        if (!c->aid) {
            continue;
        }
        if (c->sa_query.until_ms) {
            if (now / 1000 > c->sa_query.until_ms + AUTH_US / 1000) {
                c->sa_query = (sa_query_t){0};
            } else {
                query_action(ap, c, now, NULL, 0);
            }
        }
        if (c->ft && now >= c->ft->until) {
            ap_auth_cancel_ft(ap->auth, c->aid);
            clear_exchange(c);
        }
        int64_t timeout = c->online ? ap->inactive_us : c->associated ? KEY_US : AUTH_US;
        if (now - c->last_rx >= timeout || (ap->auth && ap_auth_failed(ap->auth, c->aid))) {
            forget(ap, c, c->online ? REASON_INACTIVE : REASON_KEY_TIMEOUT);
        } else {
            open_port(ap, c);
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
            for (unsigned tid = 0; tid < 8 && c->eligible_tids; ++tid) {
                if (tx_ba_poll(&c->tx_ba[tid], now / 1000)) {
                    delba(ap, c, tid, true, 39);
                }
            }
#endif
        }
    }
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    for (unsigned i = 0; i < WMAC_AP_BA_SLOTS; ++i) {
        rx_ba_t *ba = &ap->ba[i];
        if (rx_ba_poll(ba, now / 1000)) {
            client_t *c = &ap->clients[ba->aid - 1];
            rx_ba_finish(ba, ap->configure_ba, now / 1000);
            delba(ap, c, ba->tid, false, 39);
        }
    }
#endif
}

static void query_action(softap_t *ap, client_t *c, int64_t now, const uint8_t *body, size_t len)
{
    uint8_t f[HEADER + 4];
    uint8_t *out = header(ap, f, FC_ACTION, c->mac);
    if (body ? sa_query_reply(&c->sa_query, now / 1000, body, len, out) :
               sa_query_request(&c->sa_query, now / 1000, out)) {
        enqueue(ap, c->aid, AP_CONTROL, f, sizeof(f));
    }
}

bool softap_disconnect(softap_t *ap, unsigned aid)
{
    if (!ap || aid > ap->limit || (aid && !ap->clients[aid - 1].associated)) {
        return false;
    }
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
        if (!c->associated || (aid && c->aid != aid)) {
            continue;
        }
        // Always revoke local access, even if the management queue is
        // full. The notification goes to this member's unicast address.
        uint8_t f[HEADER + 2 + 16];
        put16(header(ap, f, FC_DEAUTH, c->mac), REASON_LEAVING);
        size_t len = HEADER + 2;
        if (ap_auth_uses_pmf(ap->auth, c->aid)) {
            // Seal before revoking the key. Retries need only the ciphertext.
            len = ap_auth_protect_mgmt(ap->auth, c->aid, f, len, sizeof(f));
        }
        forget(ap, c, REASON_LEAVING);
        if (len) {
            enqueue(ap, 0, AP_CONTROL, f, len);
        }
    }
    return true;
}

static bool send_key(void *ctx, unsigned aid, const uint8_t *data, size_t len, bool encrypt)
{
    softap_t *ap = ctx;
    if (!aid || aid > ap->limit || len > 1500) {
        return false;
    }
    client_t *c = &ap->clients[aid - 1];
    uint8_t f[STA_MAX_TX];
    uint8_t *p = header(ap, f, FC_DATA, c->mac);
    f[1] = FROM_DS;
    memcpy(p, snap, sizeof(snap));
    p[6] = EAPOL >> 8;
    p[7] = EAPOL & 255;
    memcpy(p + 8, data, len);
    // Initial handshake traffic goes behind the association reply. A
    // protected rekey also follows the client's power-save buffering rules.
    return enqueue(ap, aid, encrypt ? AP_REKEY : AP_CONTROL, f, HEADER + 8 + len);
}

static uint8_t *tag(uint8_t *p, uint8_t id, const uint8_t *bytes, uint8_t len)
{
    p[0] = id;
    p[1] = len;
    memcpy(p + 2, bytes, len);
    return p + 2 + len;
}

static void cancel_suggestion(client_t *c)
{
    c->pending_btm = false;
    c->transition = (cedarmac_transition_t){0};
}

static void cancel_suggestions(softap_t *ap)
{
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
        if (c->pending_btm) {
            cancel_suggestion(c);
        }
    }
}

uint8_t softap_secondary(const softap_t *ap)
{
    return ap->secondary;
}

static size_t ht_elements(const softap_t *ap, uint8_t *out, bool narrow)
{
    bool mixed = false;
    for (unsigned i = 0; i < ap->limit; ++i) {
        const client_t *c = &ap->clients[i];
        if (c->associated) {
            mixed |= !c->ht.mcs;
            narrow |= !c->ht.secondary;
        }
    }
    return ht_bss(out, ap->channel, ap->secondary, mixed, narrow);
}

void softap_set_country(softap_t *ap, uint16_t channels, const uint8_t *country_ie)
{
    ap->channels = channels;
    if (country_ie) {
        memcpy(ap->country, country_ie, sizeof(ap->country));
    } else {
        memset(ap->country, 0, sizeof(ap->country));
    }
    // A queued response could still advertise the previous country.
    for (packet_t **at = &ap->queue; *at;) {
        if ((*at)->bytes[0] == FC_PROBE_RESP) {
            discard(ap, at);
        } else {
            at = &(*at)->next;
        }
    }
}

static int64_t bss_time(const softap_t *ap, int64_t now)
{
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    return now - ap->tsf_origin;
#else
    (void)ap;
    return now;
#endif
}

bool softap_switch_due(softap_t *ap, uint8_t channel, uint8_t count, int64_t now)
{
    if (ap->secondary || !sta_in_channels(ap->channels, channel) || channel == ap->channel) {
        return false;
    }
    if (!ap->target) {
        // Include the very next beacon. A late transmit slot must not
        // shift the switch time once a countdown has gone on the air.
        int64_t first = ap->next_beacon > now ? ap->next_beacon : now - bss_time(ap, now) % ap->beacon_us;
        ap->switch_at = first + (count ? count : 3) * ap->beacon_us;
        ap->target = channel;
        cancel_suggestions(ap);
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
        for (unsigned i = 0; i < ap->limit; ++i) {
            client_t *c = &ap->clients[i];
            c->pending_rm = false;
            c->measurement = (cedarmac_measurement_t){0};
        }
#endif
    }
    return ap->target == channel && now >= ap->switch_at;
}

static void discard_old_channel_ies(softap_t *ap)
{
    for (packet_t **at = &ap->queue; *at;) {
        uint8_t type = (*at)->bytes[0];
        if (type == FC_PROBE_RESP || type == FC_ASSOC_RESP || type == FC_REASSOC_RESP) {
            discard(ap, at);
        } else {
            at = &(*at)->next;
        }
    }
}

void softap_switched(softap_t *ap, bool tuned)
{
    if (tuned && ap->target) {
        ap->channel = ap->target;
        discard_old_channel_ies(ap);
    }
    ap->target = 0;
    ap->switch_at = 0;
}

#ifdef CONFIG_CEDARMAC_MBO
bool softap_set_mbo(softap_t *ap, cedarmac_mbo_policy_t policy)
{
    if (!ap || (unsigned)policy > CEDARMAC_MBO_DISALLOW_RSSI ||
        (!ap->mbo_allowed && policy != CEDARMAC_MBO_DISABLED)) {
        return false;
    }
    ap->mbo = policy;
    if (policy == CEDARMAC_MBO_DISABLED) {
        for (unsigned i = 0; i < ap->limit; ++i) {
            ap->clients[i].mbo = (cedarmac_mbo_peer_t){0};
        }
    }
    return true;
}

bool softap_get_mbo(softap_t *ap, unsigned aid, cedarmac_mbo_peer_t *peer)
{
    if (!ap || !aid || aid > ap->limit || !peer) {
        return false;
    }
    const client_t *c = &ap->clients[aid - 1];
    if (!c->online || !c->mbo.cellular) {
        return false;
    }
    *peer = c->mbo;
    return true;
}
#endif

bool softap_set_neighbors(softap_t *ap, const cedarmac_neighbor_t *entries, size_t count)
{
    if (!ap || !neighbors_set(&ap->neighbors, entries, count, ap->mac)) {
        return false;
    }
    cancel_suggestions(ap);
    if (!count) {
        ap->btm = false;
    }
    return true;
}

bool softap_set_btm(softap_t *ap, bool enabled)
{
    if (!ap || (enabled && !ap->neighbors.count)) {
        return false;
    }
    ap->btm = enabled;
    if (!enabled) {
        cancel_suggestions(ap);
    }
    return true;
}

static bool radio_measurement(const softap_t *ap)
{
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    (void)ap;
    return true; // Initiate measurements even without a configured neighbor list.
#else
    return ap->neighbors.count != 0;
#endif
}

static uint16_t capabilities(const softap_t *ap)
{
    return ESS | (ap->auth ? PRIVACY : 0) | (radio_measurement(ap) ? RM_CAPABLE : 0);
}

static uint8_t *mobility_ies(const softap_t *ap, uint8_t *p)
{
    if (radio_measurement(ap)) {
        p = tag(p, RM_CAPABILITIES, (uint8_t[5]){ap->neighbors.count ? RM_NEIGHBORS : 0}, 5);
    }
#ifdef CONFIG_CEDARMAC_MBO
    p += mbo_ap(p, ap->mbo);
#endif
    if (ap->btm) {
        p = tag(p, EXT_CAPS_IE, (uint8_t[]){0, 0, EXT_BSS_TRANSITION}, 3);
    }
    return p;
}

static size_t advertise(softap_t *ap, uint8_t *f, const uint8_t *dest, int64_t now, softap_tx_t *meta)
{
    bool beacon = !dest;
    uint64_t tsf = bss_time(ap, now);
    uint8_t *p = header(ap, f, beacon ? FC_BEACON : FC_PROBE_RESP, dest ? dest : broadcast);
    for (unsigned i = 0; i < 8; ++i) {
        *p++ = tsf >> (8 * i);
    }
    put16(p, ap->beacon_us / 1024);
    put16(p + 2, capabilities(ap));
    p = tag(p + 4, 0, ap->ssid, beacon && ap->hidden ? 0 : ap->ssid_len);
    p = tag(p, 1, rates, sizeof(rates));
    p = tag(p, 3, &ap->channel, 1);
    if (beacon) {
        // AID zero is reserved for group traffic. Omit a trailing zero octet.
        _Static_assert(SOFTAP_MAX_CLIENTS < 16, "TIM bitmap capacity");
        uint16_t bitmap = 0;
        for (unsigned i = 1; i <= ap->limit; ++i) {
            if (indicate_traffic(ap, i)) {
                bitmap |= 1u << i;
            }
        }
        // Count elapsed target beacon times, including any that the
        // transmitter missed. Only a DTIM can release buffered group data.
        unsigned slot = (tsf / ap->beacon_us) % ap->dtim_period;
        uint8_t count = (ap->dtim_origin + ap->dtim_period - slot) % ap->dtim_period;
        uint8_t tim[] = {count, ap->dtim_period, !count && ap->pending[0], bitmap, bitmap >> 8};
        p = tag(p, 5, tim, tim[4] ? 5 : 4);
#ifdef CONFIG_CEDARMAC_AP_STATS
        meta->tim = bitmap;
#else
        (void)meta;
#endif
        ap->group_ready = count ? 0 : ap->pending[0];
    }
    if (ap->country[0]) {
        p = tag(p, 7, ap->country, sizeof(ap->country));
    }
    if (beacon && ap->target && ap->switch_at > now) {
        uint8_t count = (ap->switch_at - now + ap->beacon_us - 1) / ap->beacon_us;
        p = tag(p, 37, (uint8_t[]){0, ap->target, count}, 3);
    }
    p = tag(p, 42, (const uint8_t[]){0}, 1); // ERP, no protection required
    if (ap->auth) {
        memcpy(p, ap->rsn, ap->rsn_len);
        p += ap->rsn_len;
    }
    uint8_t *extra_rates = p;
    p = tag(p, 50, extended, sizeof(extended));
    if (ap->sae_only && ap->pwe == CEDAR_SAE_H2E) {
        ++extra_rates[1];
        *p++ = 0x80 | 123; // SAE H2E-only BSS membership selector
    }
    if (ap->ht20) {
        p += ht_elements(ap, p, false);
    }
    p = mobility_ies(ap, p);
    if (ap->wmm) {
        p += wmm_parameters(p, ap->uapsd);
    }
    return p - f;
}

typedef struct {
    const uint8_t *name, *rsn, *rsnxe, *ht, *ext, *mdie, *ftie, *owe_dh;
    bool wpa, have_rates, have_extended;
#ifdef CONFIG_CEDARMAC_MBO
    const uint8_t *mbo;
#endif
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    const uint8_t *rm;
#endif
    const uint8_t *wmm;
    uint16_t rates;
} request_t;

// ESP-IDF 6.1.1 sends a base RSNE before the authenticated FT RSNE.
// The former can advertise optional SPP A-MSDU support. Require the
// same version, ciphers, AKM and management frame protection, and one
// PMKID in the FT element. Hostap verifies the complete FT exchange.
static bool ft_rsn_pair(const uint8_t *base, const uint8_t *ft)
{
    enum { MFPC = 1 << 7, SPP_CAPABLE = 1 << 10 };
    bool pmf = base[1] == 26 && ft[1] == 42;
    if (pmf) {
        if (le16(base + 22) || memcmp(base + 24, "\x00\x0f\xac\x06", 4) ||
            memcmp(base + 24, ft + 40, 4)) {
            return false;
        }
    } else if (base[1] != 20 || ft[1] != 38) {
        return false;
    }
    unsigned caps = pmf ? MFPC : 0;
    return !memcmp(base + 2, ft + 2, 18) && le16(ft + 8) == 1 && le16(ft + 14) == 1 &&
           (le16(base + 20) & ~SPP_CAPABLE) == caps && le16(ft + 20) == caps &&
           le16(ft + 22) == 1;
}

static bool parse(request_t *r, const uint8_t *p, size_t len, bool ft_reassoc)
{
    ie_reader_t reader = {p, len};
    const uint8_t *ie;
    while ((ie = ie_next(&reader))) {
        switch (ie[0]) {
        case 0:
            if (r->name || ie[1] > STA_MAX_SSID) {
                return false;
            }
            r->name = ie;
            break;
        case 1:
        case 50: {
            bool *seen = ie[0] == 1 ? &r->have_rates : &r->have_extended;
            if (*seen || !ie[1] || (ie[0] == 1 && ie[1] > 8)) {
                return false;
            }
            *seen = true;
            for (unsigned i = 0; i < ie[1]; ++i) {
                r->rates |= tx_rate_mask(ie[i + 2] & 0x7f);
            }
            break;
        }
        case 54:
            if (r->mdie || ie[1] != 3) {
                return false;
            }
            r->mdie = ie;
            break;
        case 55:
            if (r->ftie) {
                return false;
            }
            r->ftie = ie;
            break;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
        case RM_CAPABILITIES:
            if (r->rm || ie[1] != 5) {
                return false;
            }
            r->rm = ie;
            break;
#endif
        case EXT_CAPS_IE:
            if (r->ext) {
                return false;
            }
            r->ext = ie;
            break;
        case 45:
            if (r->ht || ie[1] != 26) {
                return false;
            }
            r->ht = ie + 2;
            break;
        case 48:
            if (r->rsn && (!ft_reassoc || !ft_rsn_pair(r->rsn, ie))) {
                return false;
            }
            r->rsn = ie;
            break;
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP
        case 255:
            if (ie[1] && ie[2] == 32) { // OWE Diffie-Hellman Parameter element
                if (r->owe_dh) {
                    return false;
                }
                r->owe_dh = ie;
            }
            break;
#endif
        case 244:
            if (r->rsnxe || !ie[1] || ie[1] != 1 + (ie[2] & 15)) {
                return false;
            }
            r->rsnxe = ie;
            break;
        case 221:
#ifdef CONFIG_CEDARMAC_MBO
            if (mbo_ie(ie)) {
                if (r->mbo) {
                    return false;
                }
                r->mbo = ie;
            }
#endif
            if (ie[1] >= 4 && !memcmp(ie + 2, "\x00\x50\xf2\x01", 4)) {
                r->wpa = true;
            }
            if (ie[1] >= 5 && !memcmp(ie + 2, "\x00\x50\xf2\x02\x00", 5)) {
                if (r->wmm || ie[1] != 7 || ie[7] != 1) {
                    return false;
                }
                r->wmm = ie;
            }
            break;
        }
    }
    return !reader.left && r->name && r->have_rates && r->rates;
}

static bool matches(const softap_t *ap, const uint8_t *name)
{
    return name[1] == ap->ssid_len && !memcmp(name + 2, ap->ssid, ap->ssid_len);
}

static uint16_t client_tx_rates(const softap_t *ap, const client_t *c)
{
    // Keep the peer's full capabilities for esp_wifi_ap_get_sta_list().
    return ap->disable_11b ? c->supported & TX_OFDM_MASK : c->supported;
}

static void probe(softap_t *ap, const uint8_t *f, size_t len, int64_t now)
{
    request_t r = {0};
    if ((!same(f + RA, ap->mac) && !is_broadcast(f + RA)) ||
        (!same(f + ADDR3, ap->mac) && !is_broadcast(f + ADDR3)) ||
        !parse(&r, f + HEADER, len - HEADER, false) ||
        (ap->disable_11b && !(r.rates & (1u << TX_OFDM_6))) ||
        (r.name[1] ? !matches(ap, r.name) : ap->hidden)) {
        return;
    }
    if (ap->on_probe) {
        ap->on_probe(f + TA);
    }
    uint8_t response[MGMT_LEN];
    size_t n = advertise(ap, response, f + TA, now, NULL);
    enqueue(ap, 0, AP_CONTROL, response, n);
}

static void init_client(client_t *c, unsigned aid, const uint8_t *mac)
{
    c->aid = aid;
    memcpy(c->mac, mac, 6);
    memset(c->rx_seq, 0xff, sizeof(c->rx_seq));
}

static ft_exchange_t *ft_save(const uint8_t *f, size_t len, const uint8_t *reply,
                              size_t reply_len, int64_t until)
{
    if (len < HEADER || len > STA_MAX_TX || reply_len > STA_MAX_TX) {
        return NULL;
    }
    size_t body = len - HEADER;
    ft_exchange_t *x = malloc(sizeof(*x) + body + reply_len);
    if (x) {
        x->until = until;
        x->seq = le16(f + SEQUENCE);
        x->type = f[0];
        x->request_len = body;
        x->reply_len = reply_len;
        memcpy(x->bytes, f + HEADER, body);
        memcpy(x->bytes + body, reply, reply_len);
    }
    return x;
}

static bool ft_repeat(softap_t *ap, client_t *c, const uint8_t *f, size_t len, int64_t now)
{
    const ft_exchange_t *x = c->ft;
    if (!x || x->type != f[0]) {
        return false;
    }
    // A MAC retry preserves sequence control. A response timeout may
    // cause the same request to be sent with a new sequence number.
    // Neither should replace hostap's transaction or extend its lifetime.
    if (now < x->until && len == (size_t)HEADER + x->request_len &&
        !memcmp(x->bytes, f + HEADER, x->request_len)) {
        enqueue(ap, c->aid, AP_CONTROL, x->bytes + x->request_len, x->reply_len);
        return true;
    }
    // Discard conflicting retries without consuming the original.
    return (f[1] & RETRY) && x->seq == le16(f + SEQUENCE);
}

static bool sae_proven(softap_t *ap, const client_t *c, int64_t now)
{
    const sae_pending_t *slot = ap->pwe ? pending_sae(ap, c->mac, false, now) : NULL;
    return slot && cedar_sae_keys(slot->exchange);
}

// Anyone can start a join. When the AP is full, give up the oldest one
// that did not reach association, then the oldest unfinished handshake.
// Both get enough time for a real client to make progress.
static void reclaim_client(softap_t *ap, int64_t now)
{
    client_t *oldest = NULL;
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
        if (!c->aid) {
            return;
        }
        int64_t grace = c->associated ? HANDSHAKE_GRACE_US : JOIN_GRACE_US;
        if (c->online || now - c->admitted < grace || sae_proven(ap, c, now)) {
            continue;
        }
        if (!oldest || (c->associated == oldest->associated ? c->admitted < oldest->admitted :
                                                              oldest->associated)) {
            oldest = c;
        }
    }
    if (oldest) {
        forget(ap, oldest, REASON_KEY_TIMEOUT);
    }
}

// Repeating an unfinished join must not renew its claim on the slot.
static int64_t claim_time(const client_t *c, int64_t now)
{
    return c->online ? now : c->admitted;
}

static client_t *admit(softap_t *ap, const uint8_t mac[6], int64_t now)
{
    client_t *c = find(ap, mac);
    if (!c) {
        reclaim_client(ap, now);
    }
    for (unsigned i = 0; !c && i < ap->limit; ++i) {
        if (!ap->clients[i].aid) {
            c = &ap->clients[i];
            init_client(c, i + 1, mac);
            c->admitted = now;
            notify(ap, c, AP_AUTHENTICATED);
        }
    }
    return c;
}

static void sae_reject(softap_t *ap, const uint8_t mac[6], unsigned seq, unsigned status,
                       unsigned group)
{
    uint8_t reply[HEADER + 8];
    uint8_t *body = header(ap, reply, FC_AUTH, mac);
    put16(body, 3);
    put16(body + 2, seq);
    put16(body + 4, status);
    put16(body + 6, group);
    enqueue(ap, 0, AP_CONTROL, reply, HEADER + (status == 77 ? 8 : 6));
}

static void sae_challenge(softap_t *ap, const uint8_t mac[6], bool h2e)
{
    uint8_t reply[HEADER + 8 + 3 + AP_SAE_TOKEN_LEN];
    uint8_t *body = header(ap, reply, FC_AUTH, mac);
    put16(body, 3);
    put16(body + 2, 1);
    put16(body + 4, CEDAR_SAE_TOKEN);
    put16(body + 6, CEDAR_SAE_GROUP);
    uint8_t *p = body + 8;
    if (h2e) {
        *p++ = 255; // Anti-Clogging Token Container element
        *p++ = 1 + AP_SAE_TOKEN_LEN;
        *p++ = SAE_TOKEN_EXT;
    }
    if (ap_auth_sae_token(ap->auth, mac, p)) {
        enqueue(ap, 0, AP_CONTROL, reply, p + AP_SAE_TOKEN_LEN - reply);
    }
}

// Separate a token of our own fixed size from the commit. It precedes the
// scalar with hunting-and-pecking and follows the element with H2E.
static const uint8_t *sae_split_token(const uint8_t *payload, size_t n, bool h2e,
                                      uint8_t commit[CEDAR_SAE_COMMIT_LEN])
{
    if (n != CEDAR_SAE_COMMIT_LEN + AP_SAE_TOKEN_LEN + (h2e ? 3 : 0)) {
        return NULL;
    }
    if (!h2e) {
        memcpy(commit, payload, 2);
        memcpy(commit + 2, payload + 2 + AP_SAE_TOKEN_LEN, CEDAR_SAE_COMMIT_LEN - 2);
        return payload + 2;
    }
    const uint8_t *ie = payload + CEDAR_SAE_COMMIT_LEN;
    if (ie[0] != 255 || ie[1] != 1 + AP_SAE_TOKEN_LEN || ie[2] != SAE_TOKEN_EXT) {
        return NULL;
    }
    memcpy(commit, payload, CEDAR_SAE_COMMIT_LEN);
    return ie + 3;
}

static void sae_authenticate(softap_t *ap, const uint8_t *f, size_t len, int64_t now)
{
    const uint8_t *mac = f + TA, *payload = f + HEADER + 6;
    size_t n = len - HEADER - 6;
    unsigned seq = le16(f + HEADER + 2), status = le16(f + HEADER + 4);
    bool hash = status == CEDAR_SAE_HASH;
    if ((seq != 1 && seq != 2) || (status && !(seq == 1 && hash))) {
        return;
    }
    if (seq == 1 && !(ap->pwe & (hash ? CEDAR_SAE_H2E : CEDAR_SAE_HUNT))) {
        sae_reject(ap, mac, seq, 13, 0);
        return;
    }
    sae_pending_t *slot = pending_sae(ap, mac, seq == 1, now);
    if (seq == 1) {
        if (n < 2) {
            return;
        }
        if (le16(payload) != CEDAR_SAE_GROUP) {
            sae_reject(ap, mac, seq, 77, le16(payload));
            return;
        }
        uint8_t commit[CEDAR_SAE_COMMIT_LEN];
        const uint8_t *token = NULL;
        if (n != CEDAR_SAE_COMMIT_LEN) {
            token = sae_split_token(payload, n, hash, commit);
            if (!token) {
                return;
            }
            payload = commit;
            n = sizeof(commit);
        }
        if ((!slot || !slot->exchange) && sae_crowded(ap)) {
            uint8_t expected[AP_SAE_TOKEN_LEN];
            if (!token || !ap_auth_sae_token(ap->auth, mac, expected) ||
                memcmp(token, expected, sizeof(expected))) {
                sae_challenge(ap, mac, hash);
                return;
            }
        }
        if (!slot) {
            slot = reclaim_sae(ap, now);
        }
        if (!slot) {
            sae_reject(ap, mac, seq, 17, 0);
            return;
        }
        if (slot->exchange) {
            // Only an exact retry may reuse our earlier commit.
            if (slot->h2e != hash || !cedar_sae_commit(slot->exchange, payload, n)) {
                return;
            }
        } else {
            slot->exchange = ap_auth_sae_begin(ap->auth, mac, ap->ssid, ap->ssid_len, hash);
            if (!cedar_sae_commit(slot->exchange, payload, n)) {
                clear_sae(slot);
                return;
            }
            slot->h2e = hash;
            memcpy(slot->mac, mac, 6);
            slot->until = now + AUTH_US;
        }
    } else {
        if (!slot || !cedar_sae_confirm(slot->exchange, payload, n)) {
            return;
        }
        client_t *c = admit(ap, mac, now);
        if (!c) {
            clear_sae(slot);
            sae_reject(ap, mac, seq, 17, 0);
            return;
        }
        if (!c->associated) {
            c->last_rx = now;
        }
    }
    uint8_t reply[HEADER + 6 + CEDAR_SAE_COMMIT_LEN];
    uint8_t *body = header(ap, reply, FC_AUTH, mac);
    size_t used = cedar_sae_write(slot->exchange, seq, body, sizeof(reply) - HEADER);
    if (used) {
        enqueue(ap, 0, AP_CONTROL, reply, HEADER + used);
    }
}

static void authenticate(softap_t *ap, const uint8_t *f, size_t len, int64_t now)
{
    if (len < HEADER + 6) {
        return;
    }
    unsigned algorithm = le16(f + HEADER);
    if (algorithm == 3 && ap->pwe) {
        sae_authenticate(ap, f, len, now);
        return;
    }
    if (le16(f + HEADER + 2) != 1 || le16(f + HEADER + 4)) {
        return;
    }
    bool fast = algorithm == 2 && ap->ft;
    if (fast && (len == HEADER + 6 || len > STA_MAX_TX)) {
        return;
    }
    // Cached SAE starts with Open System authentication. Association
    // still requires a matching PMKID and a new four-way handshake.
    unsigned status = algorithm && !fast ? 13 : 0;
    client_t *c = find(ap, f + TA);
    int64_t admitted = c ? claim_time(c, now) : now;
    if (!status) {
        if (!fast && c && c->associated && !(f[1] & RETRY) &&
            !ap_auth_uses_pmf(ap->auth, c->aid)) {
            forget(ap, c, REASON_PREVIOUS_AUTH);
            c = NULL;
        }
        if (ap->pwe) {
            clear_sae(pending_sae(ap, f + TA, false, now));
        }
        if (!c) {
            c = admit(ap, f + TA, now);
            if (c) {
                c->admitted = admitted;
            }
        }
        if (!c) {
            status = 17; // No free association IDs.
        } else if (!c->associated) {
            c->last_rx = now;
            c->fast = fast;
            if (!fast && c->ft) {
                ap_auth_cancel_ft(ap->auth, c->aid);
                clear_exchange(c);
            }
        }
    }
    uint8_t reply[HEADER + 6 + AP_FT_IE_SPACE];
    uint8_t *body = header(ap, reply, FC_AUTH, f + TA);
    size_t used = 0;
    if (!status && fast) {
        if (ft_repeat(ap, c, f, len, now)) {
            return;
        }
        clear_exchange(c);
        status = ap_auth_ft(ap->auth, c->aid, c->mac, ap->channel,
                            f + HEADER + 6, len - HEADER - 6, body + 6, &used);
    }
    put16(body, algorithm);
    put16(body + 2, 2);
    put16(body + 4, status);
    if (!status && fast) {
        c->ft = ft_save(f, len, reply, HEADER + 6 + used, now + AP_FT_REASSOC_TU * 1024);
        if (!c->ft) {
            ap_auth_cancel_ft(ap->auth, c->aid);
            return;
        }
    }
    enqueue(ap, c ? c->aid : 0, AP_CONTROL, reply, HEADER + 6 + used);
}

// Stay narrow for the rest of this BSS. The radio task observes the
// changed offset and retunes before transmitting the next frame.
static void narrow_bss(softap_t *ap)
{
    if (!ap->secondary) {
        return;
    }
    ap->secondary = 0;
    ++ap->epoch; // In-flight pairs and retries still have the old PHY width.
    discard_old_channel_ies(ap);
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
        if (c->ht.secondary) {
            c->ht.secondary = 0;
            c->ht.short40 = false;
            c->rates = tx_link_rates(&c->ht, c->rates.rate[0] & 7,
                                     tx_select_rates(client_tx_rates(ap, c), TX_CCK_1));
        }
    }
}

static void associate(softap_t *ap, client_t *c, const uint8_t *f, size_t len, int64_t now)
{
    bool reassoc = f[0] == FC_REASSOC_REQ;
    size_t fixed = HEADER + (reassoc ? 10 : 4);
    request_t r = {0};
    if (!c || len < fixed) {
        return;
    }
    if (reassoc && ft_repeat(ap, c, f, len, now)) {
        return;
    }
    bool retry = c->associated && !c->fast && !c->ft && (f[1] & RETRY) &&
                 c->assoc_seq == le16(f + SEQUENCE);
    int64_t ft_until = c->ft && c->ft->type == FC_AUTH ? c->ft->until : 0;
    bool fast = ft_until > now;
    if (!parse(&r, f + fixed, len - fixed, fast && reassoc) || !matches(ap, r.name)) {
        return;
    }
    uint16_t caps = le16(f + HEADER);
    unsigned status = (caps & 3) != ESS || !le16(f + HEADER + 2) ? 10 : 0;
#ifdef CONFIG_CEDARMAC_MBO
    cedarmac_mbo_peer_t mbo = {0};
    if (ap->mbo && r.mbo && !mbo_association(&mbo, r.mbo)) {
        status = 40;
    }
    if (ap->mbo > CEDARMAC_MBO_ACCEPT && !retry) {
        status = 17; // Reject new associations. Keep the current clients.
    }
#endif
    // The SDK keeps 11b in the Supported Rates IE even when it sends
    // management and group traffic at 6 Mbps. Require that rate too.
    if (!status && ap->disable_11b && !(r.rates & (1u << TX_OFDM_6))) {
        status = 18;
    }
    // The client must support every basic rate advertised by this BSS.
    for (unsigned i = 0; !status && i < sizeof(rates); ++i) {
        if ((rates[i] & 0x80) && !(r.rates & tx_rate_mask(rates[i] & 0x7f))) {
            status = 18;
        }
    }
    if (r.wpa || (ap->auth ? !r.rsn : (caps & PRIVACY) || r.rsn)) {
        status = 40;
    }
    if (fast ? (!reassoc || !r.mdie || !r.ftie) : (r.ftie || (!c->associated && c->fast))) {
        status = 40;
    }
    if (!status && !fast && !retry && c->associated && ap_auth_uses_pmf(ap->auth, c->aid)) {
        // An unprotected request cannot replace a live PMF association.
        sa_query_start(&c->sa_query, now / 1000);
        if (now / 1000 < c->sa_query.until_ms) {
            status = 30; // Temporary rejection with association comeback time.
        }
    }
    if (!status && !retry) {
        sae_pending_t *slot = ap->pwe ? pending_sae(ap, c->mac, false, now) : NULL;
        ap_auth_request_t request = {
            .rsn = r.rsn, .rsnxe = r.rsnxe, .mdie = r.mdie, .ies = f + fixed,
            .owe_dh = r.owe_dh, .len = len - fixed, .fast = fast,
            .h2e = slot && slot->h2e,
            .sae = slot ? cedar_sae_keys(slot->exchange) : NULL,
        };
        if (c->associated && !fast) {
            uint8_t aid = c->aid;
            int64_t admitted = claim_time(c, now);
            forget(ap, c, REASON_PREVIOUS_AUTH);
            init_client(c, aid, f + TA);
            c->admitted = admitted;
        }
        clear_exchange(c);
        if (ap->auth) {
            status = ap_auth_prepare(ap->auth, c->aid, c->mac, ap->channel, &request);
        }
        if (!status && c->associated) {
            // A returning station can still have an active entry. Retire
            // its old queues only after hostap accepted the new request.
            uint8_t aid = c->aid;
            int64_t admitted = claim_time(c, now);
            retire_client(ap, c, REASON_PREVIOUS_AUTH);
            init_client(c, aid, f + TA);
            c->admitted = admitted;
        }
        if (!status) {
            clear_sae(slot);
        }
    }
    uint8_t reply[MGMT_LEN + AP_FT_IE_SPACE];
    uint8_t *p = header(ap, reply, reassoc ? FC_REASSOC_RESP : FC_ASSOC_RESP, c->mac);
    put16(p, capabilities(ap));
    put16(p + 2, status);
    put16(p + 4, status ? 0 : 0xc000 | c->aid);
    p = tag(p + 6, 1, rates, sizeof(rates));
    p = tag(p, 50, extended, sizeof(extended));
    if (status == 30) {
        uint8_t comeback[5] = {3};
        put16(comeback + 1, (c->sa_query.until_ms * 1000 - now + 1023) / 1024 + 1);
        p = tag(p, 56, comeback, sizeof(comeback));
        enqueue(ap, c->aid, AP_CONTROL, reply, p - reply);
        query_action(ap, c, now, NULL, 0);
        return;
    }
    if (!status && ap->auth) {
        size_t used;
        if (!ap_auth_assoc_ies(ap->auth, c->aid, f + fixed, len - fixed, reassoc, p, &used)) {
            return;
        }
        p += used;
    }
    bool wmm = retry ? c->wmm : ap->wmm && r.wmm;
    ht_link_t ht = {0};
    if (retry) {
        ht = c->ht;
    } else if (ap->ht20 && wmm && r.ht && (r.ht[3] & 1)) {
        ht.mcs = r.ht[3];
        ht.ampdu_params = r.ht[2] & 0x1f;
        ht.short20 = r.ht[0] & 0x20;
        if (!status && (r.ht[1] & 0x40)) { // Forty MHz Intolerant
            narrow_bss(ap);
        }
        if (ap->secondary && (r.ht[0] & 2)) {
            ht.secondary = ap->secondary;
            ht.short40 = r.ht[0] & 0x40;
        }
    }
    if (!status && ht.mcs) {
        p += ht_elements(ap, p, !ht.secondary);
    }
    p = mobility_ies(ap, p);
    if (!status && wmm) {
        p += wmm_parameters(p, ap->uapsd);
    }
    if (!enqueue(ap, c->aid, AP_CONTROL, reply, p - reply) || status) {
        return;
    }
    c->last_rx = now;
    if (retry) {
        return;
    }
    c->associated = true;
#ifdef CONFIG_CEDARMAC_MBO
    c->mbo = mbo;
#endif
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    c->rm_capabilities = (caps & RM_CAPABLE) && r.rm ? r.rm[2] : 0;
#endif
    c->fast = fast;
    if (fast) {
        c->ft = ft_save(f, len, reply, p - reply, ft_until);
    }
    c->wmm = wmm;
    c->btm = r.ext && r.ext[1] >= 3 && (r.ext[4] & EXT_BSS_TRANSITION);
    c->assoc_seq = le16(f + SEQUENCE);
    c->supported = r.rates;
    c->ht = ht;
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    if (ap->uapsd && wmm) {
        uint8_t info = r.wmm[8];
        c->ht.uapsd = info & WMM_UAPSD_ALL;
        c->max_sp = ((info >> 5) & 3) * 2;
        c->trigger_tid = 0xff;
        c->service_left = 0;
    }
#endif
    c->rates = tx_link_rates(&c->ht, 3, tx_select_rates(client_tx_rates(ap, c), TX_CCK_1));
    notify(ap, c, AP_ASSOCIATED);
    if (ap->auth && !ap_auth_start(ap->auth, c->aid)) {
        forget(ap, c, REASON_KEY_TIMEOUT);
        return;
    }
    open_port(ap, c);
}

static softap_tx_result_t send_ethernet(softap_t *ap, const uint8_t *eth, size_t len, unsigned origin);

typedef struct {
    softap_t *ap;
    client_t *client;
    bool four;
} ingress_t;

static bool accepts(const ingress_t *in, const uint8_t *dest)
{
    if ((dest[0] & 1) || same(dest, in->ap->mac)) {
        return true;
    }
#ifdef CONFIG_CEDARMAC_AP_RELAY
    if (in->ap->relay) {
        const client_t *target = destination(in->ap, dest);
        return target && target->online && target != in->client;
    }
#endif
    return false;
}

static bool client_msdu(void *ctx, const dot11_msdu_t *m, bool commit)
{
    const ingress_t *in = ctx;
#ifdef CONFIG_CEDARMAC_AP_WDS
    if (in->four && !wds_forwardable(m->dest, (m->llc[6] << 8) | m->llc[7])) {
        return false;
    }
#endif
    if (!commit) {
        return accepts(in, m->dest);
    }
    softap_t *ap = in->ap;
    sta_ethernet_t packet = dot11_ethernet(m);
    if (!packet.bytes) {
        return false;
    }
#ifdef CONFIG_CEDARMAC_AP_RELAY
    if (ap->relay && !same(m->dest, ap->mac)) {
        softap_tx_result_t queued = send_ethernet(ap, packet.bytes, packet.len, in->client->aid);
        if (!(m->dest[0] & 1)) {
            free(packet.bytes);
            return queued == SOFTAP_TX_QUEUED;
        }
    }
#endif
    // Group traffic also belongs to AP services such as DHCP and ARP.
    ap->deliver(packet);
    return true;
}

static void received(client_t *c, const uint8_t *f, int64_t now)
{
    c->asleep = f[1] & POWER_MGMT;
    c->polled = false;
    c->last_rx = now;
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    if (!c->asleep) {
        c->service_left = 0;
    } else if (!c->service_left && c->ht.uapsd &&
               (f[0] == FC_QOS_DATA || f[0] == FC_QOS_NULL)) {
        unsigned tid = f[data_address_end(f)] & 15;
        uint16_t seq = le16(f + SEQUENCE);
        if ((c->ht.uapsd & wmm_uapsd_bit(tid)) &&
            !((f[1] & RETRY) && tid == c->trigger_tid && seq == c->trigger_seq)) {
            c->trigger_tid = tid;
            c->trigger_seq = seq;
            // A zero Max SP requests all currently buffered delivery units.
            c->service_left = c->max_sp ? c->max_sp : DATA_LIMIT;
#ifdef CONFIG_CEDARMAC_AP_STATS
            ++c->stats.uapsd_triggers;
#endif
        }
    }
#endif
}

// Check the transmitter and its permitted Ethernet sources before
// inserting an MPDU into a reorder window or advancing the pairwise PN.
static bool uplink_allowed(const softap_t *ap, const client_t *c, const uint8_t *f, size_t len)
{
    if (!c || !c->associated || !ap_data_direction(f, true)) {
        return false;
    }
#ifdef CONFIG_CEDARMAC_AP_WDS
    if (f[1] & FROM_DS) {
        if (!ap->wds || !c->online || (f[0] != FC_DATA && f[0] != FC_QOS_DATA) ||
            len < data_header_size(f) ||
            (f[0] == FC_QOS_DATA && (f[data_address_end(f)] & 0x80))) {
            return false;
        }
        const uint8_t *via = wds_ap_station(ap->wds, f + HEADER);
        return via && same(via, c->mac);
    }
#else
    (void)ap;
    (void)len;
#endif
    return true;
}

static unsigned receive_data(softap_t *ap, client_t *c, const rx_mpdu_t *frame, int64_t now,
                             bool reordered)
{
    const uint8_t *f = frame->bytes;
    size_t len = frame->len;
    ingress_t in = {ap, c, (f[1] & FROM_DS) != 0};
    bool qos = f[0] == FC_QOS_DATA || f[0] == FC_QOS_NULL;
    bool null = f[0] == FC_NULL || f[0] == FC_QOS_NULL;
    size_t end = data_address_end(f);
    size_t hdr = end + (qos ? 2 : 0);
    if (len < hdr || !uplink_allowed(ap, c, f, len) ||
        (qos && ((f[end] & 8) || (!null && !c->wmm))) ||
        (null && (len != hdr || (f[1] & PROTECTED))) ||
        !accepts(&in, f + ADDR3)) {
        return 0;
    }
    bool aggregate = qos && (f[end] & 0x80);
    if (aggregate && (null || !c->ht.mcs)) {
        return 0;
    }
    const uint8_t *body = f + hdr;
    size_t n = len - hdr;
    bool encrypted = f[1] & PROTECTED;
    if (encrypted) {
        n = len;
        if (!ap->auth ||
            !(body = ap_auth_decrypt(ap->auth, c->aid, f, hdr, &n, frame->stripped, true))) {
            return 0;
        }
        // Protected traffic under the new PTK confirms the response
        // arrived. No need to retain it for the rest of the deadline.
        if (c->ft && c->ft->type == FC_REASSOC_REQ) {
            clear_exchange(c);
        }
    }
#ifdef CONFIG_CEDARMAC_FRAGMENT
    if (fragmented(f)) {
        unsigned stream = qos ? f[end] & 7 : 16;
        uint16_t seq = le16(f + SEQUENCE);
        dot11_msdu_t part = {f + ADDR3, c->mac, body, n};
        if (((f[1] & RETRY) && (c->rx_seq[stream] >> 4) == (seq >> 4)) ||
            !dot11_fragment(&c->fragment, f, &part, ap->epoch, now / 1000, client_msdu, &in)) {
            return 0;
        }
        received(c, f, now);
        c->rx_seq[stream] = seq;
#ifdef CONFIG_CEDARMAC_AP_STATS
        ++c->stats.reassembled;
#endif
        if (ap->observe) {
            ap->observe(c->aid, frame);
        }
        return c->aid;
    }
#endif
    if (!null && !aggregate && (n < 8 || n > 1508 || memcmp(body, snap, sizeof(snap)))) {
        return 0;
    }
    if (!null && !aggregate && body[6] == 0x88 && body[7] == 0x8e) {
        if (!in.four && ap->auth && same(f + ADDR3, ap->mac) && encrypted == c->online) {
#ifdef CONFIG_CEDARMAC_FRAGMENT
            fragment_clear(&c->fragment);
#endif
            ap_auth_input(ap->auth, c->aid, body + 8, n - 8);
            open_port(ap, c);
        }
        return 0;
    }
    if (!c->online || (!null && encrypted != !!ap->auth)) {
        return 0;
    }
    if (!reordered) {
        received(c, f, now);
    }
    if (null || !ap->deliver) {
        return 0;
    }
    unsigned stream = qos ? f[end] & 15 : 16;
    uint16_t seq = le16(f + SEQUENCE);
    if ((f[1] & RETRY) && seq == c->rx_seq[stream]) {
        return 0;
    }
    dot11_msdu_t m = {f + ADDR3, in.four ? f + HEADER : c->mac, body, n};
    bool sent = aggregate ? dot11_amsdu(c->mac, body, n, client_msdu, &in)
                          : client_msdu(&in, &m, true);
    if (!sent) {
        return 0;
    }
    c->rx_seq[stream] = seq;
#if defined(CONFIG_CEDARMAC_AP_STATS) && defined(CONFIG_CEDARMAC_AP_RX_AMPDU)
    if (frame->phy.aggregate) {
        ++c->stats.rx_ampdu;
        c->stats.rx_ba_received |= 1u << stream;
    }
#endif
    if (ap->observe) {
        ap->observe(c->aid, frame);
    }
    return c->aid;
}

#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
static rx_ba_t *agreement(softap_t *ap, client_t *c, uint8_t tid)
{
    return rx_ba_find(ap->ba, WMAC_AP_BA_SLOTS, c->aid, tid);
}

static bool release_mpdu(void *ctx, const rx_mpdu_t *frame, int64_t now)
{
    softap_t *ap = ctx;
    return receive_data(ap, find(ap, frame->bytes + TA), frame, now * 1000, true) != 0;
}

static unsigned reorder(softap_t *ap, client_t *c, rx_ba_t *ba, const rx_mpdu_t *frame, int64_t now)
{
    const uint8_t *f = frame->bytes;
    size_t n = frame->len;
    size_t hdr = data_header_size(f);
    if (n < hdr + 8 || n > hdr + CEDARMAC_MAX_AMSDU + 16 ||
        !uplink_allowed(ap, c, f, n) || (frame->phy.aggregate && (f[hdr - 2] & 0x80))) {
        return 0;
    }
    // Check integrity before buffering. The ordered release does the
    // final replay check and advances the per-TID packet number.
    if (ap->auth ? !ap_auth_decrypt(ap->auth, c->aid, f, hdr, &n, frame->stripped, false)
                 : (f[1] & PROTECTED)) {
        return 0;
    }
    // Update power state on arrival. Releasing a delayed frame must
    // never undo a more recent sleep indication or PS-Poll.
    received(c, f, now);
    ba->last_ms = now / 1000;
    return rx_window_push(&ba->window, le16(f + SEQUENCE) >> 4, frame, now / 1000) ? c->aid : 0;
}
#endif

static void block_ack(softap_t *ap, client_t *c, const uint8_t *f, size_t len, int64_t now)
{
    if (!c || !c->online || !c->ht.mcs || len < HEADER + 2 || f[24] != 3) {
        return;
    }
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    if (f[25] == 1 && len >= HEADER + 9) {
        uint8_t tid = (le16(f + 29) >> 2) & 15;
        if (tid < 8 && tx_ba_response(&c->tx_ba[tid], f + HEADER, now / 1000)) {
            delba(ap, c, tid, true, 37);
        }
        return;
    }
    if (f[25] == 2 && len >= HEADER + 6 && !(f[27] & 8)) {
        uint8_t tid = f[27] >> 4;
        if (tid < 8) {
            tx_ba_stop(&c->tx_ba[tid]);
        }
        return;
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    if (f[25] == 2 && len >= HEADER + 6 && (f[27] & 8)) {
        rx_ba_t *ba = agreement(ap, c, f[27] >> 4);
        if (ba) {
            rx_ba_finish(ba, ap->configure_ba, now / 1000);
        }
        return;
    }
#endif
    if (f[25] != 0 || len < HEADER + 9) {
        return;
    }
    uint8_t reply[HEADER + 9];
    uint8_t *body = header(ap, reply, FC_ACTION, c->mac);
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    rx_ba_policy_t policy = {
        .slots = ap->ba, .count = WMAC_AP_BA_SLOTS, .configure = ap->configure_ba,
        .release = release_mpdu, .ctx = ap,
    };
    rx_ba_t *created = rx_ba_answer(&policy, c->aid, f, body, now / 1000);
    if (!enqueue(ap, c->aid, AP_CONTROL, reply, sizeof(reply)) && created) {
        rx_ba_clear(created, ap->configure_ba);
    }
#else
    (void)now;
    body[0] = 3;
    body[1] = 1;
    body[2] = f[26];
    put16(body + 3, 37); // REQUEST_DECLINED
    put16(body + 5, le16(f + 27) & 0x3e);
    put16(body + 7, 0);
    enqueue(ap, c->aid, AP_CONTROL, reply, sizeof(reply));
#endif
}

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
bool softap_measure(softap_t *ap, unsigned aid, cedarmac_measure_type_t type,
                    int8_t power_dbm, int64_t now)
{
    if (!ap || !aid || aid > ap->limit || ap->target) {
        return false;
    }
    client_t *c = &ap->clients[aid - 1];
    unsigned mask = type == CEDARMAC_MEASURE_LINK ? RM_LINK :
                    type == CEDARMAC_MEASURE_TABLE ? RM_TABLE :
                    type == CEDARMAC_MEASURE_PASSIVE ? RM_PASSIVE : 0;
    if (!c->online || !(c->rm_capabilities & mask) || measuring(c, now) ||
        (c->transition.token && !c->transition.answered && now < c->transition_until)) {
        return false;
    }
    if (!++ap->measure_token) {
        ++ap->measure_token;
    }
    c->measurement = (cedarmac_measurement_t){.type = type, .token = ap->measure_token};
    c->power_dbm = power_dbm;
    c->pending_rm = true;
    c->measure_until = now + 2000000;
    return true;
}

bool softap_measurement(softap_t *ap, unsigned aid, cedarmac_measurement_t *result, int64_t now)
{
    if (!ap || !aid || aid > ap->limit || !result) {
        return false;
    }
    client_t *c = &ap->clients[aid - 1];
    if (!c->online || !c->measurement.type) {
        return false;
    }
    measuring(c, now);
    *result = c->measurement;
    return true;
}

static size_t send_measurement(softap_t *ap, client_t *c, uint8_t *frame)
{
    uint8_t *p = header(ap, frame, FC_ACTION, c->mac);
    if (ap->pending[c->aid]) {
        frame[1] |= MORE_DATA;
    }
    measurement_request_t req = {
        .type = c->measurement.type,
        .dialog = c->measurement.token,
        .token = c->measurement.token,
    };
    if (req.type == CEDARMAC_MEASURE_PASSIVE) {
        unsigned duration = 2 * ap->beacon_us / 1024 + 5;
        req.duration_tu = duration < RM_MAX_DURATION_TU ? duration : RM_MAX_DURATION_TU;
    }
    c->pending_rm = c->polled = false;
    return HEADER + measurement_request(p, &req, ap->mac, ap->channel, c->power_dbm);
}
#endif

static void neighbor_request(softap_t *ap, client_t *c, const uint8_t *body, size_t len)
{
    if (!ap->neighbors.count || len < 3 || body[1] != RM_REQUEST || !body[2]) {
        return;
    }
    bool named = false;
    ie_reader_t r = {body + 3, len - 3};
    const uint8_t *ie;
    while ((ie = ie_next(&r))) {
        if (ie[0] == 0) {
            if (named || (ie[1] && !matches(ap, ie))) {
                return;
            }
            named = true;
        }
    }
    if (r.left) {
        return;
    }
    uint8_t reply[MGMT_LEN];
    uint8_t *p = header(ap, reply, FC_ACTION, c->mac);
    *p++ = RM_ACTION;
    *p++ = RM_RESPONSE;
    *p++ = body[2];
    p += neighbors_write(&ap->neighbors, p);
    enqueue(ap, c->aid, AP_CONTROL, reply, p - reply);
}

static bool suggest(softap_t *ap, client_t *c, cedarmac_transition_t request, int64_t now)
{
    if (!ap->btm || !c->online || !c->btm || ap->target || !ap->neighbors.count ||
        (c->transition.token && !c->transition.answered && now < c->transition_until)) {
        return false;
    }
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    if (measuring(c, now)) {
        return false;
    }
#endif
    // Keep one outstanding dialog per AID. The client can be in power
    // save, so announce it in the TIM and build the request at delivery.
    c->transition = request;
    c->pending_btm = true;
    c->transition_until = now + BTM_VALID_BEACONS * ap->beacon_us;
    return true;
}

static size_t send_suggestion(softap_t *ap, client_t *c, uint8_t *frame, int64_t now)
{
    uint8_t *p = header(ap, frame, FC_ACTION, c->mac);
    if (ap->pending[c->aid]) {
        frame[1] |= MORE_DATA;
    }
    *p++ = WNM_ACTION;
    *p++ = WNM_REQUEST;
    *p++ = c->transition.token;
    *p++ = BTM_LIST | BTM_ABRIDGED;
    put16(p, 0); // Advisory only. Never remove a client for declining.
    p += 2;
    unsigned periods = (c->transition_until - now + ap->beacon_us - 1) / ap->beacon_us;
    *p++ = periods;
    // Honor the complete validity period advertised to the station.
    c->transition_until = now + periods * ap->beacon_us;
    p += neighbors_write(&ap->neighbors, p);
#ifdef CONFIG_CEDARMAC_MBO
    if (c->mbo.cellular) {
        p += mbo_transition(p, false);
    }
#endif
    c->pending_btm = c->polled = false;
    return p - frame;
}

bool softap_transition(softap_t *ap, unsigned aid, int64_t now)
{
    if (!ap || !aid || aid > ap->limit) {
        return false;
    }
    if (!++ap->btm_token) {
        ++ap->btm_token;
    }
    return suggest(ap, &ap->clients[aid - 1], (cedarmac_transition_t){.token = ap->btm_token}, now);
}

bool softap_transition_result(softap_t *ap, unsigned aid, cedarmac_transition_t *result)
{
    if (!ap || !result || !aid || aid > ap->limit || !ap->clients[aid - 1].online) {
        return false;
    }
    *result = ap->clients[aid - 1].transition;
    return true;
}

static void transition(softap_t *ap, client_t *c, const uint8_t *p, size_t len, int64_t now)
{
#ifdef CONFIG_CEDARMAC_MBO
    if (c->mbo.cellular && len >= 2 && p[1] == MBO_NOTIFY) {
        mbo_update(&c->mbo, p, len);
        return;
    }
#endif
    if (!ap->btm || !c->btm || len < 4 || !p[2]) {
        return;
    }
    neighbor_list_t list;
    if (p[1] == WNM_QUERY && neighbors_read(&list, p + 4, len - 4)) {
        suggest(ap, c, (cedarmac_transition_t){
            .token = p[2], .query = true, .reason = p[3], .candidates = list.count,
        }, now);
    } else if (p[1] == WNM_RESPONSE && len >= 5 && p[2] == c->transition.token &&
               !c->pending_btm && !c->transition.answered && now < c->transition_until) {
        if (p[3] == BTM_ACCEPT) {
            if (len < 11 || !unicast(p + 5) || same(p + 5, ap->mac) ||
                !neighbors_read(&list, p + 11, len - 11)) {
                return;
            }
            memcpy(c->transition.target, p + 5, 6);
        } else if (!neighbors_read(&list, p + 5, len - 5)) {
            return;
        }
        c->transition.status = p[3];
        c->transition.answered = true;
    }
}

// A station can outlive its association here, for example when this AP
// restarts. Without an answer it would keep sending until its own timeout.
static void reject_stranger(softap_t *ap, const uint8_t *f, size_t len, int64_t now)
{
    unsigned direction = f[1] & (TO_DS | FROM_DS);
    bool data = (f[0] == FC_DATA || f[0] == FC_QOS_DATA || f[0] == FC_NULL || f[0] == FC_QOS_NULL) &&
        len >= HEADER && direction == TO_DS;
    if (!same(f + RA, ap->mac) || !(data || (f[0] == PS_POLL && !direction)) || now < ap->next_reject) {
        return;
    }
    uint8_t reply[HEADER + 2];
    put16(header(ap, reply, FC_DEAUTH, f + TA), REASON_NOT_ASSOCIATED);
    if (enqueue(ap, 0, AP_CONTROL, reply, sizeof(reply))) {
        ap->next_reject = now + REJECT_US;
    }
}

unsigned softap_receive_phy(softap_t *ap, const uint8_t *f, size_t len, size_t stripped,
                            rx_phy_t phy, int64_t now)
{
    if (!f || len < 16 + STA_FCS || len > UINT16_MAX || (f[1] & ORDER) ||
        ((f[1] & MORE_FRAG) && f[0] != FC_DATA && f[0] != FC_QOS_DATA) ||
        (phy.aggregate && (!phy.ht || f[0] != FC_QOS_DATA)) ||
        (stripped && (stripped != 8 || !(f[1] & PROTECTED))) ||
        ((f[1] & PROTECTED) && f[0] != FC_DATA && f[0] != FC_QOS_DATA &&
         f[0] != FC_ACTION && f[0] != FC_DISASSOC && f[0] != FC_DEAUTH) ||
        !unicast(f + TA) || same(f + TA, ap->mac)) {
        return 0;
    }
    len -= STA_FCS;
    client_t *c = find(ap, f + TA);
    if (!c) {
        reject_stranger(ap, f, len, now);
    }
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    if (f[0] == FC_BAR) {
        if (len == 20 && c && c->online && !(f[1] & (TO_DS | FROM_DS)) && same(f + RA, ap->mac)) {
            uint16_t control = le16(f + 16);
            rx_ba_bar(agreement(ap, c, control >> 12), control, le16(f + 18), now / 1000);
        }
        return 0;
    }
#endif
    if (f[0] == PS_POLL) {
        if (len == 16 && c && c->online && c->asleep && same(f + RA, ap->mac) &&
            le16(f + 2) == (0xc000 | c->aid)) {
#ifdef CONFIG_CEDARMAC_AP_UAPSD
            if (c->service_left) {
                return 0;
            }
#endif
            c->polled = true;
#ifdef CONFIG_CEDARMAC_AP_STATS
            ++c->stats.polls;
#endif
            c->last_rx = now;
        }
        return 0;
    }
    if (len < HEADER) {
        return 0;
    }
    if ((f[1] & MORE_FRAG) || (f[SEQUENCE] & 15)) {
#ifdef CONFIG_CEDARMAC_FRAGMENT
        if (!c || !c->online || !ap->deliver || !fragment_eligible(f, len, phy.aggregate) ||
            !!(f[1] & PROTECTED) != !!ap->auth) {
            return 0;
        }
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
        if (f[0] == FC_QOS_DATA && agreement(ap, c, f[HEADER] & 7)) {
            return 0;
        }
#endif
#else
        return 0;
#endif
    }
    if (f[0] == FC_PROBE_REQ && !(f[1] & (TO_DS | FROM_DS))) {
        probe(ap, f, len, now);
    } else if (same(f + RA, ap->mac)) {
        if (f[0] == FC_DATA || f[0] == FC_QOS_DATA || f[0] == FC_NULL || f[0] == FC_QOS_NULL) {
            if (phy.wide && (!phy.ht || !c || !c->ht.secondary)) {
                return 0;
            }
            rx_mpdu_t frame = {.bytes = f, .len = len, .stripped = stripped, .phy = phy};
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
            if (f[0] == FC_QOS_DATA && c && c->online && len >= data_header_size(f)) {
                rx_ba_t *ba = agreement(ap, c, f[data_address_end(f)] & 15);
                if (ba) {
                    return reorder(ap, c, ba, &frame, now);
                }
            }
#endif
            return phy.aggregate ? 0 : receive_data(ap, c, &frame, now, false);
        } else if (same(f + ADDR3, ap->mac) && !(f[1] & (TO_DS | FROM_DS))) {
            // 20/40 coexistence is a Public Action, including on PMF
            // links. Only honor a width reduction from an online client.
            if (ap->secondary && c && c->online && f[0] == FC_ACTION && !(f[1] & PROTECTED) &&
                len >= HEADER + 5 && f[24] == PUBLIC_ACTION && f[25] == BSS_COEX &&
                f[26] == BSS_COEX_IE && f[27] == 1) {
                if (f[28] & (COEX_INTOLERANT | COEX_REQUEST_20)) {
                    narrow_bss(ap);
                }
                return 0;
            }
            if (f[0] == FC_ACTION || f[0] == FC_DISASSOC || f[0] == FC_DEAUTH) {
                if (c && ap_auth_uses_pmf(ap->auth, c->aid)) {
                    f = ap_auth_open_mgmt(ap->auth, c->aid, f, &len, stripped);
                    if (!f) {
                        return 0;
                    }
                    if (f[0] == FC_ACTION && f[HEADER] == SA_QUERY) {
                        query_action(ap, c, now, f + HEADER, len - HEADER);
                        return 0;
                    }
                } else if (f[1] & PROTECTED) {
                    return 0;
                }
            }
            if (f[0] == FC_AUTH) {
#ifdef CONFIG_CEDARMAC_AP_WDS
                const uint8_t *via = wds_ap_station(ap->wds, f + TA);
                if (via && !same(via, f + TA)) {
                    return 0; // Reserved Ethernet addresses cannot also join as radios.
                }
#endif
                authenticate(ap, f, len, now);
            } else if (f[0] == FC_ASSOC_REQ || f[0] == FC_REASSOC_REQ) {
                associate(ap, c, f, len, now);
            } else if (f[0] == FC_ACTION) {
                if (c && c->online && len > HEADER && f[HEADER] == RM_ACTION) {
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
                    if (measuring(c, now) && !c->pending_rm) {
                        measurement_result(&c->measurement, f + HEADER, len - HEADER, ap->mac, ap->channel);
                    }
#endif
                    neighbor_request(ap, c, f + HEADER, len - HEADER);
                } else if (c && c->online && len > HEADER && f[HEADER] == WNM_ACTION) {
                    transition(ap, c, f + HEADER, len - HEADER, now);
                } else {
                    block_ack(ap, c, f, len, now);
                }
            } else if (c && (f[0] == FC_DISASSOC || f[0] == FC_DEAUTH) && len >= HEADER + 2) {
                forget(ap, c, le16(f + HEADER));
            }
        }
    }
    return 0;
}

softap_tx_result_t softap_ethernet(softap_t *ap, const uint8_t *eth, size_t len)
{
    if (!eth || len < 14 || len > STA_MAX_ETHERNET || !same(eth + 6, ap->mac) ||
        (eth[12] == 0x88 && eth[13] == 0x8e)) {
        return SOFTAP_TX_DROPPED;
    }
    return send_ethernet(ap, eth, len, 0);
}

static softap_tx_result_t queue_ethernet(softap_t *ap, client_t *c, const uint8_t *eth,
                                         size_t len, unsigned origin)
{
    unsigned aid = c ? c->aid : 0;
    if (c) {
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
        if (c->stats.limit_kbps && !allow_payload(c, ap->clock_us(), len)) {
            return SOFTAP_TX_DROPPED;
        }
#endif
        // A TX completion frees space for an awake client. A sleeping
        // client must never stall the interface waiting for a PS-Poll.
        if (ap->pending[aid] >= DATA_LIMIT) {
            // A forwarded frame has no network queue to defer to. A
            // multicast retry would duplicate copies already queued.
            bool drop = c->asleep || origin || (eth[0] & 1);
#ifdef CONFIG_CEDARMAC_AP_STATS
            if (drop) {
                ++c->stats.dropped_full;
            } else {
                ++c->stats.deferred;
            }
#endif
            return drop ? SOFTAP_TX_DROPPED : SOFTAP_TX_DEFERRED;
        }
    }
    uint8_t frame[STA_MAX_TX];
    bool qos = c && c->wmm;
    uint8_t *p = header(ap, frame, qos ? FC_QOS_DATA : FC_DATA, c ? c->mac : eth);
    frame[1] = FROM_DS;
#ifdef CONFIG_CEDARMAC_AP_RELAY
    if (origin) {
        memcpy(frame + ADDR3, eth + 6, 6);
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_WDS
    if (c && ap->wds && wds_ap_station(ap->wds, c->mac)) {
        if (!wds_forwardable(eth, (eth[12] << 8) | eth[13])) {
            return SOFTAP_TX_DROPPED;
        }
        // RA selects the associated station's queue and pairwise key.
        // Address 3 and 4 preserve the Ethernet destination and source.
        frame[1] |= TO_DS;
        memcpy(frame + ADDR3, eth, 6);
        memcpy(p, eth + 6, 6);
        p += 6;
    }
#endif
    if (qos) {
        put16(p, wmm_tid(eth, len));
        p += 2;
    }
    memcpy(p, snap, sizeof(snap));
    memcpy(p + sizeof(snap), eth + 12, len - 12);
    bool queued = queue_from(ap, aid, AP_PAYLOAD, frame, (p - frame) + 6 + len - 12, origin);
#ifdef CONFIG_CEDARMAC_AP_STATS
    if (c) {
        if (queued) {
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
            if (c->stats.limit_kbps) {
                c->credit -= len * BYTE_COST;
            }
#endif
            ++c->stats.accepted;
            c->stats.buffered += c->asleep;
            if (++c->stats.depth > c->stats.peak) {
                c->stats.peak = c->stats.depth;
            }
        } else {
            ++c->stats.no_memory;
        }
    }
#endif
    return queued ? SOFTAP_TX_QUEUED : SOFTAP_TX_DROPPED;
}

#ifdef CONFIG_CEDARMAC_AP_MULTICAST_UNICAST
// Only convert untagged IP traffic with a matching Ethernet group address.
// In particular, leave broadcasts, ARP and link-layer control groups alone.
static bool ip_multicast(const uint8_t *eth, size_t len)
{
    const uint8_t *ip = eth + 14;
    if (eth[12] == 8 && eth[13] == 0 && len >= 34 && ip[0] >> 4 == 4 &&
        (ip[0] & 15) >= 5 && (ip[0] & 15) * 4u <= len - 14 && (ip[16] & 0xf0) == 0xe0) {
        return eth[0] == 1 && eth[1] == 0 && eth[2] == 0x5e &&
               eth[3] == (ip[17] & 0x7f) && eth[4] == ip[18] && eth[5] == ip[19];
    }
    return eth[12] == 0x86 && eth[13] == 0xdd && len >= 54 && ip[0] >> 4 == 6 &&
           ip[24] == 0xff && eth[0] == 0x33 && eth[1] == 0x33 && !memcmp(eth + 2, ip + 36, 4);
}
#endif

// Only client_msdu can supply an origin after checking the source and
// isolation policy. Each delivery uses its recipient's queue and key.
static softap_tx_result_t send_ethernet(softap_t *ap, const uint8_t *eth, size_t len, unsigned origin)
{
    if (!(eth[0] & 1)) {
        client_t *c = destination(ap, eth);
        return c && c->online && c->aid != origin ? queue_ethernet(ap, c, eth, len, origin) :
               SOFTAP_TX_DROPPED;
    }
#ifdef CONFIG_CEDARMAC_AP_MULTICAST_UNICAST
    bool convert = ip_multicast(eth, len);
#endif
    softap_tx_result_t result = SOFTAP_TX_DROPPED;
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
        if (!c->online || c->aid == origin) {
            continue;
        }
#ifdef CONFIG_CEDARMAC_AP_MULTICAST_UNICAST
        if (convert) {
            if (queue_ethernet(ap, c, eth, len, origin) == SOFTAP_TX_QUEUED) {
                result = SOFTAP_TX_QUEUED;
            }
            continue;
        }
#endif
        return queue_ethernet(ap, NULL, eth, len, origin);
    }
    return result;
}

// Select among immediately deliverable frames. Preserve FIFO for each
// client and class. Bound how often priority traffic can pass older data.
static packet_t **select_packet(softap_t *ap, bool sleepers)
{
    packet_t **choice[WMM_AC_COUNT] = {0};
    wmm_ac_t first = WMM_AC_COUNT, priority = WMM_BACKGROUND;
    for (packet_t **at = &ap->queue; *at; at = &(*at)->next) {
        packet_t *p = *at;
        if (p->kind == AP_CONTROL) {
            return at;
        }
        client_t *c = p->aid ? &ap->clients[p->aid - 1] : NULL;
        if (c && c->asleep) {
            bool ready = c->polled;
#ifdef CONFIG_CEDARMAC_AP_UAPSD
            if (delivery_enabled(c, p)) {
                ready = c->service_left != 0;
            }
#endif
            if (!ready) {
                continue;
            }
        } else if (!c && sleepers && !ap->group_ready) {
            continue;
        }
        if (p->kind == AP_REKEY) {
            return at;
        }
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
        // Preserve the advertised starting sequence while a response is
        // outstanding. Other priorities and clients can still make progress.
        if (c && !c->asleep && p->bytes[0] == FC_QOS_DATA &&
            c->tx_ba[p->bytes[data_address_end(p->bytes)] & 7].state == BA_WAIT) {
            continue;
        }
#endif
        wmm_ac_t ac = p->bytes[0] == FC_QOS_DATA ?
                      wmm_class(p->bytes[data_address_end(p->bytes)]) : WMM_BEST_EFFORT;
        if (first == WMM_AC_COUNT) {
            first = ac;
        }
        if (ac > priority) {
            priority = ac;
        }
        if (!choice[ac]) {
            choice[ac] = at;
        }
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
        else if (c && (*choice[ac])->aid &&
                 service_time(ap, c->aid, ac) < service_time(ap, (*choice[ac])->aid, ac)) {
            choice[ac] = at;
        }
#endif
    }
    if (first != WMM_AC_COUNT && first != priority && ap->bypasses < DATA_LIMIT - 1) {
        ++ap->bypasses;
        return choice[priority];
    }
    ap->bypasses = 0;
    return first == WMM_AC_COUNT ? NULL : choice[first];
}

static size_t management_tx(softap_t *ap, client_t *c, uint8_t *out, size_t len)
{
    if (c && out[0] == FC_ACTION && ap_auth_uses_pmf(ap->auth, c->aid)) {
        len = ap_auth_protect_mgmt(ap->auth, c->aid, out, len, STA_MAX_TX - STA_FCS);
        if (!len) {
            return 0;
        }
    }
    return dot11_end(out, out + len);
}

#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
static size_t request_block_ack(softap_t *ap, uint8_t *out, int64_t now)
{
    if (!ap->tx_ampdu || ap->target || ap->control) {
        return 0;
    }
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
        if (!c->eligible_tids || c->asleep) {
            continue;
        }
        unsigned next = 8;
        for (unsigned tid = 0; tid < 8; ++tid) {
            tx_ba_t *tx = &c->tx_ba[tid];
            if (tx->state == BA_WAIT) {
                next = 8;
                break;
            }
            if (next == 8 && (c->eligible_tids & (1u << tid)) && tx->state == BA_IDLE) {
                next = tid;
            }
        }
        if (next < 8) {
            uint8_t *body = header(ap, out, FC_ACTION, c->mac);
            tx_ba_t *tx = &c->tx_ba[next];
            tx->token = ap->tx_token;
            tx_ba_t pending = tx_ba_request(tx, next, c->sequences.qos[next], body, now / 1000);
            size_t len = management_tx(ap, c, out, HEADER + 9);
            if (len) {
                ap->tx_token = pending.token;
                *tx = pending;
            }
            return len;
        }
    }
    return 0;
}
#endif

int64_t softap_next_beacon(const softap_t *ap)
{
    return ap->next_beacon;
}

static size_t payload_tx(softap_t *ap, client_t *c, uint8_t *out, size_t len, softap_tx_t *meta)
{
    if (len && ap->auth) {
        len = ap_auth_encrypt(ap->auth, c ? c->aid : 0, out, len, STA_MAX_TX - STA_FCS,
                              &meta->key_slot);
    }
    if (!len) {
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
        fragment_tx_clear(&ap->tx_fragment);
#endif
#ifdef CONFIG_CEDARMAC_AP_STATS
        if (meta->aid) {
            ++c->stats.tx_errors;
        }
#endif
        return 0;
    }
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    if (meta->aid) {
        meta->wire_len = len + STA_FCS;
        meta->ac = out[0] == FC_QOS_DATA ? wmm_class(out[data_address_end(out)] & 7) : WMM_BEST_EFFORT;
    }
#endif
    return dot11_end(out, out + len);
}

#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
size_t softap_next_fragment(softap_t *ap, softap_tx_t *meta, uint8_t out[STA_MAX_TX], bool acked)
{
    if (!ap->tx_fragment) {
        return 0;
    }
    if (!acked || meta->epoch != ap->epoch || !meta->aid || meta->aid > ap->limit) {
        fragment_tx_clear(&ap->tx_fragment);
        return 0;
    }
    client_t *c = &ap->clients[meta->aid - 1];
    if (!c->online || c->asleep || !same(c->mac, out + RA)) {
        fragment_tx_clear(&ap->tx_fragment);
        return 0;
    }
    meta->rates = c->rates;
    size_t n = fragment_tx_next(&ap->tx_fragment, out);
    return payload_tx(ap, c, out, n, meta);
}
#endif

static size_t dequeue(softap_t *ap, packet_t **at, uint8_t *out, softap_tx_t *meta)
{
    packet_t *p = *at;
    client_t *c = p->aid ? &ap->clients[p->aid - 1] : NULL;
    bool data = p->kind != AP_CONTROL;
    size_t len = p->len;
    memcpy(out, p->bytes, len);
    if (data) {
        if (c) {
#ifdef CONFIG_CEDARMAC_AP_STATS
            if (p->kind == AP_PAYLOAD) {
                c->stats.poll_releases += c->polled;
                meta->association = c->stats.association;
            }
#endif
            c->polled = false;
            if (p->kind == AP_PAYLOAD) {
                meta->aid = c->aid;
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
                meta->association = c->quality.association;
#endif
                meta->rates = c->rates;
                meta->wide = c->ht.secondary != 0;
                if (c->wmm) {
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
                    meta->tid = out[data_address_end(out)] & 7;
#endif
                    tx_sequence(out, &c->sequences, 0);
                }
            }
        }
        unsigned pending = ap->pending[p->aid];
#ifdef CONFIG_CEDARMAC_AP_UAPSD
        if (c && c->asleep) {
            if (c->service_left) {
                pending = c->delivery_queued;
                if (!--c->service_left || pending == 1) {
                    c->service_left = 0;
                    out[data_address_end(out)] |= WMM_EOSP;
                }
#ifdef CONFIG_CEDARMAC_AP_STATS
                ++c->stats.uapsd_releases;
#endif
            } else {
                pending = legacy_pending(ap, c);
            }
        }
#endif
        if (pending > 1) {
            out[1] |= MORE_DATA;
        }
    }
    discard(ap, at);
    if (!data) {
        return management_tx(ap, c, out, len);
    }
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    // A power save release must fit its one poll or service period.
    if (meta->aid && !c->asleep) {
        len = fragment_tx_start(&ap->tx_fragment, out, len, ap->auth != NULL,
                                ap->fragment_threshold);
    }
#endif
    return payload_tx(ap, c, out, len, meta);
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
bool softap_pair_start(softap_t *first, softap_t *second, int64_t now)
{
    if (!first || !second || first->next_beacon || second->next_beacon ||
        first->channel != second->channel || first->beacon_us != second->beacon_us ||
        same(first->mac, second->mac) || (first->ssid_len == second->ssid_len &&
        !memcmp(first->ssid, second->ssid, first->ssid_len))) {
        return false;
    }
    // Each beacon must still land at a multiple of the advertised
    // interval in its own TSF. Probe responses use the same clock.
    first->tsf_origin = now;
    second->tsf_origin = now - second->beacon_us / 2;
    second->next_beacon = now + second->beacon_us / 2;
    second->dtim_origin = 1 % second->dtim_period;
    return true;
}

size_t softap_pair_next(softap_t *first, softap_t *second, softap_t **owner,
                        int64_t now, uint8_t out[STA_MAX_TX], softap_tx_t *meta)
{
    // Oldest due beacon first. Otherwise alternate ready queues even
    // when one BSS always has data waiting.
    bool due = first->next_beacon <= now || second->next_beacon <= now;
    bool reverse = due ? second->next_beacon < first->next_beacon : *owner == first;
    softap_t *chosen = reverse ? second : first;
    size_t n = softap_next_tx(chosen, now, out, meta);
    if (!n) {
        chosen = reverse ? first : second;
        n = softap_next_tx(chosen, now, out, meta);
    }
    if (n) {
        *owner = chosen;
    }
    return n;
}
#endif

size_t softap_next_tx(softap_t *ap, int64_t now, uint8_t out[STA_MAX_TX], softap_tx_t *meta)
{
    *meta = (softap_tx_t){.epoch = ap->epoch};
    if (ap->target && now >= ap->switch_at) {
        return 0;
    }
    if (ap->disable_11b) {
        memset(meta->rates.rate, TX_OFDM_6, sizeof(meta->rates.rate));
    }
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
        measuring(c, now);
#endif
        if (c->pending_btm && now >= c->transition_until) {
            cancel_suggestion(c);
        }
    }
    if (now >= ap->next_beacon) {
        int64_t tsf = bss_time(ap, now);
        if (!ap->next_beacon) {
            ap->dtim_origin = (tsf / ap->beacon_us) % ap->dtim_period;
        }
        // Stay on the original schedule without sending a burst after a stall.
        ap->next_beacon = now + ap->beacon_us - tsf % ap->beacon_us;
        size_t n = advertise(ap, out, NULL, now, meta);
        return dot11_end(out, out + n);
    }
    bool sleepers = false;
    for (unsigned i = 0; i < ap->limit; ++i) {
        client_t *c = &ap->clients[i];
        sleepers |= c->asleep;
        if (pending_action(c) && (!c->asleep || c->polled) && !ap->control) {
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
            if (c->pending_rm) {
                return management_tx(ap, c, out, send_measurement(ap, c, out));
            }
#endif
            size_t len = send_suggestion(ap, c, out, now);
            return management_tx(ap, c, out, len);
        }
#ifdef CONFIG_CEDARMAC_AP_UAPSD
        if (c->service_left && !c->delivery_queued) {
            // Every service period must end, including an empty one.
            c->service_left = 0;
            uint8_t *end = header(ap, out, FC_QOS_NULL, c->mac);
            out[1] = FROM_DS;
            put16(end, c->trigger_tid | WMM_EOSP);
#ifdef CONFIG_CEDARMAC_AP_STATS
            ++c->stats.uapsd_nulls;
#endif
            return dot11_end(out, end + 2);
        }
#endif
        if (c->polled && !pending_action(c) && !legacy_pending(ap, c)) {
            c->polled = false;
            uint8_t *end = header(ap, out, FC_NULL, c->mac);
            out[1] = FROM_DS;
            return dot11_end(out, end);
        }
    }
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    size_t request = request_block_ack(ap, out, now);
    if (request) {
        return request;
    }
#endif
    packet_t **at = select_packet(ap, sleepers);
    return at ? dequeue(ap, at, out, meta) : 0;
}

#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
size_t softap_next_member(softap_t *ap, const softap_tx_t *first, int64_t now,
                          uint8_t out[STA_MAX_TX], softap_tx_t *second, ht_link_t *link)
{
    if (!ap->tx_ampdu || !first->aid || first->aid > ap->limit || first->tid >= 8 ||
        first->rates.rate[0] < TX_HT || first->epoch != ap->epoch || ap->target ||
        now >= ap->next_beacon) {
        return 0;
    }
    client_t *c = &ap->clients[first->aid - 1];
    tx_ba_t *tx = &c->tx_ba[first->tid];
    if (!c->online || c->asleep || tx->state != BA_ACTIVE || !ap->pending[c->aid]) {
        return 0;
    }
    // Do not pass a different client, service class, or group delivery.
    bool sleepers = false;
    for (unsigned i = 0; i < ap->limit; ++i) {
        sleepers |= ap->clients[i].asleep;
    }
    unsigned saved = ap->bypasses;
    packet_t **at = select_packet(ap, sleepers);
    if (!at || (*at)->kind != AP_PAYLOAD || (*at)->aid != c->aid ||
        (*at)->bytes[0] != FC_QOS_DATA || (*at)->bytes[data_address_end((*at)->bytes)] != first->tid) {
        ap->bypasses = saved;
        return 0;
    }
    *second = (softap_tx_t){.epoch = ap->epoch};
    *link = c->ht;
    tx->last_ms = now / 1000;
    return dequeue(ap, at, out, second);
}

void softap_block_ack_result(softap_t *ap, const softap_tx_t *meta, unsigned acked)
{
    if (!meta->aid || meta->aid > ap->limit || meta->tid >= 8 || meta->epoch != ap->epoch) {
        return;
    }
    client_t *c = &ap->clients[meta->aid - 1];
#ifdef CONFIG_CEDARMAC_AP_STATS
    c->stats.tx_ampdu += 2;
    c->stats.tx_ba_acked += acked;
    if (acked) {
        c->stats.tx_ba_confirmed |= 1u << meta->tid;
    }
#endif
    tx_ba_t *tx = &c->tx_ba[meta->tid];
    if (tx->state == BA_ACTIVE) {
        tx->misses = acked ? 0 : tx->misses + 1;
        if (tx->misses >= TX_AMPDU_STOP && tx_ba_stop(tx)) {
            delba(ap, c, meta->tid, true, 37);
        }
    }
}
#endif

void softap_tx_complete(softap_t *ap, const softap_tx_t *meta, unsigned retries, bool acked)
{
#ifdef CONFIG_CEDARMAC_AP_STATS
    cedarmac_ap_stats_t *s = tx_stats(ap, meta);
    if (s && s->in_flight) {
        s->in_flight = false;
        s->acked += acked;
        s->failed += !acked;
    }
#endif
    // Ignore management, group and key traffic, and any completion that
    // raced departure or reuse of an association ID.
    if (!meta->aid || meta->aid > ap->limit || meta->epoch != ap->epoch) {
        return;
    }
    client_t *c = &ap->clients[meta->aid - 1];
    uint16_t supported = client_tx_rates(ap, c);
    if (c->online && c->ht.mcs) {
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
        if (ap->tx_ampdu && acked && tx_attempt_rate(meta->rates, retries, 0) >= TX_HT) {
            c->eligible_tids |= 1u << meta->tid;
        }
#endif
        uint8_t current = c->rates.rate[0] & 7;
        uint8_t next = tx_feedback(&c->feedback, c->ht.mcs, current, retries, acked);
        if (next != current) {
            c->rates = tx_link_rates(&c->ht, next, tx_select_rates(supported, TX_CCK_1));
        }
    } else if (c->online) {
        tx_legacy_feedback(&c->feedback, supported, &c->rates, retries, acked);
    }
}
