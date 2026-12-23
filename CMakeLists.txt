cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sigcap)

# Existing sdkconfig files can override sdkconfig.defaults after an upgrade.
idf_build_get_property(sigcap_sdkconfig SDKCONFIG_CMAKE)
include("${sigcap_sdkconfig}")
if(NOT DEFINED CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE OR CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE LESS 8192)
    message(FATAL_ERROR
        "Wi-Fi reconnect requires a larger sys_evt stack. Set "
        "CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE to at least 8192 in sdkconfig and reconfigure.")
endif()
