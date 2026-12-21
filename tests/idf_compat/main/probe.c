// SPDX-License-Identifier: MIT
// Link only. Retain the requested functions without calling them.
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_wifi_ap_get_sta_list.h"
#include "esp_wifi_netif.h"
#include "esp_now.h"
#include "esp_smartconfig.h"
#include "smartconfig_ack.h"
#include "esp_rrm.h"
#include "esp_wnm.h"
#include "esp_mbo.h"
#include "esp_supplicant_utils.h"
#include "esp_wpa.h"
#include "esp_wps.h"
#include "esp_dpp.h"
#include "esp_eap_client.h"
#include "esp_nan.h"
#include "esp_mesh.h"
#include "esp_wifi_he.h"

const void *const wifi_api_references[] = {
#include "wifi_refs.inc"
    NULL
};

void app_main(void)
{
}
