idf_component_register(SRCS "rescue.c"
                       INCLUDE_DIRS "include" "../../bootloader_components/rescue_hook/include"
                       PRIV_REQUIRES bootloader_support esp_timer esp_system esp_rom log)
