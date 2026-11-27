idf_component_register(SRCS "rescue_hook.c"
                       INCLUDE_DIRS "include"
                       REQUIRES bootloader_support esp_rom soc log hal)
# Hooks are weak in the stock bootloader; force this object into the link.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u bootloader_hooks_include")
