cmake_minimum_required(VERSION 3.22)

# Build as a separate project with Espressif's stock Wi-Fi component.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(CEDARMAC_PAIR_BLE)
    # Include Bluetooth before Kconfig evaluates the paired test defaults.
    set(COMPONENTS main bt)
else()
    idf_build_set_property(MINIMAL_BUILD ON)
endif()
project(cedar-test-peer)
