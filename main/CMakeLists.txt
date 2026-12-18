idf_component_register(SRCS "main.c" "cedarmac.c" "esp32_radio.c" "dot11.c" "join.c"
                            "station.c" "ht.c" "tx_control.c" "tx_dma.c" "rx_window.c" "rx_dma.c"
                       PRIV_REQUIRES cedarmac_hw cedarmac_wpa esp_event esp_netif esp_phy
                                     esp_timer esp_wifi lwip nvs_flash)

if(CONFIG_CEDARMAC_BENCHMARK)
    target_sources(${COMPONENT_LIB} PRIVATE "benchmark.c")
endif()

if(CONFIG_CEDARMAC_MODEM_SLEEP)
    target_sources(${COMPONENT_LIB} PRIVATE "power_save.c")
endif()

if(NOT CONFIG_IDF_TARGET_ESP32)
    message(FATAL_ERROR "CedarMAC requires the original ESP32. Run idf.py set-target esp32.")
endif()

if(CONFIG_APP_NO_BLOBS)
    message(FATAL_ERROR "The ESP32 radio still requires libphy.a and librtc.a. Disable APP_NO_BLOBS.")
endif()
if(NOT CONFIG_LWIP_IPV4)
    message(FATAL_ERROR "The CedarMAC DHCP test needs IPv4 support in lwIP.")
endif()

# Detect a newly created or removed local profile on the next incremental build.
file(GLOB profile CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../wifi.local.h")
if(profile)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CEDARMAC_PRIVATE_PROFILE)
    message(STATUS "CedarMAC using a private Personal network profile")
else()
    message(STATUS "CedarMAC using the open network from menuconfig")
endif()
