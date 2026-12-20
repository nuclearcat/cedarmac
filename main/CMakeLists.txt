if(CONFIG_CEDARMAC_IDF_API)
    # An application can supply app_main without modifying the driver.
    if(CEDARMAC_IDF_APP)
        list(APPEND role "${CEDARMAC_IDF_APP}")
    elseif(CONFIG_CEDARMAC_IBSS_EXAMPLE)
        list(APPEND role "ibss_example.c")
    else()
        list(APPEND role "idf_example.c")
    endif()
else()
    list(APPEND role "main.c")
    if(CONFIG_CEDARMAC_NOW_ONLY)
        list(APPEND role "../tests/espnow_peer/main/endpoint.c")
        if(CONFIG_CEDARMAC_CSI)
            list(APPEND role "../tests/csi_check.c")
        endif()
    endif()
endif()
idf_component_register(SRCS ${role}
                       PRIV_REQUIRES cedarmac_hw cedarmac_wpa esp_event esp_netif esp_phy esp_pm
                                     esp_timer esp_wifi lwip nvs_flash esp_driver_i2c esp_driver_gpio)

if(CONFIG_CEDARMAC_IDF_API)
    if("${CMAKE_CURRENT_LIST_DIR}/../tests/wifi_pair.c" IN_LIST CEDARMAC_IDF_APP
       OR "${PROJECT_DIR}/tests/wifi_pair.c" IN_LIST CEDARMAC_IDF_APP)
        target_sources(${COMPONENT_LIB} PRIVATE "station_sleep.c")
        # Observe PHY and authenticator calls only in the paired hardware test.
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=set_rx_sense" APPEND)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=ap_auth_prepare" APPEND)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=sta_request" APPEND)
        if(CONFIG_CEDARMAC_STA_WMM)
            idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=sta_encapsulate" APPEND)
        endif()
        if(CONFIG_CEDARMAC_SCAN_CONNECT)
            idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=sta_probe" APPEND)
        endif()
    endif()
endif()

if(CONFIG_CEDARMAC_STICKC_QUIET)
    target_sources(${COMPONENT_LIB} PRIVATE "m5stickc.c")
endif()

if(CEDARMAC_NOW_CHECKS)
    if(NOT CONFIG_CEDARMAC_NOW_ONLY OR NOT CONFIG_CEDARMAC_ESPNOW_RECOVERY
       OR NOT CONFIG_CEDARMAC_ESPNOW_STATS OR NOT CONFIG_CEDARMAC_ESPNOW_TX_POLICY
       OR CONFIG_CEDARMAC_ESPNOW_MAX_PEERS LESS 33)
        message(FATAL_ERROR "For ESP-NOW checks, add tests/espnow-checks.defaults to SDKCONFIG_DEFAULTS.")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CEDARMAC_NOW_CHECKS)
    target_sources(${COMPONENT_LIB} PRIVATE "../tests/now_checks.c")
endif()

if(CONFIG_CEDARMAC_BENCHMARK)
    target_sources(${COMPONENT_LIB} PRIVATE "benchmark.c")
endif()
