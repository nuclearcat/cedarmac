// SPDX-License-Identifier: MIT
#pragma once

#include "esp_now.h"

esp_err_t test_csi_mode(unsigned mode);
unsigned test_csi_result(const esp_now_recv_info_t *rx);
