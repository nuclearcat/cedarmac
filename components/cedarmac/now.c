// SPDX-License-Identifier: MIT
// ESP-NOW peer table and application API. Only the radio task accesses
// the hardware, and no application callback runs with the table locked.
#include "now.h"
#include "now_key.h"
#include "wifi_rate.h"
#include "esp_wifi.h"
#if defined(CONFIG_CEDARMAC_ESPNOW_TX_POLICY) || defined(NOW_RECOVERY_CLIENT)
#include "esp_timer.h"
#endif
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#else
#include <pthread.h>
#include <unistd.h>
#endif

#ifndef CONFIG_CEDARMAC_ESPNOW_MAX_PEERS
#define CONFIG_CEDARMAC_ESPNOW_MAX_PEERS ESP_NOW_MAX_TOTAL_PEER_NUM
#endif
enum { PEERS = CONFIG_CEDARMAC_ESPNOW_MAX_PEERS, QUEUE_SIZE = 8, RECENT = 32 };
_Static_assert(PEERS >= 1 && PEERS <= 256, "peer table size");
_Static_assert(NOW_MAX_DATA == ESP_NOW_MAX_DATA_LEN_V2 && NOW_MAX_CHUNK == ESP_NOW_MAX_IE_DATA_LEN,
               "ESP-NOW wire limits");
_Static_assert(WMAC_DEFAULT_NOW == ESP_NOW_MAX_ENCRYPT_PEER_NUM, "encrypted peers");
_Static_assert(WIFI_IF_STA == 0 && WIFI_IF_AP == 1, "interface numbering");

// Each queued message holds a snapshot of its outstanding destinations.
// Reusing a completed slot cannot add a destination to an older message.
enum { WORDS = (PEERS + 31) / 32 };
typedef struct {
    uint32_t bits[WORDS];
} peer_set_t;

static void include_peer(peer_set_t *set, unsigned index)
{
    set->bits[index / 32] |= 1u << (index % 32);
}

static unsigned first_peer(const peer_set_t *set)
{
    for (unsigned i = 0; i < WORDS; ++i) {
        if (set->bits[i]) {
            return 32 * i + __builtin_ctz(set->bits[i]);
        }
    }
    return PEERS;
}

typedef struct {
    bool used;
    uint8_t addr[6], channel, slot;
#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
    bool responder;
#endif
    wifi_interface_t role;
    wifi_phy_rate_t rate;
    void *priv;
    now_key_t lmk;
    uint64_t received;
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    cedarmac_now_stats_t stats;
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    cedarmac_now_policy_t policy;
#endif
} peer_t;

typedef struct {
    peer_set_t pending;
    size_t len;
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    int64_t queued;
    cedarmac_now_policy_t policy;
    bool override;
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
    bool internal;
#endif
    uint8_t data[];
} request_t;

#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
typedef struct {
    unsigned peer;
    uint32_t epoch;
    int64_t due;
    now_tx_t tx;
    uint8_t frame[];
} delayed_t;

// Only the radio task changes the list. Queued destinations prevent
// deinitialization until every saved frame has been completed.
static atomic_uint delayed_count;
#endif

#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
// This extension travels in the encrypted ESP-NOW application payload.
// Only peers explicitly authorized for recovery reserve this format.
typedef struct {
    uint8_t magic[8], version, type, channel, challenge[16];
} probe_t;
static const uint8_t probe_magic[8] = {'C','e','d','a','r','N','O','W'};
enum { QUERY = 1, REPLY = 2 };
#endif

#ifdef NOW_RECOVERY_CLIENT
typedef struct {
    peer_t *peer;
    uint8_t channels[11], count, next;
    int64_t until;
    probe_t probe;
    cedarmac_now_search_cb_t done;
    bool matched, failed;
} search_t;
#endif

static struct {
    uint8_t addr[2][6], channel;
    unsigned roles, online;
    void (*wake)(void);
    uint64_t tx_number;
    uint32_t epoch;
    now_window_t windows;
} radio;
static struct {
    peer_t peers[PEERS];
    uint8_t pmk[16], wrapping_key[16], oui[3];
    bool pmk_set;
    unsigned cursor;
    esp_now_recv_cb_t receive;
    esp_now_send_cb_t sent;
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    cedarmac_now_report_cb_t report;
#endif
    request_t *queue[QUEUE_SIZE];
    unsigned head, count;
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    unsigned selected;
    delayed_t *delayed[QUEUE_SIZE];
#endif
    now_visit_t visit;
#ifdef NOW_RECOVERY_CLIENT
    search_t search;
#endif
    bool on_channel;
    bool sending;
    unsigned in_flight;
    uint32_t tx_epoch;
    struct {
        uint8_t source[6];
        uint32_t random;
    } recent[RECENT];
    unsigned next;
} ctx;
static atomic_bool ready, active, dirty, periodic;

static unsigned selected(void)
{
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    return ctx.selected;
#else
    return ctx.head;
#endif
}

#ifdef ESP_PLATFORM
static StaticSemaphore_t storage;
static SemaphoreHandle_t mutex;
static void lock(void) { xSemaphoreTake(mutex, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(mutex); }
static void random_bytes(void *buf, size_t len) { esp_fill_random(buf, len); }
#else
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&mutex); }
static void unlock(void) { pthread_mutex_unlock(&mutex); }
static void random_bytes(void *buf, size_t len)
{
    if (getentropy(buf, len)) {
        abort();
    }
}
#endif

static void wipe(void *data, size_t n)
{
    volatile uint8_t *p = data;
    while (n--) {
        *p++ = 0;
    }
}

static esp_err_t result(esp_err_t rc)
{
    unlock();
    return rc;
}

static bool acquire(void)
{
    if (!atomic_load(&ready)) {
        return false;
    }
    lock();
    if (!atomic_load(&active)) {
        unlock();
        return false;
    }
    return true;
}

static void publish_keys(void)
{
    atomic_store(&dirty, true);
    radio.wake();
}

void now_attach(const uint8_t *station, const uint8_t *ap, void (*wake)(void))
{
#ifdef ESP_PLATFORM
    if (!mutex) {
        mutex = xSemaphoreCreateMutexStatic(&storage);
    }
#endif
    lock();
    if (station) {
        memcpy(radio.addr[WIFI_IF_STA], station, 6);
        radio.roles |= 1u << WIFI_IF_STA;
    }
    if (ap) {
        memcpy(radio.addr[WIFI_IF_AP], ap, 6);
        radio.roles |= 1u << WIFI_IF_AP;
    }
    radio.wake = wake;
    atomic_store(&ready, true);
    unlock();
}

bool now_detach(void)
{
    if (!atomic_load(&ready)) {
        return true;
    }
    lock();
    bool idle = !now_active();
    if (idle) {
        atomic_store(&ready, false);
        atomic_store(&dirty, true);
        // Keep the packet number monotonic across a Wi-Fi restart.
        radio.roles = radio.online = radio.channel = 0;
        radio.windows = (now_window_t){0};
        atomic_store(&periodic, false);
        memset(radio.addr, 0, sizeof(radio.addr));
        ++radio.epoch;
    }
    unlock();
    return idle;
}

