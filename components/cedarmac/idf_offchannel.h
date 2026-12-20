// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"
#ifdef CONFIG_CEDARMAC_STA_ONLY
#include <limits.h>
// All station visits used for roaming are handled by the association
// state machine. No application can reserve the shared auxiliary queue.
static inline bool idf_visit_busy(void) { return false; }
static inline bool idf_visit_paused(void) { return false; }
static inline bool idf_visit_null(void) { return false; }
static inline void idf_visit_ack(bool success) { (void)success; }
static inline void idf_visit_abort(void) {}
static inline wifi_second_chan_t idf_visit_secondary(void) { return WIFI_SECOND_CHAN_NONE; }
static inline unsigned idf_visit_wait(void) { return UINT_MAX; }
#else
#include "now.h"

// Only the radio task owns a channel visit. Public request structures are
// borrowed until admission, including the appended action body.
esp_err_t idf_visit_roc(wifi_roc_req_t *req, const uint8_t *bssid);
esp_err_t idf_visit_action(wifi_action_tx_req_t *req, const uint8_t *bssid);
esp_err_t idf_visit_now(const now_channel_request_t *req);
bool idf_visit_busy(void);
bool idf_visit_paused(void);
bool idf_visit_leaving(void);
bool idf_visit_raw(wifi_interface_t role);
bool idf_visit_null(void);
void idf_visit_ack(bool success);
void idf_visit_tx_done(bool success);
void idf_visit_rx(const uint8_t *frame, size_t len, uint8_t channel);
wifi_second_chan_t idf_visit_secondary(void);
unsigned idf_visit_wait(void);
void idf_visit_tick(bool ready, bool conflict);
void idf_visit_abort(void);

// Platform operations for the owned PHY, station control queue and RX filter.
esp_err_t idf_radio_visit(uint8_t channel, wifi_second_chan_t secondary, bool home);
bool idf_radio_pm(bool buffer);
void idf_radio_drain_aux(void);
void idf_radio_listen(bool enabled);
#endif
