// SPDX-License-Identifier: MIT
#include "now.h"
#include "now_key.h"
#include "rx_dma.h"
#include "rx_services.h"
#include "esp_wifi.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifndef CONFIG_CEDARMAC_NOW_ONLY
#include <openssl/evp.h>
#endif

static const uint8_t sta[] = {2, 1, 2, 3, 4, 5}, ap[] = {2, 1, 2, 3, 4, 6};
static const uint8_t plain[] = {2, 7, 7, 7, 7, 1}, secure[] = {2, 7, 7, 7, 7, 2};
_Static_assert(ESP_NOW_MAX_DATA_LEN == 250 && ESP_NOW_MAX_DATA_LEN_V2 == 1470,
               "ESP32 ESP-NOW v1 and v2 payload limits");
_Static_assert(sizeof(((now_message_t *)0)->data) >= ESP_NOW_MAX_DATA_LEN_V2,
               "Both receiver layouts must hold a full v2 payload");
wmac_t test_mac;
static rx_queue_t rx;
static unsigned notified, sent, failed, received;
static _Alignas(4) uint8_t frame[NOW_MAX_WIRE];
static uint8_t payload[ESP_NOW_MAX_DATA_LEN_V2];
static size_t expected_len = sizeof(payload), expected_wire;
static wifi_pkt_rx_ctrl_t ctrl = {.channel = 6, .rssi = -40};

static void wake(void)
{
    ++notified;
}

static esp_now_peer_info_t peer(const uint8_t *addr, bool encrypt)
{
    esp_now_peer_info_t p = {.ifidx = WIFI_IF_STA, .encrypt = encrypt, .channel = 6};
    memcpy(p.peer_addr, addr, 6);
    if (encrypt) {
        memset(p.lmk, addr[5], sizeof(p.lmk));
    }
    return p;
}

static void on_send(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    assert(esp_now_is_peer_exist(info->des_addr));
    assert(!memcmp(info->src_addr, info->ifidx == WIFI_IF_AP ? ap : sta, 6));
    assert((status == ESP_NOW_SEND_SUCCESS) == (info->tx_status == WIFI_SEND_SUCCESS));
    ++sent;
    failed += status == ESP_NOW_SEND_FAIL;
}

static void on_receive(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    esp_now_peer_num_t num;
    assert(esp_now_get_peer_num(&num) == ESP_OK);
    assert(info->rx_ctrl->channel == 6 && info->rx_ctrl->rssi == -40);
    if (expected_wire) {
        assert(info->rx_ctrl->sig_len == expected_wire);
    }
    assert(len > 0 && (size_t)len == expected_len && expected_len <= sizeof(payload));
    assert(!memcmp(data, payload, expected_len));
    ++received;
}

// Complete one descriptor as the ESP32 would. The four-byte status
// word takes the place of the FCS. A hardware-verified MIC is absent.
static void deliver(size_t n, size_t stripped)
{
    expected_wire = n + stripped + 4;
    size_t total = RX_PREFIX + ((expected_wire + 3) & ~(size_t)3) - stripped;
    assert(expected_wire <= NOW_MAX_WIRE && total <= RX_BUFFER_SIZE);
    mac_desc_t *d = rx.head;
    assert(dma_idle(d));
    uint8_t *b = d->buffer;
    memset(b, 0, total);
    b[0] = 96 + ctrl.rssi;
    b[3] = 0x10;
    b[RX_PREFIX] = expected_wire;
    b[RX_PREFIX + 1] = expected_wire >> 8;
    memcpy(b + RX_PREFIX + 4, frame, n);
    d->control = DMA_OWNED | DMA_END | dma_counts(RX_BUFFER_SIZE, total);
    size_t len;
    uint8_t *bytes;
    assert(rx_collect(&rx, &bytes, &len) == 1 && bytes == b && len == total);
    unsigned before = received;
    rx_services_read(&bytes, &len, ctrl.channel, 0);
    assert(received == before + 1);
    assert(!rx_rearm(&rx, 1));
    expected_wire = 0;
}