static void publish_channel(uint8_t channel, unsigned online)
{
    if (channel != radio.channel || online != radio.online) {
        radio.channel = channel;
        radio.online = online;
        ++radio.epoch;
        atomic_store(&dirty, true);
    }
}

void now_home(uint8_t channel, bool station, bool ap)
{
    if (!atomic_load(&ready)) {
        return;
    }
    lock();
    if (!ctx.visit.id) {
        publish_channel(channel, (station | (ap << 1)) & radio.roles);
    }
    unlock();
}

bool now_active(void)
{
    return atomic_load(&active);
}

bool now_idle(void)
{
    if (!acquire()) {
        return true;
    }
    bool idle = !ctx.visit.id && !ctx.count;
    unlock();
    return idle;
}

esp_err_t esp_now_init(void)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    lock();
    if (!atomic_load(&ready)) {
        return result(ESP_ERR_ESPNOW_NOT_INIT);
    }
    if (!now_active()) {
        memcpy(ctx.oui, now_oui, 3);
        random_bytes(ctx.wrapping_key, sizeof(ctx.wrapping_key));
        radio.windows.window_ms = UINT16_MAX;
        radio.windows.next = 0;
        atomic_store(&active, true);
        publish_keys();
    }
    return result(ESP_OK);
}

esp_err_t esp_now_deinit(void)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (ctx.sending || ctx.visit.id) {
        return result(ESP_ERR_INVALID_STATE);
    }
#if defined(CONFIG_CEDARMAC_ESPNOW_TX_POLICY) || defined(CONFIG_CEDARMAC_ESPNOW_STATS)
    // Keep accepted sends alive until the radio task reports every destination.
    if (ctx.count) {
        return result(ESP_ERR_INVALID_STATE);
    }
#endif
    for (unsigned i = 0; i < ctx.count; ++i) {
        request_t *r = ctx.queue[(ctx.head + i) % QUEUE_SIZE];
        wipe(r->data, r->len);
        free(r);
    }
    atomic_store(&active, false);
    radio.windows.window_ms = 0;
    radio.windows.next = 0;
    wipe(&ctx, sizeof(ctx));
    publish_keys();
    return result(ESP_OK);
}

esp_err_t esp_now_get_version(uint32_t *version)
{
    if (!version) {
        return ESP_ERR_ESPNOW_ARG;
    }
    *version = 2;
    return ESP_OK;
}

static esp_err_t set_recv(esp_now_recv_cb_t cb)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    ctx.receive = cb;
    return result(ESP_OK);
}

esp_err_t esp_now_register_recv_cb(esp_now_recv_cb_t cb)
{
    return cb ? set_recv(cb) : ESP_ERR_ESPNOW_ARG;
}

esp_err_t esp_now_unregister_recv_cb(void)
{
    return set_recv(NULL);
}

static esp_err_t set_send(esp_now_send_cb_t cb)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    ctx.sent = cb;
    return result(ESP_OK);
}

esp_err_t esp_now_register_send_cb(esp_now_send_cb_t cb)
{
    return cb ? set_send(cb) : ESP_ERR_ESPNOW_ARG;
}

esp_err_t esp_now_unregister_send_cb(void)
{
    return set_send(NULL);
}

static peer_t *find(const uint8_t *addr)
{
    for (unsigned i = 0; i < PEERS; ++i) {
        peer_t *p = &ctx.peers[i];
        if (p->used && !memcmp(p->addr, addr, 6)) {
            return p;
        }
    }
    return NULL;
}

static bool busy(const peer_t *p)
{
#ifdef NOW_RECOVERY_CLIENT
    if (ctx.search.peer == p) {
        return true;
    }
#endif
    unsigned index = p - ctx.peers;
    for (unsigned i = 0; i < ctx.count; ++i) {
        const request_t *r = ctx.queue[(ctx.head + i) % QUEUE_SIZE];
        if (r->pending.bits[index / 32] & (1u << (index % 32))) {
            return true;
        }
    }
    return false;
}

static unsigned free_slot(void)
{
    unsigned used = 0;
    for (unsigned i = 0; i < PEERS; ++i) {
        if (ctx.peers[i].used) {
            used |= 1u << ctx.peers[i].slot;
        }
    }
    unsigned limit = wmac_now_capacity();
    for (unsigned i = 0; i < limit; ++i) {
        if (!(used & (1u << i))) {
            return i;
        }
    }
    return WMAC_NOW_CLEAR;
}

static bool valid_destination(const uint8_t addr[6])
{
    return memcmp(addr, (uint8_t[6]){0}, 6) &&
           (!(addr[0] & 1) || !memcmp(addr, now_broadcast, 6));
}

static esp_err_t update_peer(const esp_now_peer_info_t *in, bool replace)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!in || in->channel > 13 || !valid_destination(in->peer_addr) ||
        ((in->peer_addr[0] & 1) && in->encrypt) ||
        !memcmp(in->peer_addr, radio.addr[0], 6) || !memcmp(in->peer_addr, radio.addr[1], 6)) {
        return result(ESP_ERR_ESPNOW_ARG);
    }
    if ((unsigned)in->ifidx > WIFI_IF_AP || !(radio.roles & (1u << in->ifidx))) {
        return result(ESP_ERR_ESPNOW_IF);
    }
    peer_t *p = find(in->peer_addr);
    if (replace && !p) {
        return result(ESP_ERR_ESPNOW_NOT_FOUND);
    }
    if (p && !replace) {
        return result(ESP_ERR_ESPNOW_EXIST);
    }
    if (p && busy(p)) {
        return result(ESP_ERR_INVALID_STATE);
    }
    for (unsigned i = 0; !p && i < PEERS; ++i) {
        if (!ctx.peers[i].used) {
            p = &ctx.peers[i];
        }
    }
    if (!p) {
        return result(ESP_ERR_ESPNOW_FULL);
    }
    peer_t next = {
        .used = true, .slot = WMAC_NOW_CLEAR, .role = in->ifidx, .channel = in->channel,
        .rate = replace ? p->rate : WIFI_PHY_RATE_1M_L, .priv = in->priv,
    };
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    next.policy = replace ? p->policy : (cedarmac_now_policy_t){.max_retries = CEDARMAC_NOW_MAX_RETRIES};
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    if (replace) {
        next.stats = p->stats;
    }
#endif
    memcpy(next.addr, in->peer_addr, 6);
    if (in->encrypt) {
        if (!ctx.pmk_set) {
            return result(ESP_ERR_INVALID_STATE);
        }
        next.slot = replace && p->slot < WMAC_NOW_KEYS ? p->slot : free_slot();
        if (next.slot == WMAC_NOW_CLEAR) {
            return result(ESP_ERR_ESPNOW_FULL);
        }
        if (!now_key_wrap(ctx.wrapping_key, in->lmk, &next.lmk)) {
            return result(ESP_ERR_ESPNOW_INTERNAL);
        }
        if (replace && p->slot < WMAC_NOW_KEYS && !memcmp(&p->lmk, &next.lmk, sizeof(next.lmk))) {
            next.received = p->received;
        }
    }
    bool rekey = in->encrypt || (replace && p->slot < WMAC_NOW_KEYS);
    *p = next;
    if (rekey) {
        publish_keys();
    }
    return result(ESP_OK);
}

