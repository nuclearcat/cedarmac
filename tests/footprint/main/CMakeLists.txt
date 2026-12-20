idf_component_register(SRCS "footprint.c"
                       PRIV_REQUIRES esp_wifi esp_event esp_netif esp_timer esp_driver_i2c
                                     esp_driver_gpio lwip)
if(CONFIG_CEDARMAC_FOOTPRINT_STICKC_QUIET)
    target_sources(${COMPONENT_LIB} PRIVATE "../../../main/m5stickc.c")
endif()
if(CONFIG_CEDARMAC_FOOTPRINT_AP AND CONFIG_CEDARMAC_IDF_API)
    message(FATAL_ERROR "Build the reference AP with the stock ESP-IDF Wi-Fi driver.")
endif()
