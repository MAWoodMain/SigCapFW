cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
file(STRINGS "main/sigcap_board.h" version_line REGEX "^#define SIGCAP_FW_VERSION ")
string(REGEX MATCH "[0-9]+[.][0-9]+[.][0-9]+" PROJECT_VER "${version_line}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/main/sigcap_board.h")
project(sigcap)

# Existing sdkconfig files can override sdkconfig.defaults after an upgrade.
idf_build_get_property(sigcap_sdkconfig SDKCONFIG_CMAKE)
include("${sigcap_sdkconfig}")
if(NOT DEFINED CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE OR CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE LESS 8192)
    message(FATAL_ERROR
        "Wi-Fi reconnect requires a larger sys_evt stack. Set "
        "CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE to at least 8192 in sdkconfig and reconfigure.")
endif()

if(NOT CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
    message(FATAL_ERROR "Enable CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE and rebuild the bootloader for OTA.")
endif()