esp_err_t esp_now_add_peer(const esp_now_peer_info_t *peer)
{
    return update_peer(peer, false);
}

esp_err_t esp_now_mod_peer(const esp_now_peer_info_t *peer)
{
    return update_peer(peer, true);
}

esp_err_t esp_now_del_peer(const uint8_t *addr)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    peer_t *p = addr ? find(addr) : NULL;
    if (!p) {
        return result(addr ? ESP_ERR_ESPNOW_NOT_FOUND : ESP_ERR_ESPNOW_ARG);
    }
    if (busy(p)) {
        return result(ESP_ERR_INVALID_STATE);
    }
    bool rekey = p->slot < WMAC_NOW_KEYS;
    wipe(p, sizeof(*p));
    if (rekey) {
        publish_keys();
    }
    return result(ESP_OK);
}

bool esp_now_is_peer_exist(const uint8_t *addr)
{
    if (!addr || !acquire()) {
        return false;
    }
    bool found = find(addr) != NULL;
    unlock();
    return found;
}

static esp_err_t export_peer(const peer_t *p, esp_now_peer_info_t *out)
{
    if (!p) {
        return ESP_ERR_ESPNOW_NOT_FOUND;
    }
    *out = (esp_now_peer_info_t){
        .channel = p->channel, .ifidx = p->role, .priv = p->priv,
        .encrypt = p->slot < WMAC_NOW_KEYS,
    };
    memcpy(out->peer_addr, p->addr, 6);
    if (out->encrypt && !now_key_unwrap(ctx.wrapping_key, &p->lmk, out->lmk)) {
        return ESP_ERR_ESPNOW_INTERNAL;
    }
    return ESP_OK;
}

esp_err_t esp_now_get_peer(const uint8_t *addr, esp_now_peer_info_t *peer)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    return result(addr && peer ? export_peer(find(addr), peer) : ESP_ERR_ESPNOW_ARG);
}

esp_err_t esp_now_fetch_peer(bool from_head, esp_now_peer_info_t *out)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!out) {
        return result(ESP_ERR_ESPNOW_ARG);
    }
    if (from_head) {
        ctx.cursor = 0;
    }
    while (ctx.cursor < PEERS) {
        const peer_t *p = &ctx.peers[ctx.cursor++];
        if (p->used && !(p->addr[0] & 1)) {
            return result(export_peer(p, out));
        }
    }
    return result(ESP_ERR_ESPNOW_NOT_FOUND);
}

esp_err_t esp_now_get_peer_num(esp_now_peer_num_t *num)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!num) {
        return result(ESP_ERR_ESPNOW_ARG);
    }
    *num = (esp_now_peer_num_t){0};
    for (unsigned i = 0; i < PEERS; ++i) {
        if (ctx.peers[i].used) {
            ++num->total_num;
            num->encrypt_num += ctx.peers[i].slot < WMAC_NOW_KEYS;
        }
    }
    return result(ESP_OK);
}

esp_err_t esp_now_set_pmk(const uint8_t *pmk)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!pmk) {
        return result(ESP_ERR_ESPNOW_ARG);
    }
#ifdef NOW_RECOVERY_CLIENT
    if (ctx.visit.recovering) {
        return result(ESP_ERR_INVALID_STATE);
    }
#endif
    if (ctx.count) {
        return result(ESP_ERR_INVALID_STATE);
    }
    if (!ctx.pmk_set || memcmp(ctx.pmk, pmk, 16)) {
        ctx.pmk_set = true;
        memcpy(ctx.pmk, pmk, 16);
        for (unsigned i = 0; i < PEERS; ++i) {
            ctx.peers[i].received = 0;
        }
        publish_keys();
    }
    return result(ESP_OK);
}

esp_err_t esp_now_set_peer_rate_config(const uint8_t *addr, esp_now_rate_config_t *cfg)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!addr || !cfg) {
        return result(ESP_ERR_ESPNOW_ARG);
    }
    if (!wifi_rate_valid(cfg)) {
        return result(ESP_ERR_ESPNOW_ARG);
    }
    peer_t *p = find(addr);
    if (!p) {
        return result(ESP_ERR_ESPNOW_NOT_FOUND);
    }
    if (busy(p)) {
        return result(ESP_ERR_INVALID_STATE);
    }
    p->rate = cfg->rate;
    return result(ESP_OK);
}

esp_err_t esp_now_set_user_oui(uint8_t *oui)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
#ifdef NOW_RECOVERY_CLIENT
    if (ctx.visit.recovering) {
        return result(ESP_ERR_INVALID_STATE);
    }
#endif
    if (ctx.count) {
        return result(ESP_ERR_INVALID_STATE);
    }
    memcpy(ctx.oui, oui ? oui : now_oui, sizeof(ctx.oui));
    return result(ESP_OK);
}

esp_err_t esp_now_get_user_oui(uint8_t *oui)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (oui) {
        memcpy(oui, ctx.oui, 3);
    }
    return result(oui ? ESP_OK : ESP_ERR_ESPNOW_ARG);
}

esp_err_t esp_now_set_wake_window(uint16_t window)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!(radio.roles & (1u << WIFI_IF_STA)) && window != UINT16_MAX) {
        return result(ESP_ERR_NOT_SUPPORTED);
    }
    radio.windows.window_ms = window;
    radio.windows.next = 0;
    radio.wake();
    return result(ESP_OK);
}

