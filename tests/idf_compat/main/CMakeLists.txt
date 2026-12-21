if(CEDARMAC_POWER_REFERENCE)
    idf_component_register(SRCS "power.c" PRIV_REQUIRES esp_wifi esp_event esp_netif bt)
    return()
endif()

idf_component_register(SRCS "probe.c" PRIV_REQUIRES esp_wifi wpa_supplicant esp_event esp_netif lwip nvs_flash bt)

# GCC records external declarations and their original source headers.
# run.py fills the reference list after reading the compiler's declarations.
target_compile_options(${COMPONENT_LIB} PRIVATE -aux-info "${CMAKE_BINARY_DIR}/wifi.aux"
                                             -Wno-deprecated-declarations)
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_BINARY_DIR}")
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=wifi_api_references")
if(NOT EXISTS "${CMAKE_BINARY_DIR}/wifi_refs.inc")
    file(WRITE "${CMAKE_BINARY_DIR}/wifi_refs.inc" "")
endif()
