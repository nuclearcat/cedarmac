idf_component_register(SRCS "app.c" "../../idf_behavior/main/esp_emu_rx.c"
                       PRIV_REQUIRES esp_wifi esp_netif esp_event lwip cedarmac_wpa cedarmac_hw)
idf_component_get_property(cedar_dir cedarmac COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE ${cedar_dir})
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=rx_unpack"
                      "-Wl,--wrap=idf_connected"
                      "-Wl,--wrap=idf_scan_tick" "-Wl,--wrap=udp_sendto_if")