esp_err_t now_set_interval(uint16_t ms)
{
    if (!atomic_load(&ready)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    lock();
    if (!atomic_load(&ready)) {
        return result(ESP_ERR_WIFI_NOT_INIT);
    }
    if (!(radio.roles & (1u << WIFI_IF_STA))) {
        return result(ESP_ERR_NOT_SUPPORTED);
    }
    radio.windows.interval_ms = ms;
    radio.windows.next = 0;
    atomic_store(&periodic, ms != 0);
    radio.wake();
    return result(ESP_OK);
}

#ifndef CONFIG_CEDARMAC_IDF_API
esp_err_t esp_wifi_connectionless_module_set_wake_interval(uint16_t ms)
{
    return now_set_interval(ms);
}
#endif

bool now_continuous(void)
{
    if (!now_active()) {
        return false;
    }
    lock();
    bool full = now_window_full(&radio.windows);
    unlock();
    return full;
}

now_plan_t now_schedule(int64_t now)
{
    if (!now_active() && !atomic_load(&periodic)) {
        return (now_plan_t){.until = INT64_MAX};
    }
    lock();
    now_plan_t plan = now_window_poll(&radio.windows, now);
    // Queued requests include every in-flight destination and spaced
    // retry. A pending retune also owns the PHY until we return home.
    if (ctx.count || ctx.visit.id || atomic_load(&dirty)) {
        plan.until = 0;
    }
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    for (unsigned i = 0; i < delayed_count; ++i) {
        const delayed_t *d = ctx.delayed[i];
        int64_t edge = d->epoch == radio.epoch ? d->due : now;
        // A ready retry cannot preempt active DMA or an in-place retry
        // under memory pressure. Wait for its interrupt or retry timer.
        if (ctx.sending && edge <= now) {
            continue;
        }
        if (!plan.edge || edge < plan.edge) {
            plan.edge = edge;
        }
    }
#endif
    unlock();
    return plan;
}

void now_sync(int64_t now, uint64_t timestamp, uint16_t beacon_tu)
{
    if (atomic_load(&ready)) {
        lock();
        now_window_sync(&radio.windows, now, timestamp, beacon_tu);
        unlock();
    }
}

static esp_err_t channel_request(const now_channel_request_t *req)
{
    if (!now_active()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    const esp_now_switch_channel_t *tx = req->tx;
    if (!req->cancel && (!req->duration || !req->channel || req->channel > 13 ||
        (tx && (!tx->data_len || tx->data_len > ESP_NOW_MAX_DATA_LEN_V2 ||
                !valid_destination(tx->dest_mac))))) {
        return ESP_ERR_INVALID_ARG;
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    return idf_now_channel(req);
#elif defined(CONFIG_CEDARMAC_NOW_ONLY)
    if (!req->cancel && (req->channel > 11 || req->second != WIFI_SECOND_CHAN_NONE)) {
        return ESP_ERR_INVALID_ARG;
    }
    return now_reserve(req, 0, NULL);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t esp_now_switch_channel_tx(esp_now_switch_channel_t *cfg)
{
    if (!cfg || (cfg->type != WIFI_OFFCHAN_TX_REQ && cfg->type != WIFI_OFFCHAN_TX_CANCEL)) {
        return ESP_ERR_INVALID_ARG;
    }
    return channel_request(&(now_channel_request_t){
        .tx = cfg, .id = &cfg->op_id, .channel = cfg->channel, .second = cfg->sec_channel,
        .duration = cfg->wait_time_ms, .cancel = cfg->type == WIFI_OFFCHAN_TX_CANCEL,
    });
}

esp_err_t esp_now_remain_on_channel(esp_now_remain_on_channel_t *cfg)
{
    if (!cfg || (cfg->type != WIFI_ROC_REQ && cfg->type != WIFI_ROC_CANCEL)) {
        return ESP_ERR_INVALID_ARG;
    }
    return channel_request(&(now_channel_request_t){
        .id = &cfg->op_id, .channel = cfg->channel, .second = cfg->sec_channel,
        .duration = cfg->wait_time_ms, .cancel = cfg->type == WIFI_ROC_CANCEL,
    });
}

static esp_err_t available_on(const peer_t *p, uint8_t channel)
{
    if (!(radio.online & (1u << p->role))) {
        return ESP_ERR_ESPNOW_IF;
    }
    // The API radio publishes a home channel only inside its country plan.
#ifdef CONFIG_CEDARMAC_IDF_API
    const unsigned last = 13;
#else
    const unsigned last = 11;
#endif
    if (!channel || channel > last || (p->channel && p->channel != channel)) {
        return ESP_ERR_ESPNOW_CHAN;
    }
    return ESP_OK;
}

static esp_err_t available(const peer_t *p)
{
    return available_on(p, radio.channel);
}

#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
esp_err_t cedarmac_now_get_peer_stats(const uint8_t *addr, cedarmac_now_stats_t *out)
{
    if (!addr || !out) {
        return ESP_ERR_ESPNOW_ARG;
    }
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    peer_t *p = find(addr);
    if (!p) {
        return result(ESP_ERR_ESPNOW_NOT_FOUND);
    }
    *out = p->stats;
    out->in_flight = ctx.sending && &ctx.peers[ctx.in_flight] == p && out->depth;
#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
    if (out->in_flight && ctx.queue[selected()]->internal) {
        out->in_flight = false;
    }
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    for (unsigned i = 0; i < delayed_count; ++i) {
        if (&ctx.peers[ctx.delayed[i]->peer] == p) {
            out->in_flight = true;
        }
    }
#endif
    return result(ESP_OK);
}

static void admission(const peer_set_t *peers, bool full, bool allocated)
{
    for (unsigned i = 0; i < WORDS; ++i) {
        for (uint32_t bits = peers->bits[i]; bits; bits &= bits - 1) {
            cedarmac_now_stats_t *s = &ctx.peers[32 * i + __builtin_ctz(bits)].stats;
            if (full) {
                ++s->queue_full;
            } else if (!allocated) {
                ++s->no_memory;
            } else {
                ++s->accepted;
                if (++s->depth > s->peak) {
                    s->peak = s->depth;
                }
            }
        }
    }
}

static void delivery(peer_t *peer, const now_tx_t *tx, bool acked, bool callback)
{
    cedarmac_now_stats_t *s = &peer->stats;
    --s->depth;
    s->callbacks += callback;
    if (!tx) {
        ++s->cancelled;
        return;
    }
    s->attempts += tx->attempts;
    s->retries += tx->attempts ? tx->attempts - 1 : 0;
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    if (tx->expired) {
        ++s->expired;
        return;
    }
#endif
    if (acked && (peer->addr[0] & 1)) {
        ++s->broadcast_sent;
    } else if (acked) {
        ++s->acked;
    } else if (ctx.visit.cancelled) {
        ++s->cancelled;
    } else if (ctx.tx_epoch != radio.epoch || available(peer) != ESP_OK) {
        ++s->channel_changed;
    } else if (!tx->attempts || tx->launch_error) {
        ++s->tx_errors;
    } else {
        ++s->failed;
    }
}
#endif

static esp_err_t enqueue(const peer_set_t *peers, const uint8_t *data, size_t len,
                         const cedarmac_now_policy_t *policy, bool internal)
{
    bool full = ctx.count == QUEUE_SIZE;
    request_t *r = full ? NULL : malloc(sizeof(*r) + len);
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    if (!internal) {
        admission(peers, full, r != NULL);
    }
#endif
    if (!r) {
        return ESP_ERR_ESPNOW_NO_MEM;
    }
    r->pending = *peers;
    r->len = len;
#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
    r->internal = internal;
#else
    (void)internal;
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    r->queued = esp_timer_get_time();
    r->override = policy != NULL;
    if (policy) {
        r->policy = *policy;
    }
#else
    (void)policy;
#endif
    memcpy(r->data, data, len);
    ctx.queue[(ctx.head + ctx.count) % QUEUE_SIZE] = r;
    ++ctx.count;
    return ESP_OK;
}

#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
static esp_err_t recovery_peer(const uint8_t *addr, peer_t **out)
{
    if (!addr) {
        return ESP_ERR_ESPNOW_ARG;
    }
    peer_t *p = find(addr);
    if (!p) {
        return ESP_ERR_ESPNOW_NOT_FOUND;
    }
    if (p->slot == WMAC_NOW_CLEAR || p->channel) {
        return ESP_ERR_ESPNOW_ARG;
    }
    if (busy(p)) {
        return ESP_ERR_INVALID_STATE;
    }
    *out = p;
    return ESP_OK;
}

esp_err_t cedarmac_now_set_responder(const uint8_t *addr, bool enable)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    peer_t *p;
    esp_err_t err = recovery_peer(addr, &p);
    if (err == ESP_OK) {
        p->responder = enable;
    }
    return result(err);
}

static esp_err_t send_probe(const peer_t *p, const probe_t *probe)
{
    peer_set_t peers = {0};
    include_peer(&peers, p - ctx.peers);
    const cedarmac_now_policy_t policy = {.max_retries = CEDARMAC_NOW_MAX_RETRIES};
    esp_err_t err = enqueue(&peers, (const uint8_t *)probe, sizeof(*probe), &policy, true);
    if (err == ESP_OK) {
        radio.wake();
    }
    return err;
}

// Called only after verified decryption, peer, channel and replay checks.
static bool recovery_message(const peer_t *p, const now_message_t *msg)
{
    probe_t probe;
    if (msg->len != sizeof(probe) || memcmp(msg->data, probe_magic, sizeof(probe_magic))) {
        return false;
    }
    memcpy(&probe, msg->data, sizeof(probe));
    if (probe.version != 1) {
        return false;
    }
    if (p->responder && probe.type == QUERY) {
        // Never advertise a temporary channel. Wait for another query
        // when this peer already has traffic pending.
        if (!ctx.visit.id && probe.channel == radio.channel && !busy(p)) {
            probe.type = REPLY;
            send_probe(p, &probe);
        }
        return true;
    }
#ifdef NOW_RECOVERY_CLIENT
    if (ctx.search.peer == p && probe.type == REPLY) {
        if (ctx.on_channel && !ctx.visit.cancelled && probe.channel == radio.channel &&
            esp_timer_get_time() < ctx.search.until &&
            !memcmp(probe.challenge, ctx.search.probe.challenge, sizeof(probe.challenge))) {
            ctx.search.matched = true;
        }
        return true;
    }
#endif
    return false;
}
#endif

#ifdef NOW_RECOVERY_CLIENT
static esp_err_t next_probe(void)
{
    search_t *s = &ctx.search;
    ctx.visit.channel = s->channels[s->next++];
    s->probe.channel = ctx.visit.channel;
    random_bytes(s->probe.challenge, sizeof(s->probe.challenge));
    return send_probe(s->peer, &s->probe);
}

esp_err_t cedarmac_now_recover(const uint8_t *addr, const uint8_t *channels,
                               size_t count, uint16_t dwell_ms, cedarmac_now_search_cb_t done)
{
    if (!done || count > 11 || (count && !channels) || dwell_ms < 20 || dwell_ms > 500) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (ctx.count || ctx.visit.id || !radio.online || !radio.channel || radio.channel > 11) {
        return result(ESP_ERR_INVALID_STATE);
    }
    peer_t *p;
    esp_err_t err = recovery_peer(addr, &p);
    if (err != ESP_OK) {
        return result(err);
    }
    search_t search = {
        .peer = p, .channels = {radio.channel}, .count = 1, .done = done,
        .probe = {.version = 1, .type = QUERY},
    };
    memcpy(search.probe.magic, probe_magic, sizeof(probe_magic));
    unsigned seen = 1u << radio.channel;
    for (size_t i = 0; i < count; ++i) {
        unsigned ch = channels[i];
        if (!ch || ch > 11) {
            return result(ESP_ERR_INVALID_ARG);
        }
        if (!(seen & (1u << ch))) {
            search.channels[search.count++] = ch;
            seen |= 1u << ch;
        }
    }
    ctx.search = search;
    ctx.visit = (now_visit_t){
        .id = 1, .home = radio.channel, .online = radio.online, .duration = dwell_ms,
        .role = p->role, .tx = true, .recovering = true,
    };
    err = next_probe();
    if (err != ESP_OK) {
        ctx.visit = (now_visit_t){0};
        ctx.search = (search_t){0};
        return result(err);
    }
    publish_channel(0, 0);
    return result(ESP_OK);
}

esp_err_t cedarmac_now_cancel_recovery(void)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!ctx.visit.recovering || ctx.visit.cancelled) {
        return result(ESP_ERR_INVALID_STATE);
    }
    ctx.visit.cancelled = true;
    radio.wake();
    return result(ESP_OK);
}

// Release the reservation before invoking application code.
static void finish_search(cedarmac_now_search_status_t status, uint8_t channel)
{
    cedarmac_now_search_cb_t cb = ctx.search.done;
    publish_channel(channel, channel ? ctx.visit.online : 0);
    ctx.search = (search_t){0};
    ctx.visit = (now_visit_t){0};
    ctx.on_channel = false;
    unlock();
    cb(status, channel);
}

now_recovery_action_t now_recovery_advance(uint8_t *home, bool tuned)
{
    lock();
    if (!ctx.visit.cancelled) {
        if (tuned && ctx.search.matched) {
            *home = ctx.visit.channel;
            finish_search(CEDARMAC_NOW_FOUND, *home);
            return NOW_KEEP_CHANNEL;
        }
        ctx.search.failed |= !tuned;
        if (ctx.search.next < ctx.search.count) {
            if (next_probe() == ESP_OK) {
                unlock();
                return NOW_TRY_NEXT;
            }
            ctx.search.failed = true;
            ctx.search.next = ctx.search.count;
        }
    }
    unlock();
    return NOW_RESTORE;
}
#endif

static esp_err_t submit(const uint8_t *dest, const uint8_t *data, size_t len,
                        const cedarmac_now_policy_t *policy)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!data || !len || len > ESP_NOW_MAX_DATA_LEN_V2) {
        return result(ESP_ERR_ESPNOW_ARG);
    }
