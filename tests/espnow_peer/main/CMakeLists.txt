idf_component_register(SRCS "peer.c" "endpoint.c"
                       PRIV_REQUIRES esp_wifi esp_event esp_netif esp_driver_i2c esp_driver_gpio)
if(CONFIG_CEDARMAC_PEER_STICKC_QUIET)
    target_sources(${COMPONENT_LIB} PRIVATE "../../../main/m5stickc.c")
    target_include_directories(${COMPONENT_LIB} PRIVATE "../../../main")
endif()
