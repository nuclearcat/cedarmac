set(deps cedarmac_hw cedarmac_ecc esp_timer esp_hw_support lwip)
if(CONFIG_CEDARMAC_MONITOR)
    idf_component_register()
    return()
endif()
if(CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_register(PRIV_REQUIRES ${deps})
    return()
endif()

idf_build_get_property(python PYTHON)
set(prepare "${CMAKE_CURRENT_LIST_DIR}/../../tools/prepare_wpa.py")
execute_process(COMMAND "${python}" "${prepare}" OUTPUT_VARIABLE upstream
                OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${prepare}"
             "${CMAKE_CURRENT_LIST_DIR}/sources.txt")
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/sources.txt" sources)
if(CONFIG_CEDARMAC_NOW_ONLY)
    list(FILTER sources INCLUDE REGEX "^(crypto/aes-(internal.*|unwrap)|utils/common)\\.c$")
elseif(CONFIG_CEDARMAC_SOFTAP)
    list(FILTER sources EXCLUDE REGEX "^rsn_supp/")
else()
    set(role personal.c protect.c)
    if(CONFIG_CEDARMAC_STA_NO_FT)
        list(REMOVE_ITEM sources rsn_supp/wpa_ft.c)
    endif()
endif()
if(CONFIG_CEDARMAC_ESPNOW)
    list(APPEND role now_key.c)
    list(APPEND sources crypto/aes-wrap.c crypto/aes-encblock.c)
endif()
if(CONFIG_CEDARMAC_SMARTCONFIG)
    list(APPEND role esptouch_key.c)
    list(APPEND sources crypto/aes-cbc.c)
endif()
if(CONFIG_ESP_WIFI_SOFTAP_SUPPORT)
    set(authenticator ap/wpa_auth.c ap/wpa_auth_ie.c ap/wpa_auth_ft.c ap/pmksa_cache_auth.c
                      crypto/aes-wrap.c crypto/aes-siv.c crypto/aes-ctr.c)
    list(APPEND sources ${authenticator})
    list(APPEND role ap_auth.c)
endif()
if(CONFIG_CEDARMAC_IDF_API)
    list(APPEND role profile_key.c scan_auth.c)
    list(APPEND sources crypto/sha1-pbkdf2.c)
endif()
if(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP)
    list(APPEND sources ap/ieee802_11.c)
    list(APPEND role ap_owe.c)
endif()
if(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA OR CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP)
    # Hostap's shared OWE code handles groups 19, 20 and 21. The
    # CedarMAC roles support only group 19.
    list(APPEND sources crypto/sha384.c crypto/sha384-internal.c crypto/sha384-kdf.c
                        crypto/sha384-prf.c crypto/sha512.c crypto/sha512-internal.c
                        crypto/sha512-kdf.c crypto/sha512-prf.c)
endif()
if(CONFIG_CEDARMAC_STA_NO_SAE)
    list(REMOVE_ITEM sources common/sae.c common/dragonfly.c)
endif()
list(REMOVE_DUPLICATES sources)
list(TRANSFORM sources PREPEND "${upstream}/")
if(NOT CONFIG_CEDARMAC_NOW_ONLY)
    list(APPEND role ccmp.c pmf.c)
    if(NOT CONFIG_CEDARMAC_STA_NO_SAE)
        list(APPEND role sae_exchange.c)
    endif()
endif()
idf_component_register(SRCS ${role} "port.c" ${sources}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "${upstream}" "${upstream}/utils"
                       PRIV_REQUIRES ${deps})
target_compile_options(${COMPONENT_LIB} PRIVATE "-std=gnu17"
                       "-include" "${CMAKE_CURRENT_LIST_DIR}/config.h" "-fno-strict-aliasing")
if(CONFIG_ESP_WIFI_SOFTAP_SUPPORT)
    list(TRANSFORM authenticator PREPEND "${upstream}/")
    set_source_files_properties(ap_auth.c ${authenticator} PROPERTIES
                                COMPILE_DEFINITIONS "HOSTAPD;CONFIG_NO_RADIUS")
    if(CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP)
        # Link only the OWE association path and its helpers from the
        # upstream MLME. Both units must see identical hostapd types.
        set_source_files_properties(ap_owe.c "${upstream}/ap/ieee802_11.c" PROPERTIES
                                    COMPILE_DEFINITIONS "HOSTAPD;CONFIG_NO_RADIUS;NEED_AP_MLME")
        set_source_files_properties("${upstream}/ap/ieee802_11.c" PROPERTIES
                                    COMPILE_OPTIONS "-Wno-format;-Wno-unused-but-set-variable")
    endif()
    # The upstream logger and unused MIB dump format u32 with %u. Xtensa
    # uses unsigned long for uint32_t. Both types are 32 bits here.
    set_source_files_properties("${upstream}/ap/wpa_auth.c" PROPERTIES
                                COMPILE_OPTIONS "-Wno-format")
endif()
# These upstream files keep local values solely for disabled debug messages.
set_source_files_properties("${upstream}/rsn_supp/wpa.c" "${upstream}/ap/wpa_auth_ft.c" PROPERTIES
                            COMPILE_OPTIONS "-Wno-unused-but-set-variable")
