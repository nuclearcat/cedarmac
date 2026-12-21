cmake_minimum_required(VERSION 3.22)

# Build as a separate project with Espressif's stock Wi-Fi component.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(CEDARMAC_PAIR_BLE AND CEDARMAC_PAIR_CLASSIC)
    message(FATAL_ERROR "Select one Bluetooth test stack per paired build")
endif()
if(CEDARMAC_PAIR_BLE OR CEDARMAC_PAIR_CLASSIC)
    # Include Bluetooth before Kconfig evaluates the paired test defaults.
    set(COMPONENTS main bt)
else()
    idf_build_set_property(MINIMAL_BUILD ON)
endif()
project(cedar-test-peer)

if(CEDARMAC_PEER_WIFI_TEST AND CONFIG_CEDARMAC_PEER_ARP_QUEUE_LEN GREATER 3)
    idf_component_get_property(lwip_target lwip COMPONENT_LIB)
    target_compile_definitions(${lwip_target} PUBLIC ARP_QUEUE_LEN=${CONFIG_CEDARMAC_PEER_ARP_QUEUE_LEN})
endif()