static void receive_lengths(void)
{
    for (unsigned version = 1; version <= 2; ++version) {
        size_t limit = version == 1 ? ESP_NOW_MAX_DATA_LEN : ESP_NOW_MAX_DATA_LEN_V2;
        for (size_t len = 1; len <= limit; ++len) {
            size_t n = now_encode(frame, NOW_FRAME, plain, sta, now_oui,
                                  (version << 16) | len, payload, len);
            assert(n);
            if (version == 1) {
                // A v1 message has a single element with version 1.
                frame[NOW_HEADER + NOW_ACTION + NOW_IE - 1] = 1;
            }
            expected_len = len;
            deliver(n, 0);
        }
    }
    expected_len = sizeof(payload);
    puts("PASS  ESP-NOW DMA to callback for every v1 and v2 payload length");
}

static void keys(void)
{
    // AES-128 example from FIPS 197 and the same inputs for RFC 3394 §4.1.
    const uint8_t k[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    const uint8_t input[16] = {
        0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,
    };
    const uint8_t radio[16] = {
        0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a,
    };
    const uint8_t wrapped[24] = {
        0x1f,0xa6,0x8b,0x0a,0x81,0x12,0xb4,0x47,0xae,0xf3,0x4b,0xd8,
        0xfb,0x5a,0x7b,0x82,0x9d,0x3e,0x86,0x23,0x71,0xd2,0xcf,0xe5,
    };
    now_key_t stored;
    uint8_t out[16];
    assert(now_key_radio(k, input, out) && !memcmp(out, radio, 16));
    assert(now_key_wrap(k, input, &stored) && !memcmp(stored.bytes, wrapped, 24));
    assert(now_key_unwrap(k, &stored, out) && !memcmp(out, input, 16));
    stored.bytes[12] ^= 1;
    assert(!now_key_unwrap(k, &stored, out) && !memcmp(out, (uint8_t[16]){0}, 16));
    puts("PASS  ESP-NOW key adapter matches AES and key wrap examples and rejects damaged keys");
}

static void peers(void)
{
    uint32_t version;
    assert(esp_now_get_version(&version) == ESP_OK && version == 2);
    assert(esp_now_init() == ESP_ERR_ESPNOW_NOT_INIT);
    assert(esp_now_set_wake_window(20) == ESP_ERR_ESPNOW_NOT_INIT);
    assert(esp_wifi_connectionless_module_set_wake_interval(200) == ESP_ERR_WIFI_NOT_INIT);
    assert(esp_now_send(plain, payload, 1) == ESP_ERR_ESPNOW_NOT_INIT);
    now_attach(sta, ap, wake);
    now_home(6, true, true);
    assert(esp_now_init() == ESP_OK && now_active() && notified);
    assert(!now_detach());
    assert(esp_now_init() == ESP_OK);
    assert(esp_now_get_peer_num(NULL) == ESP_ERR_ESPNOW_ARG);
    esp_now_peer_info_t p = peer(now_broadcast, true);
    assert(esp_now_add_peer(&p) == ESP_ERR_ESPNOW_ARG);
    p = peer(secure, true);
    assert(esp_now_add_peer(&p) == ESP_ERR_INVALID_STATE);
    assert(esp_now_set_pmk((uint8_t[16]){1, 2, 3}) == ESP_OK);
    p = peer(sta, false);
    assert(esp_now_add_peer(&p) == ESP_ERR_ESPNOW_ARG);
    p = peer(plain, false);
    p.ifidx = (wifi_interface_t)-1;
    assert(esp_now_add_peer(&p) == ESP_ERR_ESPNOW_IF);
    p = peer(plain, false);
    assert(esp_now_mod_peer(&p) == ESP_ERR_ESPNOW_NOT_FOUND);
    for (int i = 1; i <= ESP_NOW_MAX_TOTAL_PEER_NUM; ++i) {
        p.peer_addr[5] = i;
        p.encrypt = i <= ESP_NOW_MAX_ENCRYPT_PEER_NUM;
        memset(p.lmk, i, 16);
        assert(esp_now_add_peer(&p) == ESP_OK);
        assert(esp_now_add_peer(&p) == ESP_ERR_ESPNOW_EXIST);
    }
    p.peer_addr[5] = 55;
    assert(esp_now_add_peer(&p) == ESP_ERR_ESPNOW_FULL);
    p.peer_addr[5] = 11;
    p.encrypt = true;
    assert(esp_now_mod_peer(&p) == ESP_ERR_ESPNOW_FULL);
    esp_now_peer_num_t num;
    assert(esp_now_get_peer_num(&num) == ESP_OK && num.total_num == 20 && num.encrypt_num == 6);
    assert(esp_now_set_pmk((uint8_t[16]){4, 3, 2, 1}) == ESP_OK);
    for (int i = 1; i <= 20; ++i) {
        assert(esp_now_fetch_peer(i == 1, &p) == ESP_OK && p.peer_addr[5] == i);
        assert(p.lmk[0] == (i <= 6 ? i : 0));
        assert(esp_now_del_peer(p.peer_addr) == ESP_OK);
    }
    assert(esp_now_fetch_peer(false, &p) == ESP_ERR_ESPNOW_NOT_FOUND);
    uint8_t custom[3] = {2, 55, 66}, oui[3];
    assert(esp_now_set_user_oui(custom) == ESP_OK);
    assert(esp_now_get_user_oui(oui) == ESP_OK && !memcmp(custom, oui, 3));
    assert(esp_now_set_user_oui(NULL) == ESP_OK);
    assert(esp_now_get_user_oui(oui) == ESP_OK && !memcmp(now_oui, oui, 3));
    assert(esp_now_get_user_oui(NULL) == ESP_ERR_ESPNOW_ARG);
    assert(esp_now_set_user_oui(custom) == ESP_OK);
    assert(esp_now_deinit() == ESP_OK && esp_now_init() == ESP_OK);
    assert(esp_now_get_user_oui(oui) == ESP_OK && !memcmp(now_oui, oui, 3));
    assert(esp_now_set_wake_window(UINT16_MAX) == ESP_OK);
    assert(now_continuous());
    puts("PASS  ESP-NOW peer limits, enumeration, PMK replacement and clean reinitialization");
}

static void windows(void)
{
    assert(esp_wifi_connectionless_module_set_wake_interval(100) == ESP_OK);
    assert(now_continuous() && now_schedule(10).start);
    unsigned calls = notified;
    assert(esp_now_set_wake_window(20) == ESP_OK && !now_continuous() && notified > calls);
    assert(esp_now_init() == ESP_OK && !now_continuous());
    now_keys(&test_mac);
    now_plan_t p = now_schedule(1000);
    assert(p.start && !p.until && p.edge == 21000);
    assert(now_schedule(21000).until == 96000);
    esp_now_peer_info_t dest = peer(plain, false);
    assert(esp_now_add_peer(&dest) == ESP_OK);
    assert(esp_now_send(plain, payload, 8) == ESP_OK);
    assert(!now_schedule(22000).until);
    now_tx_t tx;
    assert(now_take(&test_mac, frame, &tx) && tx.len && now_can_retry());
    assert(!now_schedule(23000).until);
    now_complete(&tx, true);
    assert(now_schedule(24000).until == 96000);
    assert(esp_now_del_peer(plain) == ESP_OK);
    assert(esp_now_set_wake_window(0) == ESP_OK && !now_continuous());
    assert(now_schedule(25000).until == 125000);
    assert(esp_now_deinit() == ESP_OK);
    assert(esp_now_set_wake_window(20) == ESP_ERR_ESPNOW_NOT_INIT);
    assert(esp_now_init() == ESP_OK && now_continuous());
    // The interval survives ESP-NOW deinit. The window returns to its default.
    assert(now_schedule(26000).edge == 126000);
    assert(esp_wifi_connectionless_module_set_wake_interval(0) == ESP_OK);
    assert(!now_schedule(27000).edge && now_continuous());
    puts("PASS  ESP-NOW schedule reconfiguration, pending TX, retries and init lifetime");
}

static void queue(void)
{
    esp_now_peer_info_t p = peer(plain, false);
    p.ifidx = WIFI_IF_AP;
    assert(esp_now_add_peer(&p) == ESP_OK);
    esp_now_rate_config_t rate = {.phymode = WIFI_PHY_MODE_11G, .rate = WIFI_PHY_RATE_1M_L};
    assert(esp_now_set_peer_rate_config(plain, &rate) == ESP_ERR_ESPNOW_ARG);
    rate.rate = WIFI_PHY_RATE_24M;
    assert(esp_now_set_peer_rate_config(plain, &rate) == ESP_OK);
    assert(esp_now_register_send_cb(on_send) == ESP_OK);
    assert(esp_now_send(plain, payload, 0) == ESP_ERR_ESPNOW_ARG);
    assert(esp_now_send(plain, payload, 1471) == ESP_ERR_ESPNOW_ARG);
    assert(esp_now_send(secure, payload, 10) == ESP_ERR_ESPNOW_NOT_FOUND);
    now_home(1, true, true);
    assert(esp_now_send(plain, payload, 1) == ESP_ERR_ESPNOW_CHAN);
    now_home(6, true, false);
    assert(esp_now_send(plain, payload, 1) == ESP_ERR_ESPNOW_IF);
    now_home(6, true, true);
    now_keys(&test_mac);
    for (unsigned n = 0; n < 8; ++n) {
        uint8_t copy = n;
        assert(esp_now_send(plain, &copy, 1) == ESP_OK);
    }
    assert(esp_now_send(plain, payload, 1) == ESP_ERR_ESPNOW_NO_MEM);
    assert(esp_now_set_user_oui(NULL) == ESP_ERR_INVALID_STATE);
    assert(esp_now_set_user_oui((uint8_t[3]){2, 0, 1}) == ESP_ERR_INVALID_STATE);
    assert(esp_now_del_peer(plain) == ESP_ERR_INVALID_STATE);
    now_tx_t tx;
    for (unsigned n = 0; n < 8; ++n) {
        assert(now_take(&test_mac, frame, &tx));
        assert(tx.len == 44 && frame[39] == n && !memcmp(frame + 10, ap, 6));
        assert(tx.rate == WIFI_PHY_RATE_24M && tx.iface == WMAC_AP_INTERFACE);
        assert(esp_now_deinit() == ESP_ERR_INVALID_STATE && now_can_retry());
        if (n == 7) {
            now_home(1, true, true);
            assert(!now_can_retry());
        }
        now_complete(&tx, n != 7);
    }
    assert(!now_take(&test_mac, frame, &tx) && sent == 8 && failed == 1);
    now_home(6, true, true);
    p = peer(now_broadcast, false);
    assert(esp_now_add_peer(&p) == ESP_OK);
    p = peer(secure, true);
    assert(esp_now_set_pmk((uint8_t[16]){1, 2, 3, 4}) == ESP_OK);
    assert(esp_now_add_peer(&p) == ESP_OK);
    assert(esp_now_send(NULL, payload, sizeof(payload)) == ESP_OK);
    assert(!now_take(&test_mac, frame, &tx));
    now_keys(&test_mac);
    assert(wmac_now_key_matches(&test_mac, 0, 0, secure));
    for (unsigned n = 0; n < 3; ++n) {
        assert(now_take(&test_mac, frame, &tx));
        assert(tx.len == (n == 2 ? NOW_MAX_WIRE : NOW_MAX_WIRE - 16));
        assert(tx.key_slot == (n == 2 ? 0 : WMAC_NOW_CLEAR));
        now_complete(&tx, true);
    }
    assert(sent == 11 && failed == 1);
    assert(esp_now_del_peer(plain) == ESP_OK);
    assert(esp_now_fetch_peer(true, &p) == ESP_OK && p.encrypt);
    assert(esp_now_fetch_peer(false, &p) == ESP_ERR_ESPNOW_NOT_FOUND);
    puts("PASS  ESP-NOW copied send queue, interface and channel checks, fanout and ACK callbacks");
}

#ifndef CONFIG_CEDARMAC_NOW_ONLY
static void receive_with_pmf(const esp_now_peer_info_t *p)
{
    // Build an independent full-size encrypted peer reply with OpenSSL.
    // The ESP32 vendor-action engine uses the non-QoS data CCMP profile.
    uint8_t plain[NOW_BODY], tk[16], nonce[13] = {0}, aad[22] = {0x80, 0x40};
    assert(now_key_radio((uint8_t[16]){1, 2, 3, 4}, p->lmk, tk));
    size_t n = now_encode(frame, NOW_FRAME, secure, sta, now_oui, 3, payload, sizeof(payload));
    assert(n == NOW_FRAME);
    memcpy(plain, frame + NOW_HEADER, sizeof(plain));
    memcpy(aad + 2, frame + 4, 18);
    memcpy(nonce + 1, secure, 6);
    nonce[12] = 3;
    frame[1] = 0x40;
    memcpy(frame + NOW_HEADER, (uint8_t[8]){3, 0, 0, 0xe0}, 8);
    EVP_CIPHER_CTX *ccm = EVP_CIPHER_CTX_new();
    int len;
    assert(ccm && EVP_EncryptInit_ex(ccm, EVP_aes_128_ccm(), NULL, NULL, NULL));
    assert(EVP_CIPHER_CTX_ctrl(ccm, EVP_CTRL_CCM_SET_IVLEN, sizeof(nonce), NULL));
    assert(EVP_CIPHER_CTX_ctrl(ccm, EVP_CTRL_CCM_SET_TAG, 8, NULL));
    assert(EVP_EncryptInit_ex(ccm, NULL, NULL, tk, nonce));
    assert(EVP_EncryptUpdate(ccm, NULL, &len, NULL, sizeof(plain)));
    assert(EVP_EncryptUpdate(ccm, NULL, &len, aad, sizeof(aad)));
    assert(EVP_EncryptUpdate(ccm, frame + 32, &len, plain, sizeof(plain)) && len == NOW_BODY);
    assert(EVP_EncryptFinal_ex(ccm, frame + n + 8, &len) && !len);
    assert(EVP_CIPHER_CTX_ctrl(ccm, EVP_CTRL_CCM_GET_TAG, 8, frame + n + 8));
    EVP_CIPHER_CTX_free(ccm);
    n += 16;
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl));
    wmac_enable_pmf(&test_mac, 0);
    assert(wmac_software_mgmt(&test_mac, 0) && !wmac_software_mgmt(&test_mac, 1));
    assert(!now_receive(&test_mac, frame, n - 8, 8, &ctrl));
    frame[n - 1] ^= 1;
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl) && received == 4);
    frame[n - 1] ^= 1;
    deliver(n, 0);
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl) && received == 5);
    wmac_clear_keys(&test_mac);
    assert(!wmac_software_mgmt(&test_mac, 0));
    puts("PASS  ESP-NOW with PMF verifies a 1470-byte message before delivery and replay tracking");
}
#endif

