cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(esp32-wifi-test)

if(CONFIG_CEDARMAC_IDF_API AND CONFIG_CEDARMAC_ARP_QUEUE_LEN GREATER 3)
    # Keep the SDK default in other builds. Only allocate packets on demand.
    idf_component_get_property(lwip_target lwip COMPONENT_LIB)
    target_compile_definitions(${lwip_target} PUBLIC ARP_QUEUE_LEN=${CONFIG_CEDARMAC_ARP_QUEUE_LEN})
endif()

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
                           "-DIDF_API=${CONFIG_CEDARMAC_IDF_API}"
                           -P "${verify_map}"
                   VERBATIM)
