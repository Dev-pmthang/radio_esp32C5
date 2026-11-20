# ESP32-C5 CYBER WEB RADIO - top-level project file
# Requires ESP-IDF v5.5 or newer (ESP32-C5 production silicon is not supported by v5.3).
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Shown on the dashboard firmware card and embedded in the OTA image header.
set(PROJECT_VER "1.1.0")
project(esp32c5_cyber_radio)
