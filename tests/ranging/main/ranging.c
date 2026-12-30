// SPDX-License-Identifier: MIT
// Two-board ranging without FTM or an access point. The measuring board
// pings, the hardware ACK ends the round trip, and the base then reports
// how long it took to send that ACK. Both then move to the next channel, so
// that reflections do not always add up in the same way. After two seconds
// without contact both return to the first channel.
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "cedarmac_time.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "protocol.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum { NOW_BODY = 39 };

static uint8_t local[6];
#ifndef CONFIG_RANGING_BASE
static uint8_t peer[6];
#endif
static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};
static QueueHandle_t inbox;
static volatile int32_t turnaround;
static volatile uint32_t turnaround_seq;
static volatile int32_t round_trip;
static volatile bool sent_ok;
static TaskHandle_t waiting;

typedef struct {
    message_t m;
    uint8_t from[6];
    int8_t rssi;
} letter_t;

// Runs in the radio task before the ESP-NOW receive callback.
static void sniff(void *buffer, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *p = buffer;
    message_t m;
    if (type != WIFI_PKT_MGMT || p->rx_ctrl.sig_len < NOW_BODY + sizeof(m) + 4 ||
        memcmp(p->payload + 4, local, 6)) {
        return;
    }
    memcpy(&m, p->payload + NOW_BODY, sizeof(m));
    uint64_t arrival, reply;
    if (m.magic == MAGIC && m.kind == PING) {
        bool ok = cedarmac_rx_time(&arrival) && cedarmac_rx_ack_time(&reply);
        turnaround = ok ? cedarmac_time_diff(reply, arrival) : -1;
        turnaround_seq = m.seq;
    }
}

static void received(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    letter_t l = {.rssi = info->rx_ctrl->rssi};
    if (len == sizeof(l.m)) {
        memcpy(&l.m, data, len);
        memcpy(l.from, info->src_addr, 6);
        if (l.m.magic == MAGIC) {
            xQueueSend(inbox, &l, 0);
        }
    }
}

static void sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    uint64_t departure, ack;
    round_trip = cedarmac_tx_time(&departure, &ack) ? cedarmac_time_diff(ack, departure) : -1;
    sent_ok = status == ESP_NOW_SEND_SUCCESS;
    if (waiting) {
        xTaskNotifyGive(waiting);
    }
}

static bool send(const uint8_t *to, const message_t *m)
{
    waiting = xTaskGetCurrentTaskHandle();
    ulTaskNotifyTake(pdTRUE, 0);
    if (esp_now_send(to, (const void *)m, sizeof(*m)) != ESP_OK) {
        return false;
    }
    // Retries on a busy channel take a while. The channel cannot change
    // until the driver reports the result.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return sent_ok;
}

static void add_peer(const uint8_t *address)
{
    if (!esp_now_is_peer_exist(address)) {
        esp_now_peer_info_t p = {.ifidx = WIFI_IF_STA};
        memcpy(p.peer_addr, address, 6);
        ESP_ERROR_CHECK(esp_now_add_peer(&p));
    }
    if (!(address[0] & 1)) {
        // DSSS frames, the ESP-NOW default, have no precise times.
        esp_now_rate_config_t rate = {.phymode = WIFI_PHY_MODE_11G, .rate = WIFI_PHY_RATE_6M};
        ESP_ERROR_CHECK(esp_now_set_peer_rate_config(address, &rate));
    }
}

static void tune(unsigned step)
{
    ESP_ERROR_CHECK(esp_wifi_set_channel(channels[step % CHANNELS], WIFI_SECOND_CHAN_NONE));
}

#ifdef CONFIG_RANGING_BASE
typedef struct {
    uint32_t seq;
    int32_t diff;
    int16_t mark;
    int8_t rssi;
} record_t;
static QueueHandle_t records;

// The USB console blocks while no program reads it. A blocked base would
// miss its channel change, so print from a task that may fall behind.
static void print_records(void *arg)
{
    record_t r;
    while (xQueueReceive(records, &r, portMAX_DELAY)) {
        printf("LOG %" PRIu32 " ch %u diff %" PRId32 " rssi %d mark %d\n", r.seq,
               channels[r.seq % CHANNELS], r.diff, r.rssi, r.mark);
    }
}

