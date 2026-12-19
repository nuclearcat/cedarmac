# Keep the SDK declarations and the CedarMAC initializer together. Any
# component requiring esp_wifi gets the driver, including in minimal builds.
idf_component_register(INCLUDE_DIRS "include" "${IDF_PATH}/components/esp_wifi/include"
                                    "${IDF_PATH}/components/esp_wifi/include/local"
                                    "${IDF_PATH}/components/esp_wifi/wifi_apps/nan_app/include"
                       REQUIRES esp_event esp_netif esp_phy wpa_supplicant cedarmac)
