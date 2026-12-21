// SPDX-License-Identifier: MIT
#include "idf_stats.h"
#include <inttypes.h>

esp_err_t idf_stats_write(FILE *out, uint32_t modules, const idf_stats_t *s)
{
    if ((modules & WIFI_STATIS_BUFFER) &&
        fprintf(out, "CedarMAC buffers rx_pool %u sta_queued %u ap_queued %u sta_drops %u ap_drops %u "
                     "sta_waits %u netif_drops %u rx_skipped %u rx_nomem %u "
                     "rx_skip_bar %u rx_skip_timeout %u "
                     "sta_wait_peak_us %u sta_wait_timeouts %u sta_nomem %u netif_nomem %u\n",
                s->rx_pool, s->sta_queue, s->ap_queue, s->sta_drops, s->ap_drops,
                s->sta_waits, s->netif_drops, s->rx_skipped, s->rx_nomem,
                s->rx_skip_bar, s->rx_skip_timeout,
                s->sta_wait_peak_us, s->sta_wait_timeouts, s->sta_nomem, s->netif_nomem) < 0) {
        return ESP_FAIL;
    }
    if ((modules & WIFI_STATIS_RXTX) &&
        fprintf(out, "CedarMAC traffic sta_rx %u sta_tx %u sta_retries %u ap_rx %u ap_tx_done %u beacons %u "
                     "delivered %u rx_ampdu %u rx_ba_window %u ht_acked %u tx_ba_acked %u tx_amsdu %u "
                     "tx_ba_active %u tx_ba_confirmed %u rx_ba_active %u rx_ba_received %u reassembled %u\n",
                s->sta_rx, s->sta_tx, s->sta_retries, s->ap_rx, s->ap_tx_done, s->ap_beacons,
                s->delivered, s->rx_ampdu, s->rx_ba_window, s->tx_acked, s->tx_ba_acked, s->tx_amsdu,
                s->tx_ba_active, s->tx_ba_confirmed, s->rx_ba_active, s->rx_ba_received, s->reassembled) < 0) {
        return ESP_FAIL;
    }
    if ((modules & WIFI_STATIS_HW) &&
        fprintf(out, "CedarMAC radio channel %u secondary %u tx_busy %u rx_invalid %u rx_chains %u\n",
                s->channel, s->secondary, s->tx_busy, s->rx_invalid, s->rx_chains) < 0) {
        return ESP_FAIL;
    }
    if ((modules & WIFI_STATIS_DIAG) &&
        fprintf(out, "CedarMAC errors sta_failed %u collisions %u timeouts %u ap_failed %u ap_discarded %u\n",
                s->sta_failures, s->sta_collisions, s->sta_timeouts, s->ap_failures, s->ap_discarded) < 0) {
        return ESP_FAIL;
    }
    if ((modules & WIFI_STATIS_PS) &&
        fprintf(out, "CedarMAC sleep policy %u effective %u locks %u naps %u buffered %u missed %u "
                     "wake_failed %u tim_retries %u "
#ifdef CONFIG_CEDARMAC_UAPSD
                     "uapsd %u triggers %u service_frames %u service_ends %u service_wakes %u "
#endif
                     "off_us %" PRIu64 " longest_us %" PRIu64 "\n",
                s->ps_policy, s->ps_effective, s->locks, s->naps, s->buffered, s->missed,
                s->wake_failures, s->tim_retries,
#ifdef CONFIG_CEDARMAC_UAPSD
                s->uapsd, s->triggers, s->service_frames, s->service_ends, s->service_wakes,
#endif
                s->off_us, s->longest_us) < 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
}
