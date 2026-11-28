cmake_minimum_required(VERSION 3.16)

# components/          -> app components (rescue API, board LCD/LED)
# bootloader_components/rescue_hook -> custom 2nd-stage bootloader hook (auto-picked up by IDF)

# Release version (tools/release.py reads it; shown by the console 'status' and at start-up).
set(PROJECT_VER "1.1.2")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(btbridge)
