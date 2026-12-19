// SPDX-License-Identifier: MIT
#pragma once

#include "now.h"
#include "tx_control.h"

// One radio task services completions and installs keys between RX batches.
void now_radio_service(tx_sequences_t *station, tx_sequences_t *ap);
bool now_radio_idle(void);
void now_radio_receive(const uint8_t *bytes, size_t len, uint8_t channel, uint8_t secondary);
