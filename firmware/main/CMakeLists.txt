idf_component_register(SRCS "main.c" "usb_hid.c" "bt_hid.c" "hid_parse.c" "lat.c" "ui.c" "crashlog.c" "ota.c"
                       PRIV_REQUIRES rescue board esp_driver_gpio esp_timer esp_system bt esp_hid nvs_flash esp_app_format spi_flash app_update mbedtls)

# crashlog.c records panics before the normal handler runs
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")

# Test the crash-loop safety net:  tools\idf.ps1 -B build_crashtest -DBTBRIDGE_CRASH_TEST=1 build
if(BTBRIDGE_CRASH_TEST)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE BTBRIDGE_CRASH_TEST=1)
endif()
