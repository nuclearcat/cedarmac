// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_wifi_types.h"

// The radio task refreshes this on channel changes and periodic PHY checks.
void rx_info_set_noise(int dbm);

// Decode only public fields. Never copy the private DMA words into
// application-visible structures. The radio task supplies the tuned channel.
void rx_info(wifi_pkt_rx_ctrl_t *info, const uint8_t *vector, uint8_t channel,
             uint8_t secondary, unsigned members);

typedef struct {
    uint16_t offsets[64];
    unsigned count;
    bool stripped;
} rx_layout_t;

// Check all record boundaries before exposing metadata to applications.
bool rx_layout(const uint8_t *bytes, size_t len, rx_layout_t *layout);
unsigned rx_wire_length(const uint8_t *word);
