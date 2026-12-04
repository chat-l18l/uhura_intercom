cmake_minimum_required(VERSION 3.25)

# Multi-board UHURA ESP32 Firmware (leaves host root CMakeLists.txt untouched)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(uhura_esp32)
