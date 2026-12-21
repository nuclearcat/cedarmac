// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { CEDARMAC_NOW_MAX_RETRIES = 6 };
typedef struct {
    uint32_t max_age_us; // From enqueue to start of an attempt. Zero disables expiry.
    uint8_t max_retries; // 0..6, excluding the initial attempt. Zero still requests an ACK.
} cedarmac_now_policy_t;

#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
typedef enum {
    CEDARMAC_NOW_ACKED,
    CEDARMAC_NOW_FAILED,
    CEDARMAC_NOW_EXPIRED,
    CEDARMAC_NOW_CANCELLED,
} cedarmac_now_status_t;

typedef struct {
    uint8_t peer[6];
    cedarmac_now_status_t status;
    uint8_t attempts; // Zero if the packet never reached DMA.
    uint8_t retries;
    int64_t elapsed_us; // Includes queueing and retry delays.
} cedarmac_now_report_t;

// The driver owns the report for the duration of the callback.
typedef void (*cedarmac_now_report_cb_t)(const cedarmac_now_report_t *report);

// Set the policy for a registered unicast peer. NULL restores six retries
// and unlimited age. A queued or transmitting peer cannot be modified.
esp_err_t cedarmac_now_set_peer_policy(const uint8_t *peer, const cedarmac_now_policy_t *policy);
// Send a single unicast with a copied override. NULL uses the peer policy.
esp_err_t cedarmac_now_send(const uint8_t *peer, const uint8_t *data, size_t len,
                            const cedarmac_now_policy_t *policy);
// One report per unicast destination, in addition to the ESP-IDF send
// callback. Runs on the radio task. Pass NULL to stop reports. With
// independent retries, only sends to the same peer complete in order.
esp_err_t cedarmac_now_set_report_cb(cedarmac_now_report_cb_t cb);
#endif

#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
typedef struct {
    uint32_t accepted, queue_full, no_memory;
    uint32_t attempts, retries, acked, broadcast_sent;
    uint32_t failed, expired, cancelled, channel_changed, tx_errors;
    uint32_t callbacks;
    uint8_t depth, peak;
    bool in_flight;
} cedarmac_now_stats_t;

// Application traffic since peer registration. Depth includes the current
// destination until completion. In-flight includes a spaced retry, even
// while another peer transmits. Attempt totals update at completion.
esp_err_t cedarmac_now_get_peer_stats(const uint8_t *peer, cedarmac_now_stats_t *stats);
#endif

#ifdef CONFIG_CEDARMAC_ESPNOW_RECOVERY
// Authorize replies to a registered encrypted peer with channel zero.
// Disabled by default. Changing the peer registration clears permission.
esp_err_t cedarmac_now_set_responder(const uint8_t *peer, bool enable);

#ifdef CONFIG_CEDARMAC_NOW_ONLY
typedef enum {
    CEDARMAC_NOW_FOUND,
    CEDARMAC_NOW_NOT_FOUND,
    CEDARMAC_NOW_CANCELLED_SEARCH,
    CEDARMAC_NOW_SEARCH_ERROR,
} cedarmac_now_search_status_t;

// Called on the radio task after the search releases the send queue.
// Channel zero means the radio could not restore the original channel.
typedef void (*cedarmac_now_search_cb_t)(cedarmac_now_search_status_t status, uint8_t channel);

// Start after a missed application reply. The coordinator must have an
// encrypted, channel-zero registration. Try home first, then the distinct
// channels in the copied list (1..11). Dwell 20..500 ms on each.
esp_err_t cedarmac_now_recover(const uint8_t *coordinator, const uint8_t *channels,
                               size_t count, uint16_t dwell_ms, cedarmac_now_search_cb_t done);
esp_err_t cedarmac_now_cancel_recovery(void);
#endif
#endif

#ifdef __cplusplus
}
#endif
