// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_http_server.h"

void update_boot(void);
uint32_t update_seconds_left(void);
bool update_busy(void);
esp_err_t update_confirm(void);
void update_restart(bool reconnect);
esp_err_t update_upload(httpd_req_t *req);

