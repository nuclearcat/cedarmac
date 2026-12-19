// SPDX-License-Identifier: MIT
// ESP-NOW peer table and application API. Only the radio task accesses
// the hardware, and no application callback runs with the table locked.
#include "now.h"
#include "now_key.h"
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

enum { PEERS = ESP_NOW_MAX_TOTAL_PEER_NUM, QUEUE_SIZE = 8, RECENT = 32 };
_Static_assert(PEERS < 32 && WMAC_NOW_KEYS == ESP_NOW_MAX_ENCRYPT_PEER_NUM, "peer table");
_Static_assert(WIFI_IF_STA == 0 && WIFI_IF_AP == 1, "interface numbering");

typedef struct {
    bool used;
    uint8_t addr[6], channel, slot;
    wifi_interface_t role;
    wifi_phy_rate_t rate;
    void *priv;
    now_key_t lmk;
    uint64_t received;
} peer_t;

typedef struct {
    uint32_t pending;
    size_t len;
    uint8_t data[];
} request_t;

static struct {
    uint8_t addr[2][6], channel;
    unsigned roles, online;
    void (*wake)(void);
    uint64_t tx_number;
    uint32_t epoch;
} radio;
static struct {
    peer_t peers[PEERS];
    uint8_t pmk[16], wrapping_key[16], oui[3];
    bool pmk_set;
    unsigned cursor;
    esp_now_recv_cb_t receive;
    esp_now_send_cb_t sent;
    request_t *queue[QUEUE_SIZE];
    unsigned head, count;
    bool sending;
    unsigned in_flight;
    uint32_t tx_epoch;
    struct {
        uint8_t source[6];
        uint32_t random;
    } recent[RECENT];
    unsigned next;
} ctx;
static atomic_bool ready, active, dirty;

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
        memset(radio.addr, 0, sizeof(radio.addr));
        ++radio.epoch;
    }
    unlock();
    return idle;
}

void now_home(uint8_t channel, bool station, bool ap)
{
    if (!atomic_load(&ready)) {
        return;
    }
    lock();
    unsigned online = (station | (ap << 1)) & radio.roles;
    if (channel != radio.channel || online != radio.online) {
        radio.channel = channel;
        radio.online = online;
        ++radio.epoch;
        atomic_store(&dirty, true);
    }
    unlock();
}

