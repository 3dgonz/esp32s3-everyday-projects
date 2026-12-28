cmake_minimum_required(VERSION 3.16)

# bitBang's required settings first (copied from the component), then ours.
# Wi-Fi details go in sdkconfig.defaults.local, which git ignores.
set(SDKCONFIG_DEFAULTS "sdkconfig.bitbang" "sdkconfig.defaults")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdkconfig.defaults.local")
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.defaults.local")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(bach_watch)
