// SPDX-License-Identifier: MIT
#include "idf_stats.h"
#include <assert.h>
#include <string.h>

static void check(uint32_t mask)
{
    const idf_stats_t s = {
        .rx_pool = 10, .sta_queue = 1, .ap_queue = 2, .sta_drops = 3, .ap_drops = 4,
        .sta_rx = 5, .sta_tx = 6, .sta_retries = 7, .ap_rx = 8, .ap_tx_done = 9, .ap_beacons = 10,
        .channel = 11, .secondary = 1, .tx_busy = 2, .rx_invalid = 12, .rx_chains = 13,
        .sta_failures = 14, .sta_collisions = 15, .sta_timeouts = 16, .ap_failures = 17, .ap_discarded = 18,
        .ps_policy = 2, .ps_effective = 0, .locks = 1, .naps = 23, .buffered = 21, .missed = 22,
        .wake_failures = 6, .tim_retries = 4,
        .off_us = 4294967555ULL, .longest_us = 921234,
#ifdef CONFIG_CEDARMAC_UAPSD
        .uapsd = 15, .triggers = 40, .service_frames = 71, .service_ends = 39, .service_wakes = 1,
#endif
        .sta_wait_peak_us = 40010, .sta_wait_timeouts = 7, .sta_nomem = 8, .netif_nomem = 9,
        .rx_skip_bar = 4, .rx_skip_timeout = 12,
        .sta_waits = 24, .netif_drops = 25, .rx_skipped = 26, .rx_nomem = 27,
        .delivered = 28, .rx_ampdu = 29, .rx_ba_window = 16, .tx_acked = 30, .tx_ba_acked = 31, .tx_amsdu = 32,
        .tx_ba_active = 97, .tx_ba_confirmed = 65, .rx_ba_active = 33, .rx_ba_received = 32, .reassembled = 12,
    };
    const char *expected[] = {
        "CedarMAC buffers rx_pool 10 sta_queued 1 ap_queued 2 sta_drops 3 ap_drops 4 "
        "sta_waits 24 netif_drops 25 rx_skipped 26 rx_nomem 27 "
        "rx_skip_bar 4 rx_skip_timeout 12 "
        "sta_wait_peak_us 40010 sta_wait_timeouts 7 sta_nomem 8 netif_nomem 9\n",
        "CedarMAC traffic sta_rx 5 sta_tx 6 sta_retries 7 ap_rx 8 ap_tx_done 9 beacons 10 "
        "delivered 28 rx_ampdu 29 rx_ba_window 16 ht_acked 30 tx_ba_acked 31 tx_amsdu 32 tx_ba_active 97 tx_ba_confirmed 65 rx_ba_active 33 rx_ba_received 32 reassembled 12\n",
        "CedarMAC radio channel 11 secondary 1 tx_busy 2 rx_invalid 12 rx_chains 13\n",
        "CedarMAC errors sta_failed 14 collisions 15 timeouts 16 ap_failed 17 ap_discarded 18\n",
        ("CedarMAC sleep policy 2 effective 0 locks 1 naps 23 buffered 21 missed 22 "
         "wake_failed 6 tim_retries 4 "
#ifdef CONFIG_CEDARMAC_UAPSD
         "uapsd 15 triggers 40 service_frames 71 service_ends 39 service_wakes 1 "
#endif
         "off_us 4294967555 longest_us 921234\n"),
    };
    FILE *file = tmpfile();
    assert(file && idf_stats_write(file, mask, &s) == ESP_OK);
    rewind(file);
    for (unsigned i = 0; i < 5; ++i) {
        if (mask & (1u << i)) {
            char line[256];
            assert(fgets(line, sizeof(line), file) && !strcmp(line, expected[i]));
        }
    }
    assert(fgetc(file) == EOF && !ferror(file));
    assert(!fclose(file));
}

int main(void)
{
    for (unsigned i = 0; i < 32; ++i) {
        check(i);
        check(i | (1u << 30));
    }
    check(WIFI_STATIS_ALL);
    puts("PASS  All Wi-Fi statistics masks select the expected counters and preserve 64-bit sleep times");
}
