// SPDX-License-Identifier: MIT
// Two-board counterpart to ht_echo.py. No laptop Wi-Fi or uplink needed.
#include "ht_burst.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip.h"
#include "lwip/prot/icmp.h"
#include "lwip/raw.h"
#include "lwip/tcpip.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BURST = 6, PERIOD_MS = 100, MAX_ECHO = 1480 };
static const uint16_t sizes[] = {1472, 1471, 1470, 1469, 128, 512, 961, 1202};

typedef struct {
    struct raw_pcb *pcb;
    ip_addr_t client;
    uint16_t id;
    unsigned target, sent, received, peak;
    esp_err_t error;
    uint8_t bytes[MAX_ECHO];
    char receipt[];
} trial_t;

static size_t packet_size(unsigned seq)
{
    return sizeof(struct icmp_echo_hdr) + sizes[seq % (sizeof(sizes) / sizeof(sizes[0]))];
}

// Process replies on the TCP/IP thread. A single wake can release dozens
// of replies into ESP-IDF's otherwise six-deep raw socket receive mailbox.
static uint8_t reply(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *src)
{
    trial_t *t = arg;
    unsigned hlen = ip_current_header_tot_len();
    if (!ip_addr_cmp(src, &t->client) || p->tot_len < hlen + sizeof(struct icmp_echo_hdr) ||
        p->tot_len > hlen + MAX_ECHO) {
        return 0;
    }
    unsigned n = p->tot_len - hlen;
    struct icmp_echo_hdr *echo = (void *)t->bytes;
    if (pbuf_copy_partial(p, t->bytes, n, hlen) != n || echo->type != ICMP_ER || echo->id != t->id) {
        return 0;
    }
    unsigned seq = ntohs(echo->seqno);
    bool valid = seq < t->sent && !echo->code && n == packet_size(seq) && !inet_chksum(echo, n);
    for (unsigned j = sizeof(*echo); valid && j < n; ++j) {
        valid = t->bytes[j] == (uint8_t)(seq + j);
    }
    if (!valid) {
        t->error = ESP_ERR_INVALID_RESPONSE;
    } else if (t->receipt[seq] == '0') {
        t->receipt[seq] = '1';
        ++t->received;
    }
    pbuf_free(p);
    return 1;
}

static void send_burst(void *arg)
{
    trial_t *t = arg;
    if (!t->pcb) {
        t->pcb = raw_new(IP_PROTO_ICMP);
        if (!t->pcb || raw_connect(t->pcb, &t->client) != ERR_OK) {
            t->error = ESP_FAIL;
            return;
        }
        raw_recv(t->pcb, reply, t);
    }
    while (t->sent < t->target && !t->error) {
        unsigned seq = t->sent;
        size_t n = packet_size(seq);
        struct pbuf *p = pbuf_alloc(PBUF_IP, n, PBUF_RAM);
        if (!p) {
            t->error = ESP_ERR_NO_MEM;
            break;
        }
        struct icmp_echo_hdr *echo = p->payload;
        *echo = (struct icmp_echo_hdr){.type = ICMP_ECHO, .id = t->id, .seqno = htons(seq)};
        for (size_t j = sizeof(*echo); j < n; ++j) {
            ((uint8_t *)echo)[j] = (uint8_t)(seq + j);
        }
        echo->chksum = inet_chksum(echo, n);
        err_t err = raw_send(t->pcb, p);
        pbuf_free(p);
        if (err != ERR_OK) {
            // The stock AP can reserve at most half its dynamic buffers
            // for a sleeping client. Retry only a refused submission.
            if (err != ERR_MEM) {
                t->error = ESP_FAIL;
            }
            break;
        }
        ++t->sent;
        // Both callbacks run on the TCP/IP thread. This is an application
        // count, including requests and replies already on the air.
        unsigned pending = t->sent - t->received;
        if (pending > t->peak) {
            t->peak = pending;
        }
    }
}

static void finish(void *arg)
{
    trial_t *t = arg;
    if (t->pcb) {
        raw_remove(t->pcb);
    }
}

esp_err_t ht_burst(uint32_t client, unsigned requests, unsigned *received)
{
    *received = 0;
    if (!client) {
        return ESP_ERR_INVALID_STATE;
    }
    if (requests < 12 || requests > 1200 || requests % BURST) {
        return ESP_ERR_INVALID_ARG;
    }
    // Store the receipt once, directly in its serial representation.
    trial_t *t = calloc(1, sizeof(*t) + requests + 1);
    if (!t) {
        return ESP_ERR_NO_MEM;
    }
    memset(t->receipt, '0', requests);
    static uint16_t run;
    t->id = htons(++run);
    ip_addr_set_ip4_u32(&t->client, client);
    unsigned stalls = 0;
    TickType_t when = xTaskGetTickCount();
    for (unsigned i = 1; i <= requests / BURST; ++i) {
        t->target = i * BURST;
        do {
            ESP_ERROR_CHECK(tcpip_callback_wait(send_burst, t) == ERR_OK ? ESP_OK : ESP_FAIL);
            if (t->sent == t->target) {
                break;
            }
            ++stalls;
            vTaskDelay(1);
        } while (xTaskGetTickCount() - when < pdMS_TO_TICKS(PERIOD_MS));
        if (t->sent != t->target) {
            break;
        }
        vTaskDelayUntil(&when, pdMS_TO_TICKS(PERIOD_MS));
    }
    // 800 ms plus one ten-beacon interval for any outstanding replies.
    vTaskDelay(pdMS_TO_TICKS(1824));
    ESP_ERROR_CHECK(tcpip_callback_wait(finish, t) == ERR_OK ? ESP_OK : ESP_FAIL);
    esp_err_t result = t->error;
    *received = t->received;
    printf("WIRE BURST %u %u %u %s\n", t->sent, stalls, t->peak, t->receipt);
    if (result == ESP_OK && t->sent != requests) {
        result = ESP_ERR_TIMEOUT;
    }
    free(t);
    return result;
}