static void receive(void)
{
    rx_queue_init(&rx);
    assert(esp_now_register_recv_cb(on_receive) == ESP_OK);
    size_t n = now_encode(frame, NOW_FRAME, plain, sta, now_oui, 1, payload, sizeof(payload));
    assert(now_receive(&test_mac, frame, n, 0, &ctrl));
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl));
    n = now_encode(frame, NOW_FRAME, plain, now_broadcast, now_oui, 2, payload, sizeof(payload));
    assert(now_receive(&test_mac, frame, n, 0, &ctrl));
    n = now_encode(frame, NOW_FRAME, plain, secure, now_oui, 3, payload, sizeof(payload));
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl));
    n = now_encode(frame, NOW_FRAME, secure, sta, now_oui, 1, payload, sizeof(payload));
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl));
    // Model only verified hardware completions. No integrity trailer is
    // present in a decrypted ESP32 descriptor.
    memmove(frame + 32, frame + 24, n - 24);
    memset(frame + 24, 0, 8);
    frame[1] = 0x40;
    frame[24] = 1;
    frame[27] = 0xe0;
    n += 8;
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl));
    deliver(n, 8);
    assert(!now_receive(&test_mac, frame, n, 8, &ctrl));
    esp_now_peer_info_t p;
    assert(esp_now_get_peer(secure, &p) == ESP_OK);
    assert(esp_now_mod_peer(&p) == ESP_OK);
    now_keys(&test_mac);
    assert(!now_receive(&test_mac, frame, n, 8, &ctrl));
    frame[24] = 2;
    frame[32] ^= 1;
    assert(!now_receive(&test_mac, frame, n, 8, &ctrl));
    frame[32] ^= 1;
    assert(now_receive(&test_mac, frame, n, 8, &ctrl));
    assert(received == 4);
