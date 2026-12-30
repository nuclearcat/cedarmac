// SPDX-License-Identifier: MIT
#pragma once

#include "esp_now.h"
#include "now_frame.h"
#include "now_window.h"
#include "cedarmac_now.h"
#include "wmac.h"

// Internal radio-task interface. The public application API is esp_now.h.
// A NULL address denotes a role unavailable in the selected build.
void now_attach(const uint8_t *station, const uint8_t *ap, void (*wake)(void));
// Atomically closes admission to esp_now_init when no context is active.
bool now_detach(void);
void now_home(uint8_t channel, bool station, bool ap);
bool now_active(void);
// Nothing queued, in flight or visiting another channel.
bool now_idle(void);
// The interval belongs to the station. The receive window lasts only
// for one esp_now_init session. All settings wake the radio task.
esp_err_t now_set_interval(uint16_t ms);
bool now_continuous(void);
now_plan_t now_schedule(int64_t now);
void now_sync(int64_t now, uint64_t timestamp, uint16_t beacon_tu);

// The caller owns tx and id until the radio task accepts this request.
// The peer table then owns a copy and reserves the queue until return.
typedef struct {
    const esp_now_switch_channel_t *tx;
    uint8_t *id;
    uint8_t channel;
    wifi_second_chan_t second;
    uint32_t duration;
    bool cancel;
} now_channel_request_t;

#if defined(CONFIG_CEDARMAC_ESPNOW_RECOVERY) && defined(CONFIG_CEDARMAC_NOW_ONLY)
#define NOW_RECOVERY_CLIENT 1
typedef enum { NOW_TRY_NEXT, NOW_KEEP_CHANNEL, NOW_RESTORE } now_recovery_action_t;
now_recovery_action_t now_recovery_advance(uint8_t *home, bool tuned);
#endif

typedef struct {
    uint8_t id, channel, home;
    unsigned online;
    wifi_interface_t role;
    uint32_t duration;
    bool tx, cancelled;
#ifdef NOW_RECOVERY_CLIENT
    bool recovering;
#endif
} now_visit_t;

#ifdef CONFIG_CEDARMAC_NOW_ONLY
unsigned now_service_visit(uint8_t *channel, uint8_t *home);
void now_report_visit(const now_visit_t *visit, bool completed);
#endif

esp_err_t now_reserve(const now_channel_request_t *req, uint8_t id, wifi_interface_t *role);
bool now_visit_pending(now_visit_t *out);
void now_visit_start(void);
bool now_visit_drain(void);
// Returns true if cancellation won the race with the final retune.
bool now_visit_end(bool home);
#ifdef CONFIG_CEDARMAC_IDF_API
esp_err_t idf_now_channel(const now_channel_request_t *req);
#endif

enum { NOW_MAX_WIRE = NOW_FRAME + 16 + 4 };
typedef struct {
    unsigned iface, key_slot;
    wifi_phy_rate_t rate;
    size_t len;
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    int64_t deadline;
    uint8_t max_retries;
    bool expired;
#endif
#if defined(CONFIG_CEDARMAC_ESPNOW_TX_POLICY) || defined(CONFIG_CEDARMAC_ESPNOW_STATS)
    uint8_t attempts;
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    bool launch_error;
#endif
} now_tx_t;

// Called only by the radio task. A successful take always requires one
// completion, including failures to launch and changes to the home channel.
void now_keys(wmac_t *mac);
bool now_take(wmac_t *mac, uint8_t frame[NOW_MAX_WIRE], now_tx_t *tx);
// A NULL descriptor cancels a queued destination without a DMA submission.
void now_complete(const now_tx_t *tx, bool acked);
bool now_can_retry(void);
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
// Save an idle destination only when another peer can use the radio.
bool now_defer(const now_tx_t *tx, const uint8_t *frame, int64_t due);
bool now_retry_pending(void);
#endif
bool now_receive(wmac_t *mac, const uint8_t *frame, size_t len, size_t stripped,
                 const wifi_pkt_rx_ctrl_t *info);
