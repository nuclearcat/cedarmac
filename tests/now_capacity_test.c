// SPDX-License-Identifier: MIT
#include "now.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CAPACITY = CONFIG_CEDARMAC_ESPNOW_MAX_PEERS };
static wmac_t mac;
static uint8_t frame[NOW_MAX_WIRE];
static const uint8_t local[] = {2, 1, 0, 0, 0, 0}, payload[] = {9};
static unsigned callbacks, failures;
static uint8_t last[6];

static void wake(void) {}

static esp_now_peer_info_t peer(unsigned index)
{
    esp_now_peer_info_t p = {
        .peer_addr = {2, 2, 0, 0, index >> 8, index}, .ifidx = WIFI_IF_STA,
    };
    return p;
}

static void sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    ++callbacks;
    failures += status == ESP_NOW_SEND_FAIL;
    memcpy(last, info->des_addr, sizeof(last));
}

static void deliver(const esp_now_peer_info_t *p)
{
    now_tx_t tx;
    now_keys(&mac);
    assert(now_take(&mac, frame, &tx) && tx.len && !memcmp(frame + 4, p->peer_addr, 6));
    assert(esp_now_del_peer(p->peer_addr) == ESP_ERR_INVALID_STATE);
    unsigned before = callbacks;
    now_complete(&tx, true);
    assert(callbacks == before + 1 && !memcmp(last, p->peer_addr, 6));
}

static void full_table(void)
{
    for (unsigned i = 0; i < CAPACITY; ++i) {
        esp_now_peer_info_t p = peer(i);
        assert(esp_now_add_peer(&p) == ESP_OK);
    }
    esp_now_peer_info_t extra = peer(CAPACITY), out;
    assert(esp_now_add_peer(&extra) == ESP_ERR_ESPNOW_FULL);
    esp_now_peer_num_t num;
    assert(esp_now_get_peer_num(&num) == ESP_OK && num.total_num == CAPACITY);
    for (unsigned i = 0; i < CAPACITY; ++i) {
        esp_now_peer_info_t p = peer(i);
        assert(esp_now_fetch_peer(!i, &out) == ESP_OK && !memcmp(out.peer_addr, p.peer_addr, 6));
    }
    assert(esp_now_fetch_peer(false, &out) == ESP_ERR_ESPNOW_NOT_FOUND);
    assert(esp_now_send(NULL, payload, 1) == ESP_OK);
    for (unsigned i = 0; i < CAPACITY; ++i) {
        esp_now_peer_info_t p = peer(i);
        assert(esp_now_mod_peer(&p) == ESP_ERR_INVALID_STATE);
        deliver(&p);
        if (!i) {
            assert(esp_now_del_peer(p.peer_addr) == ESP_OK);
            assert(esp_now_add_peer(&extra) == ESP_OK);
        }
    }
    now_tx_t tx;
    assert(!now_take(&mac, frame, &tx) && callbacks == CAPACITY && !failures);
    assert(esp_now_del_peer(extra.peer_addr) == ESP_OK);
    esp_now_peer_info_t first = peer(0);
    assert(esp_now_add_peer(&first) == ESP_OK);
}

static void last_entry(void)
{
    esp_now_peer_info_t p = peer(CAPACITY - 1);
    for (unsigned i = 0; i < 8; ++i) {
        assert(esp_now_send(p.peer_addr, payload, 1) == ESP_OK);
    }
    assert(esp_now_send(p.peer_addr, payload, 1) == ESP_ERR_ESPNOW_NO_MEM);
    for (unsigned i = 0; i < 8; ++i) {
        deliver(&p);
    }
    esp_now_switch_channel_t *q = calloc(1, sizeof(*q) + 1);
    assert(q);
    q->type = WIFI_OFFCHAN_TX_REQ;
    q->channel = 11;
    q->wait_time_ms = 20;
    q->data_len = 1;
    q->data[0] = payload[0];
    memcpy(q->dest_mac, p.peer_addr, 6);
    assert(esp_now_switch_channel_tx(q) == ESP_OK);
    now_visit_start();
    deliver(&p);
    assert(now_visit_drain() && !now_visit_end(true));
    assert(esp_now_switch_channel_tx(q) == ESP_OK);
    q->type = WIFI_OFFCHAN_TX_CANCEL;
    assert(esp_now_switch_channel_tx(q) == ESP_OK);
    free(q);
    assert(now_visit_drain() && now_visit_end(true));
    assert(failures == 1 && !memcmp(last, p.peer_addr, 6));
    assert(callbacks == CAPACITY + 10);
}

static void independent_keys(void)
{
    unsigned keys = CAPACITY < ESP_NOW_MAX_ENCRYPT_PEER_NUM ? CAPACITY : ESP_NOW_MAX_ENCRYPT_PEER_NUM;
    assert(esp_now_set_pmk((const uint8_t[16]){1}) == ESP_OK);
    for (unsigned i = 0; i < keys; ++i) {
        esp_now_peer_info_t p = peer(CAPACITY - i - 1);
        p.encrypt = true;
        memset(p.lmk, i + 1, sizeof(p.lmk));
        assert(esp_now_mod_peer(&p) == ESP_OK);
    }
    if (CAPACITY > keys) {
        esp_now_peer_info_t p = peer(0);
        p.encrypt = true;
        assert(esp_now_mod_peer(&p) == ESP_ERR_ESPNOW_FULL);
    }
    esp_now_peer_num_t num;
    assert(esp_now_get_peer_num(&num) == ESP_OK && num.encrypt_num == (int)keys);
    esp_now_peer_info_t p = peer(CAPACITY - 1);
    assert(esp_now_send(p.peer_addr, payload, 1) == ESP_OK);
    deliver(&p);
    assert(esp_now_del_peer(p.peer_addr) == ESP_OK);
}

int main(void)
{
    now_attach(local, NULL, wake);
    now_home(6, true, false);
    assert(esp_now_init() == ESP_OK && esp_now_register_send_cb(sent) == ESP_OK);
    full_table();
    last_entry();
    independent_keys();
    assert(esp_now_deinit() == ESP_OK && now_detach());
    printf("PASS  ESP-NOW capacity %u, queue snapshots, slot reuse, channel visits and key limits\n", CAPACITY);
    return 0;
}
