# Installed as the prebuilt cedarmac component's CMakeLists.txt.
set(deps esp_coex esp_event esp_hw_support esp_netif esp_phy esp_pm esp_timer lwip mbedtls nvs_flash)
idf_component_register(INCLUDE_DIRS "include" REQUIRES ${deps} LDFRAGMENTS "linker.lf")
if(CMAKE_BUILD_EARLY_EXPANSION)
    return()
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/abi.cmake")
set(abi_file "${CMAKE_CURRENT_LIST_DIR}/cedarmac-abi.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${abi_file}")
file(STRINGS "${abi_file}" expected)
if(NOT "${expected}" STREQUAL "${cedar_abi}")
    foreach(entry IN LISTS expected)
        if(NOT entry IN_LIST cedar_abi)
            message(STATUS "CedarMAC archive requires ${entry}")
        endif()
    endforeach()
    message(FATAL_ERROR "CedarMAC archive configuration mismatch. Rebuild from source for this application.")
endif()

# The archive itself needs these dependencies after it on the link line.
add_prebuilt_library(cedarmac_prebuilt "libcedarmac.a" PRIV_REQUIRES ${deps})
target_link_libraries(${COMPONENT_LIB} INTERFACE cedarmac_prebuilt)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/integration.cmake")
