if(CEDARMAC_PEER_RADIO_TEST)
    set(peer "../../radio_api.c")
elseif(CEDARMAC_PEER_WIFI_TEST)
    set(peer "../../wifi_pair.c" "ht_burst.c" "../../../main/station_sleep.c")
    idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=set_rx_sense" APPEND)
else()
    set(peer "peer.c" "endpoint.c")
endif()
idf_component_register(SRCS ${peer}
                       PRIV_REQUIRES esp_wifi esp_event esp_netif esp_pm esp_driver_i2c esp_driver_gpio
                                     esp_timer lwip wpa_supplicant)
if(CONFIG_CEDARMAC_PEER_STICKC_QUIET)
    target_sources(${COMPONENT_LIB} PRIVATE "../../../main/m5stickc.c")
endif()