#ifdef NOW_RECOVERY_CLIENT
    if (ctx.visit.recovering) {
        return result(ESP_ERR_INVALID_STATE);
    }
#endif
    if (ctx.visit.id && (!ctx.on_channel || ctx.visit.cancelled)) {
        return result(ESP_ERR_INVALID_STATE);
    }
    peer_set_t peers = {0};
    for (unsigned i = 0; i < PEERS; ++i) {
        const peer_t *p = &ctx.peers[i];
        if (p->used && (!dest || !memcmp(p->addr, dest, 6))) {
            esp_err_t error = available(p);
            if (error != ESP_OK) {
                return result(error);
            }
            include_peer(&peers, i);
            if (dest) {
                break;
            }
        }
    }
    if (first_peer(&peers) == PEERS) {
        return result(ESP_ERR_ESPNOW_NOT_FOUND);
    }
    esp_err_t err = enqueue(&peers, data, len, policy, false);
    if (err == ESP_OK) {
        radio.wake();
    }
    return result(err);
}

esp_err_t esp_now_send(const uint8_t *dest, const uint8_t *data, size_t len)
{
    return submit(dest, data, len, NULL);
}

#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
static bool valid_policy(const uint8_t *addr, const cedarmac_now_policy_t *policy)
{
    return addr && !(addr[0] & 1) && valid_destination(addr) &&
           (!policy || policy->max_retries <= CEDARMAC_NOW_MAX_RETRIES);
}

