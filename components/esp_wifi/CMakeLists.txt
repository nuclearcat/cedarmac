# esp_phy includes esp_private/wifi.h for the MAC clock callback type.
# Provide only the SDK declarations. Never add the Espressif Wi-Fi libraries.
idf_component_register(INCLUDE_DIRS "include" "${IDF_PATH}/components/esp_wifi/include"
                                    "${IDF_PATH}/components/esp_wifi/include/local"
                                    "${IDF_PATH}/components/esp_wifi/wifi_apps/nan_app/include"
                       REQUIRES esp_event esp_netif esp_phy)