static void run(void)
{
    records = xQueueCreate(64, sizeof(record_t));
    xTaskCreate(print_records, "records", 3072, NULL, 1, NULL);
    vTaskPrioritySet(NULL, 5);
    // Pings carry their step number, which selects the channel. A new
    // client starts at step zero on the first channel.
    unsigned step = 0, hello = 0;
    int64_t heard = 0;
    struct {
        uint32_t seq;
        int32_t turnaround;
    } past[HISTORY] = {0};
    tune(step);
    for (;;) {
        letter_t l;
        if (!xQueueReceive(inbox, &l, pdMS_TO_TICKS(100))) {
            if (step % CHANNELS && esp_timer_get_time() - heard > LOST_MS * 1000) {
                step = 0;
                tune(step);
            }
            if (step % CHANNELS == 0) {
                message_t m = {.magic = MAGIC, .kind = HELLO, .seq = ++hello};
                send(broadcast, &m);
            }
        } else if (l.m.kind == PING) {
            heard = esp_timer_get_time();
            add_peer(l.from);
            message_t m = {.magic = MAGIC, .kind = REPORT, .seq = l.m.seq,
                           .turnaround = turnaround_seq == l.m.seq ? turnaround : -2};
            // Move on even if the report is lost. The client saw the ACK.
            send(l.from, &m);
            step = l.m.seq + 1;
            tune(step);
            unsigned at = l.m.last_seq % HISTORY;
            if (l.m.last_trip > 0 && past[at].seq == l.m.last_seq && past[at].turnaround > 0) {
                record_t record = {l.m.last_seq, l.m.last_trip - past[at].turnaround,
                                   l.m.mark, l.m.rssi};
                xQueueSend(records, &record, 0);
            }
            past[m.seq % HISTORY].seq = m.seq;
            past[m.seq % HISTORY].turnaround = m.turnaround;
        }
    }
}
#else
static bool wait_for(unsigned kind, uint32_t seq, letter_t *l, unsigned ms)
{
    int64_t end = esp_timer_get_time() + ms * 1000;
    int64_t left;
    while ((left = end - esp_timer_get_time()) > 0) {
        if (xQueueReceive(inbox, l, pdMS_TO_TICKS(left / 1000 + 1)) && l->m.kind == kind &&
            (kind == HELLO || l->m.seq == seq)) {
            return true;
        }
    }
    return false;
}

// Finds the base after a failed ping. If only the ACK was lost, the base is
// on the next channel. If the ping was lost, it still waits on the same one,
// for up to LOST_MS. Try those two first, then all of them. The base follows
// whatever step number it hears.
static bool recover(message_t *m)
{
    static const uint8_t ahead[] = {1, 3, 1, 3};
    int64_t end = esp_timer_get_time() + (LOST_MS + 500) * 1000;
    for (unsigned i = 0; esp_timer_get_time() < end; ++i) {
        m->seq += i < sizeof(ahead) ? ahead[i] : 1;
        tune(m->seq);
        vTaskDelay(1);
        if (send(peer, m)) {
            return true;
        }
    }
    return false;
}

static void run(void)
{
    letter_t l;
    unsigned lost = 0, unreported = 0, skipped = 0, searches = 0, good = 0;
    int64_t started = esp_timer_get_time();
    for (;;) {
        tune(0);
        int64_t search = esp_timer_get_time();
        while (!wait_for(HELLO, 0, &l, LOST_MS)) {
            printf("RANGE waiting for the base on channel %u\n", channels[0]);
        }
        memcpy(peer, l.from, 6);
        add_peer(peer);
        printf("RANGE base found after %d ms, search %u\n",
               (int)((esp_timer_get_time() - search) / 1000), ++searches);
        message_t m = {.magic = MAGIC, .kind = PING, .mark = -1};
        for (uint32_t seq = 0;; ++seq) {
            m.seq = seq;
            unsigned channel = channels[seq % CHANNELS];
            if (!send(peer, &m)) {
                ++lost;
                if (!recover(&m)) {
                    printf("RANGE lost at step %" PRIu32 "\n", seq);
                    break;
                }
                seq = m.seq;
                channel = channels[seq % CHANNELS];
                ++skipped;
            }
            int32_t trip = round_trip;
            m.last_seq = seq;
            m.last_trip = trip;
            if (wait_for(REPORT, seq, &l, 20)) {
                ++good;
                m.rssi = l.rssi;
                printf("HOP %" PRIu32 " ch %u trip %" PRId32 " turn %" PRId32 " diff %" PRId32 " rssi %d\n",
                       seq, channel, trip, l.m.turnaround, trip - l.m.turnaround, l.rssi);
            } else {
                ++unreported;
            }
            tune(seq + 1);
            vTaskDelay(1);
            if (seq % 500 == 499) {
                printf("RANGE good %u, no ACK %u, moved on %u, no report %u, searches %u, %d ms\n", good,
                       lost, skipped, unreported, searches,
                       (int)((esp_timer_get_time() - started) / 1000));
            }
#ifdef CONFIG_RANGING_DROP_TEST
            if (seq == 1201) {
                printf("RANGE silent on purpose\n");
                vTaskDelay(pdMS_TO_TICKS(3000));
            }
#endif
        }
    }
}
#endif

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_read_mac(local, ESP_MAC_WIFI_STA));
    inbox = xQueueCreate(8, sizeof(letter_t));
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    config.nvs_enable = 0;
    ESP_ERROR_CHECK(esp_wifi_init(&config));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(received));
    ESP_ERROR_CHECK(esp_now_register_send_cb(sent));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous_rx_cb(sniff));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    add_peer(broadcast);
    run();
}