esp_err_t cedarmac_now_set_peer_policy(const uint8_t *addr, const cedarmac_now_policy_t *policy)
{
    if (!valid_policy(addr, policy)) {
        return ESP_ERR_ESPNOW_ARG;
    }
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    peer_t *p = find(addr);
    if (!p) {
        return result(ESP_ERR_ESPNOW_NOT_FOUND);
    }
    if (busy(p)) {
        return result(ESP_ERR_INVALID_STATE);
    }
    p->policy = policy ? *policy : (cedarmac_now_policy_t){.max_retries = CEDARMAC_NOW_MAX_RETRIES};
    return result(ESP_OK);
}

esp_err_t cedarmac_now_send(const uint8_t *addr, const uint8_t *data, size_t len,
                            const cedarmac_now_policy_t *policy)
{
    return valid_policy(addr, policy) ? submit(addr, data, len, policy) : ESP_ERR_ESPNOW_ARG;
}

esp_err_t cedarmac_now_set_report_cb(cedarmac_now_report_cb_t cb)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (ctx.count) {
        return result(ESP_ERR_INVALID_STATE);
    }
    ctx.report = cb;
    return result(ESP_OK);
}
#endif

// Freeze ordinary queue admission during the two retunes. Reserve the
// peer and its payload together so a caller can immediately reuse the
// request buffer. The driver never holds the peer mutex while tuning.
esp_err_t now_reserve(const now_channel_request_t *req, uint8_t id, wifi_interface_t *role)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
#ifdef NOW_RECOVERY_CLIENT
    if (ctx.visit.recovering) {
        return result(ESP_ERR_INVALID_STATE);
    }
#endif
    if (req->cancel) {
        if (!ctx.visit.id || ctx.visit.id != *req->id || ctx.visit.cancelled ||
            ctx.visit.tx != (req->tx != NULL)) {
            return result(ESP_ERR_INVALID_ARG);
        }
        ctx.visit.cancelled = true;
        radio.wake();
        return result(ESP_OK);
    }
    if (ctx.visit.id || ctx.count || !radio.channel || !radio.online) {
        return result(ESP_ERR_INVALID_STATE);
    }
    wifi_interface_t iface = radio.online & 1 ? WIFI_IF_STA : WIFI_IF_AP;
    const esp_now_switch_channel_t *tx = req->tx;
    if (tx) {
        peer_t *p = find(tx->dest_mac);
        if (!p) {
            return result(ESP_ERR_ESPNOW_NOT_FOUND);
        }
        esp_err_t err = available_on(p, req->channel);
        if (err != ESP_OK) {
            return result(err);
        }
        iface = p->role;
        peer_set_t peers = {0};
        include_peer(&peers, p - ctx.peers);
        err = enqueue(&peers, tx->data, tx->data_len, NULL, false);
        if (err != ESP_OK) {
            return result(err);
        }
    }
    // Standalone mode has no Wi-Fi request counter.
    if (!id) {
        static uint8_t serial;
        if (!++serial) {
            ++serial;
        }
        id = serial;
    }
    ctx.visit = (now_visit_t){
        .id = id, .channel = req->channel, .home = radio.channel, .online = radio.online,
        .duration = req->duration, .role = iface, .tx = tx != NULL,
    };
    ctx.on_channel = false;
    *req->id = id;
    if (role) {
        *role = iface;
    }
    publish_channel(0, 0);
    radio.wake();
    return result(ESP_OK);
}

bool now_visit_pending(now_visit_t *out)
{
    if (!acquire()) {
        return false;
    }
    *out = ctx.visit;
    unlock();
    return out->id != 0;
}

void now_visit_start(void)
{
    lock();
    if (ctx.visit.id && !ctx.visit.cancelled) {
        publish_channel(ctx.visit.channel, ctx.visit.online);
        ctx.on_channel = true;
#ifdef NOW_RECOVERY_CLIENT
        if (ctx.visit.recovering) {
            ctx.search.until = esp_timer_get_time() + (int64_t)ctx.visit.duration * 1000;
        }
#endif
    }
    unlock();
}

bool now_visit_drain(void)
{
    lock();
    ctx.on_channel = false;
    publish_channel(0, 0);
    if (ctx.sending) {
        unlock();
        return false;
    }
    // A deadline can coincide with another send. Fail each unsent
    // destination exactly once, without transmitting on the home channel.
    while (ctx.count) {
        ctx.sending = true;
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
        ctx.selected = ctx.head;
#endif
        ctx.in_flight = first_peer(&ctx.queue[ctx.head]->pending);
        unlock();
        now_complete(NULL, false);
        lock();
    }
    unlock();
    return true;
}

bool now_visit_end(bool home)
{
    lock();
    bool cancelled = ctx.visit.cancelled;
#ifdef NOW_RECOVERY_CLIENT
    if (ctx.visit.recovering) {
        cedarmac_now_search_status_t status = !home ? CEDARMAC_NOW_SEARCH_ERROR :
            cancelled ? CEDARMAC_NOW_CANCELLED_SEARCH :
            ctx.search.failed ? CEDARMAC_NOW_SEARCH_ERROR : CEDARMAC_NOW_NOT_FOUND;
        finish_search(status, home ? ctx.visit.home : 0);
        return cancelled;
    }
#endif
    publish_channel(home ? ctx.visit.home : 0, home ? ctx.visit.online : 0);
    ctx.visit = (now_visit_t){0};
    ctx.on_channel = false;
    unlock();
    return cancelled;
}

static unsigned interface(const peer_t *p)
{
    return p->role == WIFI_IF_AP ? WMAC_AP_INTERFACE : 0;
}

static bool radio_key(const peer_t *p, uint8_t temporal[16])
{
    uint8_t lmk[16];
    bool ok = now_key_unwrap(ctx.wrapping_key, &p->lmk, lmk) &&
              now_key_radio(ctx.pmk, lmk, temporal);
    wipe(lmk, sizeof(lmk));
    return ok;
}

void now_keys(wmac_t *mac)
{
    if (!atomic_load(&dirty)) {
        return;
    }
    lock();
    // Never rewrite a key table while the radio is using an ESP-NOW slot.
    if (!ctx.sending) {
        unsigned limit = wmac_now_capacity();
        for (unsigned i = 0; i < limit; ++i) {
            wmac_remove_now_key(mac, i);
        }
        for (unsigned i = 0; i < PEERS; ++i) {
            const peer_t *p = &ctx.peers[i];
            if (p->used && p->slot < WMAC_NOW_KEYS && available(p) == ESP_OK) {
                uint8_t temporal[16];
                if (radio_key(p, temporal)) {
                    wmac_set_now_key(mac, interface(p), p->slot, p->addr, temporal);
                }
                wipe(temporal, sizeof(temporal));
            }
        }
        atomic_store(&dirty, false);
    }
    unlock();
}