bool now_active(void)
{
    return atomic_load(&active);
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
    if (ctx.sending) {
        return result(ESP_ERR_INVALID_STATE);
    }
    for (unsigned i = 0; i < ctx.count; ++i) {
        request_t *r = ctx.queue[(ctx.head + i) % QUEUE_SIZE];
        wipe(r->data, r->len);
        free(r);
    }
    atomic_store(&active, false);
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
    unsigned bit = 1u << (p - ctx.peers);
    for (unsigned i = 0; i < ctx.count; ++i) {
        if (ctx.queue[(ctx.head + i) % QUEUE_SIZE]->pending & bit) {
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
    for (unsigned i = 0; i < WMAC_NOW_KEYS; ++i) {
        if (!(used & (1u << i))) {
            return i;
        }
    }
    return WMAC_NOW_CLEAR;
}

static esp_err_t update_peer(const esp_now_peer_info_t *in, bool replace)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!in || in->channel > 13 || !memcmp(in->peer_addr, (uint8_t[6]){0}, 6) ||
        ((in->peer_addr[0] & 1) && (in->encrypt || memcmp(in->peer_addr, now_broadcast, 6))) ||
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
    unsigned rate = cfg->rate;
    bool valid = (cfg->phymode == WIFI_PHY_MODE_11B && rate <= 7 && rate != 4) ||
                 (cfg->phymode == WIFI_PHY_MODE_11G && rate >= 8 && rate <= 15) ||
                 (cfg->phymode == WIFI_PHY_MODE_HT20 &&
                  ((rate >= WIFI_PHY_RATE_MCS0_LGI && rate <= WIFI_PHY_RATE_MCS7_LGI) ||
                   (rate >= WIFI_PHY_RATE_MCS0_SGI && rate <= WIFI_PHY_RATE_MCS7_SGI)));
    if (!valid || cfg->dcm || cfg->ersu) {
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
    if (!now_active()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    return window == UINT16_MAX ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_now_switch_channel_tx(esp_now_switch_channel_t *cfg)
{
    return cfg ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_ESPNOW_ARG;
}

esp_err_t esp_now_remain_on_channel(esp_now_remain_on_channel_t *cfg)
{
    return cfg ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_ESPNOW_ARG;
}

static esp_err_t available(const peer_t *p)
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
    if (!radio.channel || radio.channel > last || (p->channel && p->channel != radio.channel)) {
        return ESP_ERR_ESPNOW_CHAN;
    }
    return ESP_OK;
}

esp_err_t esp_now_send(const uint8_t *dest, const uint8_t *data, size_t len)
{
    if (!acquire()) {
        return ESP_ERR_ESPNOW_NOT_INIT;
    }
    if (!data || !len || len > ESP_NOW_MAX_DATA_LEN_V2) {
        return result(ESP_ERR_ESPNOW_ARG);
    }
    uint32_t mask = 0;
    for (unsigned i = 0; i < PEERS; ++i) {
        const peer_t *p = &ctx.peers[i];
        if (p->used && (!dest || !memcmp(p->addr, dest, 6))) {
            esp_err_t error = available(p);
            if (error != ESP_OK) {
                return result(error);
            }
            mask |= 1u << i;
        }
    }
    if (!mask) {
        return result(ESP_ERR_ESPNOW_NOT_FOUND);
    }
    if (ctx.count == QUEUE_SIZE) {
        return result(ESP_ERR_ESPNOW_NO_MEM);
    }
    request_t *r = malloc(sizeof(*r) + len);
    if (!r) {
        return result(ESP_ERR_ESPNOW_NO_MEM);
    }
    r->pending = mask;
    r->len = len;
    memcpy(r->data, data, len);
    ctx.queue[(ctx.head + ctx.count) % QUEUE_SIZE] = r;
    ++ctx.count;
    radio.wake();
    return result(ESP_OK);
}

static unsigned interface(const peer_t *p)
{
    return p->role == WIFI_IF_AP ? WMAC_AP_INTERFACE : 0;
}

void now_keys(wmac_t *mac)
{
    if (!atomic_load(&dirty)) {
        return;
    }
    lock();
    // Never rewrite a key table while the radio is using an ESP-NOW slot.
    if (!ctx.sending) {
        for (unsigned i = 0; i < WMAC_NOW_KEYS; ++i) {
            wmac_remove_now_key(mac, i);
        }
        for (unsigned i = 0; i < PEERS; ++i) {
            const peer_t *p = &ctx.peers[i];
            if (p->used && p->slot < WMAC_NOW_KEYS && available(p) == ESP_OK) {
                uint8_t lmk[16], temporal[16];
                if (now_key_unwrap(ctx.wrapping_key, &p->lmk, lmk) &&
                    now_key_radio(ctx.pmk, lmk, temporal)) {
                    wmac_set_now_key(mac, interface(p), p->slot, p->addr, temporal);
                }
                wipe(lmk, sizeof(lmk));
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

bool now_take(wmac_t *mac, uint8_t f[NOW_MAX_WIRE], now_tx_t *tx)
{
    if (!now_active() || !acquire()) {
        return false;
    }
    if (ctx.sending || !ctx.count || atomic_load(&dirty)) {
        unlock();
        return false;
    }
    request_t *r = ctx.queue[ctx.head];
    ctx.in_flight = __builtin_ctz(r->pending);
    ctx.tx_epoch = radio.epoch;
    ctx.sending = true;
    peer_t *p = &ctx.peers[ctx.in_flight];
    *tx = (now_tx_t){.iface = interface(p), .key_slot = p->slot, .rate = p->rate};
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
    bool retry = ctx.sending && ctx.tx_epoch == radio.epoch;
    unlock();
    return retry;
}

void now_complete(bool acked)
{
    lock();
    if (!ctx.sending) {
        unlock();
        return;
    }
    request_t *r = ctx.queue[ctx.head];
    peer_t *p = &ctx.peers[ctx.in_flight];
    uint8_t dest[6], src[6];
    memcpy(dest, p->addr, 6);
    memcpy(src, radio.addr[p->role], 6);
    esp_now_send_cb_t cb = ctx.sent;
    esp_now_send_info_t info = {
        .src_addr = src, .des_addr = dest, .ifidx = p->role, .rate = p->rate,
        .tx_status = acked ? WIFI_SEND_SUCCESS : WIFI_SEND_FAIL,
    };
    ctx.sending = false;
    r->pending &= ~(1u << ctx.in_flight);
    if (!r->pending) {
        wipe(r->data, r->len);
        free(r);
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
        !now_header(f, len) || len > NOW_FRAME + 8 || !acquire()) {
        return false;
    }
    esp_now_recv_cb_t cb = ctx.receive;
    peer_t *p = find(f + 10);
    bool secure = f[1] & 0x40;
    if (!cb || info->channel != radio.channel || !addressed(f + 4, p) ||
        !memcmp(f + 10, radio.addr[0], 6) || !memcmp(f + 10, radio.addr[1], 6) ||
        (p && available(p) != ESP_OK) || secure != (p && p->slot < WMAC_NOW_KEYS)) {
        unlock();
        return false;
    }
    const uint8_t *body = f + NOW_HEADER;
    uint64_t pn = 0;
    if (secure) {
        // A verified CCMP receive completion retains the IV but excludes
        // the MIC. Never accept data lacking the hardware integrity check.
        if (stripped != 8 || (f[4] & 1) || len < NOW_HEADER + 8 ||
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
        body += 8;
    } else if (stripped) {
        unlock();
        return false;
    }
    if (!now_decode(body, len - (size_t)(body - f), ctx.oui, &msg) ||
        (!secure && duplicate(f + 10, msg.random))) {
        wipe(&msg, sizeof(msg));
        unlock();
        return false;
    }
    if (secure) {
        p->received = pn;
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
