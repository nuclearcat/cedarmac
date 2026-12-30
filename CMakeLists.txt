cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(CEDARMAC_PAIR_BLE AND CEDARMAC_PAIR_CLASSIC)
    message(FATAL_ERROR "Select one Bluetooth test stack per paired build")
endif()
if(CEDARMAC_PAIR_BLE OR CEDARMAC_PAIR_CLASSIC)
    # Include Bluetooth before Kconfig evaluates the paired test defaults.
    set(COMPONENTS main bt)
else()
    idf_build_set_property(MINIMAL_BUILD ON)
endif()
project(esp32-wifi-test)

idf_build_get_property(firmware EXECUTABLE)
set(verify_map "${CMAKE_CURRENT_LIST_DIR}/cmake/verify_wifi.cmake")
set_property(TARGET ${firmware} APPEND PROPERTY LINK_DEPENDS "${verify_map}")
add_custom_command(TARGET ${firmware} POST_BUILD
                   COMMAND "${CMAKE_COMMAND}" "-DMAP=${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.map"
                           "-DSOFTAP=${CONFIG_CEDARMAC_SOFTAP}"
                           "-DAPSTA=${CONFIG_CEDARMAC_APSTA}"
                           "-DMONITOR=${CONFIG_CEDARMAC_MONITOR}"
                           "-DNOW_ONLY=${CONFIG_CEDARMAC_NOW_ONLY}"
                           "-DESPNOW=${CONFIG_CEDARMAC_ESPNOW}"
                           "-DCSI=${CONFIG_CEDARMAC_CSI}"
                           "-DROM_CSI_FILTER=${CONFIG_IDF_TARGET_ESP32S2}"
                           "-DIDF_API=${CONFIG_CEDARMAC_IDF_API}"
                           "-DSTA_ONLY=${CONFIG_CEDARMAC_STA_ONLY}"
                           "-DNO_FT=${CONFIG_CEDARMAC_STA_NO_FT}"
                           "-DNO_SAE=${CONFIG_CEDARMAC_STA_NO_SAE}"
                           "-DOWE_STA=${CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA}"
                           "-DOWE_AP=${CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP}"
                           "-DIBSS=${CONFIG_CEDARMAC_IBSS}"
                           -P "${verify_map}"
                   VERBATIM)