#ifndef CONFIG_CEDARMAC_NOW_ONLY
    receive_with_pmf(&p);
#endif
    receive_lengths();
    // An encrypted peer's broadcast is clear. Its clear unicast is refused.
    unsigned before = received;
    n = now_encode(frame, NOW_FRAME, secure, sta, now_oui, 9, payload, sizeof(payload));
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl) && received == before);
    n = now_encode(frame, NOW_FRAME, secure, now_broadcast, now_oui, 9, payload, sizeof(payload));
    frame[1] = 0x40;
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl) && !now_receive(&test_mac, frame, n, 8, &ctrl));
    frame[1] = 0;
    assert(now_receive(&test_mac, frame, n, 0, &ctrl) && received == before + 1);
    assert(!now_receive(&test_mac, frame, n, 0, &ctrl) && received == before + 1);
    assert(esp_now_unregister_recv_cb() == ESP_OK);
    assert(esp_now_unregister_send_cb() == ESP_OK);
    assert(esp_now_deinit() == ESP_OK);
    now_keys(&test_mac);
    assert(!WMAC_REG(&test_mac, 0x814) && !now_active());
    puts("PASS  ESP-NOW receive address checks, clear duplicates, protected integrity and replay state");
}

#ifdef CONFIG_CEDARMAC_NOW_ONLY
static void visits(void)
{
    now_visit_t v;
    esp_now_remain_on_channel_t r = {
        .type = WIFI_ROC_REQ, .channel = 11, .wait_time_ms = 1000,
    };
    assert(!now_visit_pending(&v));
    assert(esp_now_set_wake_window(0) == ESP_OK);
    now_keys(&test_mac);
    assert(now_schedule(1000).until == INT64_MAX);
    assert(esp_now_remain_on_channel(&r) == ESP_OK && r.op_id);
    now_keys(&test_mac);
    assert(!now_schedule(2000).until);
    assert(now_visit_pending(&v) && v.id == r.op_id && v.home == 6 && v.channel == 11);
    assert(esp_now_deinit() == ESP_ERR_INVALID_STATE);
    assert(esp_now_remain_on_channel(&r) == ESP_ERR_INVALID_STATE);
    esp_now_peer_info_t peer_info = peer(plain, false);
    peer_info.channel = 11;
    assert(esp_now_add_peer(&peer_info) == ESP_OK);
    now_visit_start();
    assert(esp_now_send(plain, payload, 250) == ESP_OK);
    r.type = WIFI_ROC_CANCEL;
    r.op_id++;
    assert(esp_now_remain_on_channel(&r) == ESP_ERR_INVALID_ARG);
    r.op_id = v.id;
    assert(esp_now_remain_on_channel(&r) == ESP_OK);
    assert(esp_now_send(plain, payload, 250) == ESP_ERR_INVALID_STATE);
    assert(now_visit_pending(&v) && v.cancelled);
    assert(now_visit_drain() && now_visit_end(true));
    assert(!now_visit_pending(&v) && esp_now_send(plain, payload, 250) == ESP_ERR_ESPNOW_CHAN);
    r.type = WIFI_ROC_REQ;
    r.channel = 12;
    assert(esp_now_remain_on_channel(&r) == ESP_ERR_INVALID_ARG);
    r.channel = 11;
    r.sec_channel = WIFI_SECOND_CHAN_BELOW;
    assert(esp_now_remain_on_channel(&r) == ESP_ERR_INVALID_ARG);
    assert(esp_now_del_peer(plain) == ESP_OK);
    now_keys(&test_mac);
    assert(now_schedule(3000).until == INT64_MAX);
    puts("PASS  Standalone ESP-NOW channel reservation, cancellation race and home-channel restoration");
}
#endif