static size_t encrypt_header(uint8_t *f, size_t n)
{
    if (!radio.tx_number) {
        // Start in a random part of the 48-bit space. Never reset the
        // counter on peer deletion, PMK change or ESP-NOW reinitialization.
        random_bytes(&radio.tx_number, 6);
        radio.tx_number >>= 1;
    }
    if (radio.tx_number >= UINT64_C(0xffffffffffff)) {
        return 0;
    }
    uint64_t pn = ++radio.tx_number;
    uint8_t *iv = f + NOW_HEADER;
    memmove(iv + 8, iv, n - NOW_HEADER);
    f[1] |= 0x40;
    iv[0] = pn;
    iv[1] = pn >> 8;
    iv[2] = 0;
    iv[3] = 0xe0; // Extended IV and ESP-NOW key ID 3.
    for (unsigned i = 0; i < 4; ++i) {
        iv[4 + i] = pn >> (16 + 8 * i);
    }
    memset(f + n + 8, 0, 8);
    return n + 16;
}

#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
// Look past a peer waiting for its retry, including later sends to the
// same address. The oldest request containing a ready destination wins.
static bool next_peer(int64_t now, unsigned *index, unsigned *dest)
{
    peer_set_t blocked = {0};
    if (ctx.sending) {
        include_peer(&blocked, ctx.in_flight);
    }
    for (unsigned i = 0; i < delayed_count; ++i) {
        const delayed_t *d = ctx.delayed[i];
        if (d->epoch == radio.epoch && now < d->due) {
            include_peer(&blocked, d->peer);
        }
    }
    for (unsigned i = 0; i < ctx.count; ++i) {
        unsigned slot = (ctx.head + i) % QUEUE_SIZE;
        peer_set_t ready = ctx.queue[slot]->pending;
        for (unsigned word = 0; word < WORDS; ++word) {
            ready.bits[word] &= ~blocked.bits[word];
        }
        unsigned peer = first_peer(&ready);
        if (peer != PEERS) {
            *index = slot;
            *dest = peer;
            return true;
        }
    }
    return false;
}

bool now_retry_pending(void)
{
    return delayed_count != 0;
}

bool now_defer(const now_tx_t *tx, const uint8_t *frame, int64_t due)
{
    lock();
    unsigned index, peer;
    // A visit owns the channel exclusively. Leave its cancellation and
    // recovery path unchanged. Never allocate for an uncontested retry.
    if (!ctx.sending || ctx.visit.id || ctx.tx_epoch != radio.epoch ||
        delayed_count == QUEUE_SIZE || !next_peer(esp_timer_get_time(), &index, &peer)) {
        unlock();
        return false;
    }
#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
    if (ctx.queue[selected()]->internal) {
        unlock();
        return false;
    }
#endif
    delayed_t *d = malloc(sizeof(*d) + tx->len);
    if (!d) {
        unlock();
        return false; // Continue to retry in place under memory pressure.
    }
    *d = (delayed_t){.peer = ctx.in_flight, .epoch = ctx.tx_epoch, .due = due, .tx = *tx};
    memcpy(d->frame, frame, tx->len);
    ctx.delayed[delayed_count++] = d;
    ctx.sending = false;
    unlock();
    return true;
}

static bool resume_retry(uint8_t *frame, now_tx_t *tx)
{
    for (unsigned i = 0; i < delayed_count; ++i) {
        delayed_t *d = ctx.delayed[i];
        if (d->peer != ctx.in_flight) {
            continue;
        }
        ctx.tx_epoch = d->epoch;
        *tx = d->tx;
        if (d->epoch == radio.epoch) {
            // Keep the encoded bytes, including sequence and retry state.
            memcpy(frame, d->frame, tx->len);
        } else {
            tx->len = 0;
        }
        wipe(d->frame, d->tx.len);
        free(d);
        ctx.delayed[i] = ctx.delayed[--delayed_count];
        ctx.delayed[delayed_count] = NULL;
        return true;
    }
    return false;
}
#endif

bool now_take(wmac_t *mac, uint8_t f[NOW_MAX_WIRE], now_tx_t *tx)
{
    if (!now_active() || !acquire()) {
        return false;
    }
    if (ctx.sending || !ctx.count || atomic_load(&dirty) ||
        (ctx.visit.id && (!ctx.on_channel || ctx.visit.cancelled))) {
        unlock();
        return false;
    }
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    if (!next_peer(esp_timer_get_time(), &ctx.selected, &ctx.in_flight)) {
        unlock();
        return false;
    }
    ctx.sending = true;
    if (resume_retry(f, tx)) {
        unlock();
        return true;
    }
    request_t *r = ctx.queue[ctx.selected];
#else
    request_t *r = ctx.queue[ctx.head];
    ctx.in_flight = first_peer(&r->pending);
    ctx.sending = true;
#endif
    ctx.tx_epoch = radio.epoch;
    peer_t *p = &ctx.peers[ctx.in_flight];
    *tx = (now_tx_t){.iface = interface(p), .key_slot = p->slot, .rate = p->rate};
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    // A peer cannot change while it has pending destinations. Fanout
    // therefore keeps one enqueue time but uses each peer's own budget.
    const cedarmac_now_policy_t *policy = r->override ? &r->policy : &p->policy;
    tx->max_retries = policy->max_retries;
    if (policy->max_age_us) {
        tx->deadline = r->queued > INT64_MAX - policy->max_age_us
                           ? INT64_MAX : r->queued + policy->max_age_us;
        if (esp_timer_get_time() >= tx->deadline) {
            tx->expired = true;
            unlock();
            return true;
        }
    }
#endif
    bool secure = p->slot != WMAC_NOW_CLEAR;
    if (available(p) == ESP_OK &&
        (!secure || wmac_now_key_matches(mac, tx->iface, p->slot, p->addr))) {
        uint32_t token;
        random_bytes(&token, sizeof(token));
        size_t n = now_encode(f, NOW_FRAME, radio.addr[p->role], p->addr, ctx.oui,
                              token, r->data, r->len);
        if (n && secure) {
            n = encrypt_header(f, n);
        }
        if (n) {
            memset(f + n, 0, 4);
            tx->len = n + 4;
        }
    }
    unlock();
    return true;
}

bool now_can_retry(void)
{
    lock();
    bool retry = ctx.sending && !ctx.visit.cancelled && ctx.tx_epoch == radio.epoch;
    unlock();
    return retry;
}

