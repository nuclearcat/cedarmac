cmake_minimum_required(VERSION 3.22)

# Build as a separate project with Espressif's stock Wi-Fi component.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(cedar-test-peer)
