// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"

typedef struct {
    bool enable;
    wifi_vendor_ie_type_t type;
    wifi_vendor_ie_id_t index;
    const void *data;
} idf_vendor_request_t;

typedef struct {
    esp_vendor_ie_cb_t callback;
    void *context;
} idf_vendor_hook_t;

// Only the Wi-Fi task owns the slots and invokes the receive callback.
esp_err_t idf_vendor_set(const idf_vendor_request_t *request);
void idf_vendor_watch(const idf_vendor_hook_t *hook);
void idf_vendor_clear(void);

// TX includes space for the FCS. RX excludes the FCS and DMA padding.
size_t idf_vendor_append(uint8_t *frame, size_t length, size_t capacity);
void idf_vendor_receive(const uint8_t *frame, size_t length, unsigned interfaces, int rssi);
