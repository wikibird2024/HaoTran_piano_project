cmake_minimum_required(VERSION 3.16)

# Firmware version shown in DEVICE_INFO and checked by OTA.
set(PROJECT_VER "0.1.0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(piano64)
