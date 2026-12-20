// SPDX-License-Identifier: MIT
// Keep esp_wifi.h linkable for shared application code. The receive
// services and their callback storage are absent in a station-only build.
#include "esp_wifi.h"

esp_err_t esp_wifi_set_promiscuous_rx_cb(wifi_promiscuous_cb_t cb)
{
    (void)cb;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_set_promiscuous(bool enabled)
{
    (void)enabled;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_get_promiscuous(bool *enabled)
{
    (void)enabled;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_set_promiscuous_filter(const wifi_promiscuous_filter_t *filter)
{
    (void)filter;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_get_promiscuous_filter(wifi_promiscuous_filter_t *filter)
{
    (void)filter;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_set_promiscuous_ctrl_filter(const wifi_promiscuous_filter_t *filter)
{
    (void)filter;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_get_promiscuous_ctrl_filter(wifi_promiscuous_filter_t *filter)
{
    (void)filter;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_set_csi_rx_cb(wifi_csi_cb_t cb, void *ctx)
{
    (void)cb;
    (void)ctx;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_set_csi_config(const wifi_csi_config_t *config)
{
    (void)config;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_get_csi_config(wifi_csi_config_t *config)
{
    (void)config;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_wifi_set_csi(bool enabled)
{
    (void)enabled;
    return ESP_ERR_NOT_SUPPORTED;
}
