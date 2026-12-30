cmake_minimum_required(VERSION 3.22)

# Two-board ranging over plain ESP-NOW frames. See docs/ranging.md.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(cedar-ranging)
