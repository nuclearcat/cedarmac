idf_component_register(SRCS "app.c" PRIV_REQUIRES esp_wifi esp_event esp_netif nvs_flash)

# Only the emulator runner adds the test partition to its private flash image.
nvs_create_partition_image(nvs "../station.csv")
partition_table_get_partition_info(offset "--partition-name nvs" "offset")
file(WRITE "${CMAKE_BINARY_DIR}/nvs_offset" "${offset}")