int main(void)
{
    keys();
    wmac_configure(&test_mac);
    for (unsigned i = 0; i < sizeof(payload); ++i) {
        payload[i] = i * 29;
    }
    peers();
    queue();
    receive();
    assert(now_detach() && esp_now_init() == ESP_ERR_ESPNOW_NOT_INIT);
    now_attach(sta, NULL, wake);
    now_home(6, true, false);
    assert(esp_now_init() == ESP_OK);
    windows();
    esp_now_peer_info_t p = peer(plain, false);
    p.ifidx = WIFI_IF_AP;
    assert(esp_now_add_peer(&p) == ESP_ERR_ESPNOW_IF);
#ifdef CONFIG_CEDARMAC_NOW_ONLY
    visits();
#else
    esp_now_remain_on_channel_t r = {.type = WIFI_ROC_REQ, .channel = 11, .wait_time_ms = 100};
    assert(esp_now_remain_on_channel(&r) == ESP_ERR_NOT_SUPPORTED);
#endif
    assert(esp_now_deinit() == ESP_OK && now_detach());
    now_attach(NULL, ap, wake);
    assert(esp_now_init() == ESP_OK);
    assert(esp_now_set_wake_window(10) == ESP_ERR_NOT_SUPPORTED);
    assert(esp_wifi_connectionless_module_set_wake_interval(100) == ESP_ERR_NOT_SUPPORTED);
    assert(esp_now_deinit() == ESP_OK && now_detach());
    puts("PASS  ESP-NOW blocks Wi-Fi teardown while active and forgets disabled roles on restart");
}
