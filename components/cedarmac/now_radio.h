// SPDX-License-Identifier: MIT
#pragma once

#include "now.h"
#include "tx_control.h"
#ifdef ESP_PLATFORM
#include "radio_wait.h"
#endif

#ifdef CONFIG_CEDARMAC_IDF_API
#include "idf_tx.h"
esp_err_t now_radio_raw(const idf_tx_t *request, tx_sequences_t *seq);
// Called only after the radio has released all DMA descriptors.
void now_radio_closed(void);
#endif

// One radio task services completions and installs keys between RX batches.
void now_radio_service(tx_sequences_t *station, tx_sequences_t *ap);
bool now_radio_idle(void);
#ifdef ESP_PLATFORM
// Consult before every wait, even while other services need the radio.
now_plan_t now_radio_plan(void);
// Standalone and disconnected stations can nap without a TIM.
bool now_radio_doze(const radio_wait_t *wait, now_plan_t plan, uint32_t *cause);
#endif
void now_radio_receive(const uint8_t *bytes, size_t len, uint8_t channel, uint8_t secondary);
