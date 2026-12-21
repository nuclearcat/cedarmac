// SPDX-License-Identifier: MIT
#pragma once

#include "idf_driver.h"
#include "esp_smartconfig.h"

// All session state and channel changes belong to the radio task.
esp_err_t sc_command(const idf_command_t *cmd);
esp_err_t sc_stop(void);
bool sc_listening(void);
unsigned sc_wait(int64_t now);
void sc_tick(int64_t now, const uint8_t *connected_ap);
void sc_receive(const uint8_t *bytes, size_t len, uint8_t channel);
bool sc_post(smartconfig_event_t event, const void *data, size_t size, bool log);

#ifdef CONFIG_CEDARMAC_AIRKISS
// Radio task only. The station still delivers each datagram to lwIP.
bool sc_airkiss_pending(void);
void idf_radio_airkiss_listen(bool enable);
void sc_airkiss_reply_to(const uint8_t *ethernet, size_t size, const uint8_t ap[6]);
#endif
