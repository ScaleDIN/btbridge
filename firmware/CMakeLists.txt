cmake_minimum_required(VERSION 3.16)

# components/          -> app components (rescue API, board LCD/LED)
# bootloader_components/rescue_hook -> custom 2nd-stage bootloader hook (auto-picked up by IDF)

# Release version (tools/release.py reads it; shown by the console 'status' and at start-up).
set(PROJECT_VER "1.1.4")

# IDF finds components only when CMake runs; without this, adding or removing a folder under components/
# (e.g. the patched esp_hid copy) kept compiling the old one until a manual reconfigure. A folder's time
# stamp changes when an entry is added or removed, so the build now re-runs CMake by itself.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${CMAKE_CURRENT_LIST_DIR}/components" "${CMAKE_CURRENT_LIST_DIR}/bootloader_components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(btbridge)
