// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"
#include "rx_dma.h"
#include "tx_control.h"

// The shared radio task owns both roles. Never start another RX ring or ISR.
uint8_t softap_radio_channel(void);
esp_err_t softap_radio_prepare(void);
#ifndef CONFIG_CEDARMAC_IDF_API
// Undo a complete or partial prepare before any radio task has started.
void softap_radio_abandon(void);
#endif
esp_err_t softap_radio_start(uint8_t channel);
void softap_radio_receive(rx_phy_t phy, const uint8_t *frame, size_t len, size_t stripped);
void softap_radio_service(void);
#ifdef CONFIG_CEDARMAC_IDF_API
bool softap_radio_idle(void);
void softap_radio_stop(void);
void softap_radio_inactive(uint16_t seconds);
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
const uint8_t *softap_radio_mac(void);
tx_sequences_t *softap_radio_sequences(void);
#endif