void now_complete(const now_tx_t *tx, bool acked)
{
    lock();
    if (!ctx.sending) {
        unlock();
        return;
    }
    request_t *r = ctx.queue[selected()];
    peer_t *p = &ctx.peers[ctx.in_flight];
    uint8_t dest[6], src[6];
    memcpy(dest, p->addr, 6);
    memcpy(src, radio.addr[p->role], 6);
    bool internal = false;
#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
    internal = r->internal;
#endif
    esp_now_send_cb_t cb = internal ? NULL : ctx.sent;
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    if (!internal) {
        delivery(p, tx, acked, cb != NULL);
    }
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    cedarmac_now_report_cb_t report = internal || (dest[0] & 1) ? NULL : ctx.report;
    cedarmac_now_report_t detail;
    if (report) {
        unsigned attempts = tx ? tx->attempts : 0;
        detail = (cedarmac_now_report_t){
            .status = !tx ? CEDARMAC_NOW_CANCELLED : tx->expired ? CEDARMAC_NOW_EXPIRED :
                      acked ? CEDARMAC_NOW_ACKED : CEDARMAC_NOW_FAILED,
            .attempts = attempts, .retries = attempts ? attempts - 1 : 0,
            .elapsed_us = esp_timer_get_time() - r->queued,
        };
        memcpy(detail.peer, dest, 6);
    }
#else
    (void)tx;
#endif
    esp_now_send_info_t info = {
        .src_addr = src, .des_addr = dest, .ifidx = p->role, .rate = p->rate,
        .tx_status = acked ? WIFI_SEND_SUCCESS : WIFI_SEND_FAIL,
    };
    ctx.sending = false;
    r->pending.bits[ctx.in_flight / 32] &= ~(1u << (ctx.in_flight % 32));
    if (first_peer(&r->pending) == PEERS) {
        wipe(r->data, r->len);
        free(r);
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
        // Close a hole in the ring without changing per-peer ordering.
        unsigned at = ctx.selected;
        while (at != ctx.head) {
            unsigned prev = (at + QUEUE_SIZE - 1) % QUEUE_SIZE;
            ctx.queue[at] = ctx.queue[prev];
            at = prev;
        }
#endif
        ctx.queue[ctx.head] = NULL;
        ctx.head = (ctx.head + 1) % QUEUE_SIZE;
        --ctx.count;
    }
    if (ctx.count || atomic_load(&dirty)) {
        radio.wake();
    }
    unlock();
    if (cb) {
        cb(&info, acked ? ESP_NOW_SEND_SUCCESS : ESP_NOW_SEND_FAIL);
    }
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    if (report) {
        report(&detail);
    }
#endif
}

static bool addressed(const uint8_t *dest, const peer_t *peer)
{
    if (!radio.online || !memcmp(dest, (uint8_t[6]){0}, 6)) {
        return false;
    }
    if (!memcmp(dest, now_broadcast, 6)) {
        return true;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if ((radio.online & (1u << i)) && (!peer || (unsigned)peer->role == i) &&
            !memcmp(dest, radio.addr[i], 6)) {
            return true;
        }
    }
    return false;
}

static bool duplicate(const uint8_t addr[6], uint32_t token)
{
    // Check clear retransmissions independently of authenticated packet
    // numbers. Clear traffic must never evict a protected peer's state.
    for (unsigned i = 0; i < RECENT; ++i) {
        if (ctx.recent[i].random == token && !memcmp(addr, ctx.recent[i].source, 6)) {
            return true;
        }
    }
    memcpy(ctx.recent[ctx.next].source, addr, 6);
    ctx.recent[ctx.next].random = token;
    ctx.next = (ctx.next + 1) % RECENT;
    return false;
}

bool now_receive(wmac_t *mac, const uint8_t *f, size_t len, size_t stripped,
                 const wifi_pkt_rx_ctrl_t *info)
{
    // A single worker owns this scratch space. Do not spend the radio
    // task's stack on the largest possible reassembled message.
    static now_message_t msg;
    if (!now_active() || !info || info->rx_state || info->aggregation ||
        !now_header(f, len) || len > NOW_FRAME + 16 || !acquire()) {
        return false;
    }
    esp_now_recv_cb_t cb = ctx.receive;
    peer_t *p = find(f + 10);
    bool secure = f[1] & 0x40;
    bool listening = cb != NULL;
#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
    listening |= p && p->responder;
#ifdef NOW_RECOVERY_CLIENT
    listening |= p && p == ctx.search.peer;
#endif
#endif
    // ESP-NOW broadcasts are always clear, even from an encrypted peer.
    // Such a peer's unicast must be protected. Recovery only listens for
    // protected messages, so clear ones still need a callback.
    bool protect = p && p->slot < WMAC_NOW_KEYS && (secure || !(f[4] & 1));
    if (!listening || (!secure && !cb) || info->channel != radio.channel || !addressed(f + 4, p) ||
        !memcmp(f + 10, radio.addr[0], 6) || !memcmp(f + 10, radio.addr[1], 6) ||
        (p && available(p) != ESP_OK) || secure != protect) {
        unlock();
        return false;
    }
    const uint8_t *body = f + NOW_HEADER;
    size_t length = len - NOW_HEADER;
    uint64_t pn = 0;
    if (secure) {
        if ((f[4] & 1) || length < 8 ||
            body[2] || body[3] != 0xe0 || atomic_load(&dirty) ||
            !wmac_now_key_matches(mac, interface(p), p->slot, p->addr)) {
            unlock();
            return false;
        }
        pn = body[0] | (body[1] << 8);
        for (unsigned i = 0; i < 4; ++i) {
            pn |= (uint64_t)body[4 + i] << (16 + 8 * i);
        }
        if (pn <= p->received) {
            unlock();
            return false;
        }
#ifndef CONFIG_CEDARMAC_NOW_ONLY
        if (wmac_software_mgmt(mac, interface(p))) {
            // PMF keeps the MIC on every action frame, including ESP-NOW.
            uint8_t temporal[16];
            bool ok = !stripped && radio_key(p, temporal) &&
                      now_key_open(temporal, f, len, pn, msg.data, sizeof(msg.data));
            wipe(temporal, sizeof(temporal));
            if (!ok) {
                wipe(&msg, sizeof(msg));
                unlock();
                return false;
            }
            body = msg.data;
            length -= 16;
        } else
#endif
        {
            // Only a verified hardware completion has stripped the MIC.
            if (stripped != 8) {
                unlock();
                return false;
            }
            body += 8;
            length -= 8;
        }
    } else if (stripped) {
        unlock();
        return false;
    }
    if (!now_decode(body, length, ctx.oui, &msg) ||
        (!secure && duplicate(f + 10, msg.random))) {
        wipe(&msg, sizeof(msg));
        unlock();
        return false;
    }
    if (secure) {
        p->received = pn;
#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
        if (recovery_message(p, &msg) || !cb) {
            wipe(&msg, sizeof(msg));
            unlock();
            return true;
        }
#endif
    }
    uint8_t src[6], dest[6];
    memcpy(src, f + 10, 6);
    memcpy(dest, f + 4, 6);
    wifi_pkt_rx_ctrl_t ctrl = *info;
    esp_now_recv_info_t rx = {.src_addr = src, .des_addr = dest, .rx_ctrl = &ctrl};
    unlock();
    cb(&rx, msg.data, msg.len);
    wipe(&msg, sizeof(msg));
    return true;
}
