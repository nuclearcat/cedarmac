# The two crypto adapters are SDK sources. Build them against their own
# headers, separately from the pinned hostap release used for SAE and RSN.
if(CONFIG_CEDARMAC_MONITOR OR CONFIG_CEDARMAC_NOW_ONLY)
    idf_component_register()
    return()
endif()
idf_component_register(SRCS "hostap_mbedtls.c" PRIV_REQUIRES mbedtls esp_timer esp_wifi)
set(port "${IDF_PATH}/components/wpa_supplicant")
set(crypto "${port}/esp_supplicant/src/crypto")
set(adapters "${crypto}/crypto_mbedtls-bignum.c" "${crypto}/crypto_mbedtls-ec.c")
target_sources(${COMPONENT_LIB} PRIVATE ${adapters})
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${port}/include" "${port}/port/include" "${port}/esp_supplicant/include"
    "${port}/src" "${port}/src/utils" "${port}/src/common" "${port}/src/crypto"
    "${port}/esp_supplicant/src")
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    __ets__ ESP_SUPPLICANT ESPRESSIF_USE CONFIG_ECC CONFIG_CRYPTO_MBEDTLS
    CONFIG_WPA3_SAE CONFIG_SHA256)
set_source_files_properties(${adapters} PROPERTIES COMPILE_DEFINITIONS
    "crypto_ec_get_a=cedar_ec_new_a;crypto_bignum_exptmod=cedar_ec_exp")
