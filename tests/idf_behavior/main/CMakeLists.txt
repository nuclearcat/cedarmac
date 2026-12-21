idf_component_register(SRCS "app.c" PRIV_REQUIRES esp_wifi esp_netif esp_event lwip nvs_flash)

if(CONFIG_CEDARMAC_IDF_API)
    idf_component_get_property(cedar_dir cedarmac COMPONENT_DIR)
    target_include_directories(${COMPONENT_LIB} PRIVATE ${cedar_dir})
    target_sources(${COMPONENT_LIB} PRIVATE esp_emu_rx.c)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=rx_unpack")
endif()
