cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/vendor/esp_video" "${CMAKE_CURRENT_LIST_DIR}/vendor/usb_device_uvc")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(poe_robot_camera VERSION 0.1.0)
