// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"
#include <stdint.h>

// Called only by the Wi-Fi worker. The Bluetooth controller owns its
// own references to the scheduler and may start or stop independently.
esp_err_t idf_coex_init(void);
void idf_coex_deinit(void);
esp_err_t idf_coex_start(void);
void idf_coex_stop(void);
void idf_coex_idle(void);
void idf_coex_scan(uint8_t channel);
void idf_coex_join(uint8_t channel);
void idf_coex_connected(uint8_t channel, uint8_t second, uint16_t interval_tu, uint16_t listen,
                        int64_t now);
void idf_coex_beacon(int64_t now);
// While the PHY is on, service due requests and keep the earlier wake deadline.
int64_t idf_coex_wait(int64_t now, int64_t edge);
void idf_coex_wake(void);
void idf_coex_tx(void);
