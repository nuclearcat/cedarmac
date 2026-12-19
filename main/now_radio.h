// SPDX-License-Identifier: MIT
#pragma once

#include "now.h"
#include "tx_control.h"

#ifdef CONFIG_CEDARMAC_IDF_API
#include "idf_tx.h"
esp_err_t now_radio_raw(const idf_tx_t *request, tx_sequences_t *seq);
// Called only after the radio has released all DMA descriptors.
void now_radio_closed(void);
#endif

// One radio task services completions and installs keys between RX batches.
void now_radio_service(tx_sequences_t *station, tx_sequences_t *ap);
bool now_radio_idle(void);
void now_radio_receive(const uint8_t *bytes, size_t len, uint8_t channel, uint8_t secondary);
