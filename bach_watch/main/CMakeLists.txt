idf_component_register(
    SRCS "bach_watch.c"
    INCLUDE_DIRS "."
    REQUIRES bitbang bitbang_settings esp_http_server esp_driver_tsens
             esp_wifi esp_timer nvs_flash
)

# BACH_LED_LEVEL=0 idf.py build  keeps the LED dark (we test at night).
if(DEFINED ENV{BACH_LED_LEVEL})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LED_LEVEL=$ENV{BACH_LED_LEVEL})
endif()

# The DTLS role fix for current Chrome; see ../dtls_client_role.cmake.
include("${CMAKE_CURRENT_LIST_DIR}/../dtls_client_role.cmake")
