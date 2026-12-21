idf_component_register(SRCS "main.c" "relay.c" "profile.c"
                       PRIV_REQUIRES esp_event esp_netif esp_timer esp_wifi lwip esp_driver_i2c esp_driver_gpio)
file(GLOB local_profile CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../relay.local.h")
if(local_profile)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RELAY_SAVED_PROFILE)
endif()
if(CONFIG_RELAY_STICKC_QUIET)
    target_sources(${COMPONENT_LIB} PRIVATE "../../../main/m5stickc.c")
endif()
