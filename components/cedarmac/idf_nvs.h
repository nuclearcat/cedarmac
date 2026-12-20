// SPDX-License-Identifier: MIT
#pragma once

#include "idf_driver.h"

// The Wi-Fi worker serializes all reads and writes. No NVS handle or
// second copy of a saved profile is kept between commands.
#ifdef CONFIG_CEDARMAC_NVS
esp_err_t idf_nvs_load(void);
esp_err_t idf_nvs_erase(void);
esp_err_t idf_nvs_write(const idf_command_t *cmd);
#else
static inline esp_err_t idf_nvs_write(const idf_command_t *cmd)
{
    (void)cmd;
    return ESP_OK;
}
#endif
