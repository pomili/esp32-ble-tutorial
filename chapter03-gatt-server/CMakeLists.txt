# ESP-IDF project CMakeLists.txt (top level)
#
# Minimum supported CMake version
cmake_minimum_required(VERSION 3.16)

# Include ESP-IDF build system
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Declare the project name
project(chapter03-gatt-server)
