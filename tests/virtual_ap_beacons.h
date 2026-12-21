// SPDX-License-Identifier: MIT
#pragma once

#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

// Only measure the two BSSIDs found by exact test SSID on the stock peer.
// The Wi-Fi callback publishes a completed sample with each count update.
enum { BEACON_SAMPLES = 32, INTERVAL_US = 100 * 1024, HALF_US = INTERVAL_US / 2 };
static struct {
    uint8_t bssid[2][6];
    atomic_uint count;
    struct {
        uint32_t received, common_tsf;
        unsigned bss, phase;
    } samples[BEACON_SAMPLES];
} paired_beacons;

static void measure_beacon(void *data, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *pkt = data;
    unsigned i = paired_beacons.count;
    if (i >= BEACON_SAMPLES || !pkt || type != WIFI_PKT_MGMT || pkt->rx_ctrl.rx_state ||
        pkt->rx_ctrl.sig_len < 40 || pkt->payload[0] != 0x80 ||
        pkt->payload[32] != 100 || pkt->payload[33] || memcmp(pkt->payload + 10, pkt->payload + 16, 6)) {
        return;
    }
    for (unsigned bss = 0; bss < 2; ++bss) {
        if (!memcmp(pkt->payload + 16, paired_beacons.bssid[bss], 6)) {
            uint64_t tsf;
            memcpy(&tsf, pkt->payload + 24, sizeof(tsf)); // Both ESP32s are little-endian.
            // The stock ESP32 may repeat rx_ctrl.timestamp across
            // multiple frames. Take each callback's arrival time.
            paired_beacons.samples[i].received = esp_timer_get_time();
            paired_beacons.samples[i].common_tsf = tsf - (bss ? HALF_US : 0);
            paired_beacons.samples[i].bss = bss;
            paired_beacons.samples[i].phase = tsf % INTERVAL_US;
            paired_beacons.count = i + 1;
            break;
        }
    }
}

static esp_err_t measure_pair(uint8_t channel, const uint8_t bssid[2][6])
{
    memcpy(paired_beacons.bssid, bssid, sizeof(paired_beacons.bssid));
    paired_beacons.count = 0;
    wifi_promiscuous_filter_t filter = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
    esp_err_t err = esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    if (err == ESP_OK) {
        err = esp_wifi_set_promiscuous_filter(&filter);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_promiscuous_rx_cb(measure_beacon);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_promiscuous(true);
    }
    if (err == ESP_OK) {
        for (unsigned i = 0; i < 80 && paired_beacons.count < BEACON_SAMPLES; ++i) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        err = esp_wifi_set_promiscuous(false);
    }
    esp_wifi_set_promiscuous_rx_cb(NULL);
    if (err != ESP_OK || paired_beacons.count != BEACON_SAMPLES) {
        return err == ESP_OK ? ESP_ERR_TIMEOUT : err;
    }
    unsigned hits[2] = {0}, on_time[2] = {0}, spaced = 0, clocked = 0;
    for (unsigned i = 0; i < BEACON_SAMPLES; ++i) {
        unsigned bss = paired_beacons.samples[i].bss;
        ++hits[bss];
        on_time[bss] += paired_beacons.samples[i].phase < 4000;
        if (i && paired_beacons.samples[i - 1].bss != bss) {
            uint32_t gap = paired_beacons.samples[i].received - paired_beacons.samples[i - 1].received;
            spaced += gap >= HALF_US - 4000 && gap <= HALF_US + 4000;
            // A busy medium delays both the transmitted TSF and the
            // arrival. Check the clock offset independently of that delay.
            uint32_t elapsed = paired_beacons.samples[i].common_tsf - paired_beacons.samples[i - 1].common_tsf;
            uint32_t error = elapsed - gap;
            clocked += error <= 1000 || 0u - error <= 1000;
        }
    }
    printf("WIRE BEACONS %u %u %u %u %u\n", hits[0], hits[1], on_time[0] + on_time[1], spaced, clocked);
    return hits[0] >= 12 && hits[1] >= 12 && clocked >= 27 &&
           2 * on_time[0] > hits[0] && 2 * on_time[1] > hits[1] && spaced >= 16 ? ESP_OK : ESP_FAIL;
}
