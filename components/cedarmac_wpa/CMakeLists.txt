set(deps cedarmac_hw esp_timer esp_hw_support lwip)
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
list(TRANSFORM sources PREPEND "${upstream}/")
idf_component_register(SRCS "personal.c" "protect.c" "ccmp.c" "port.c" ${sources}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "${upstream}" "${upstream}/utils"
                       PRIV_REQUIRES ${deps})
target_compile_options(${COMPONENT_LIB} PRIVATE "-std=gnu17"
                       "-include" "${CMAKE_CURRENT_LIST_DIR}/config.h" "-fno-strict-aliasing")
# Disabling debug output leaves a parsed flags byte unused in upstream wpa.c.
set_source_files_properties("${upstream}/rsn_supp/wpa.c" PROPERTIES
                            COMPILE_OPTIONS "-Wno-unused-but-set-variable")
