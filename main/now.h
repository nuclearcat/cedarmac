// SPDX-License-Identifier: MIT
#pragma once

#include "now_frame.h"
#include "wmac.h"

// Internal radio-task interface. The public application API is esp_now.h.
// A NULL address denotes a role unavailable in the selected build.
void now_attach(const uint8_t *station, const uint8_t *ap, void (*wake)(void));
// Atomically closes admission to esp_now_init when no context is active.
bool now_detach(void);
void now_home(uint8_t channel, bool station, bool ap);
bool now_active(void);

enum { NOW_MAX_WIRE = NOW_FRAME + 16 + 4 };
typedef struct {
    unsigned iface, key_slot;
    wifi_phy_rate_t rate;
    size_t len;
} now_tx_t;

// Called only by the radio task. A successful take always requires one
// completion, including failures to launch and changes to the home channel.
void now_keys(wmac_t *mac);
bool now_take(wmac_t *mac, uint8_t frame[NOW_MAX_WIRE], now_tx_t *tx);
void now_complete(bool acked);
bool now_can_retry(void);
bool now_receive(wmac_t *mac, const uint8_t *frame, size_t len, size_t stripped,
                 const wifi_pkt_rx_ctrl_t *info);
