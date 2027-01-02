idf_component_register(SRCS "../../main/main.c" "../../main/relay.c" "../../main/profile.c"
                            "admin.c" "update.c"
                       PRIV_INCLUDE_DIRS "." "../../main"
                       PRIV_REQUIRES esp_event esp_netif esp_timer esp_wifi lwip esp_driver_i2c
                                     esp_driver_gpio esp_http_server esp_https_server nvs_flash
                                     app_update bootloader_support esp_app_format mbedtls
                       EMBED_FILES "dashboard.html")
target_compile_definitions(${COMPONENT_LIB} PRIVATE RELAY_MANAGED=1)
if(CONFIG_RELAY_STICKC_QUIET)
    target_sources(${COMPONENT_LIB} PRIVATE "../../../../main/m5stickc.c")
endif()
