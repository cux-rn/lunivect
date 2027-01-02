# A program made with lnv_add_app and an installed SDK, for tools/checks/check_app.py (ADR-0024 section 5).
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)
project(LunivectAppSmoke LANGUAGES C CXX)

set(LNV_SMOKE_MODE "static" CACHE STRING "static or shared")
find_package(Lunivect CONFIG REQUIRED COMPONENTS Core)

# The name has everything in it that one of the files would have to write in another way.
lnv_add_app(app-smoke
    SOURCES main.c
    ID org.example.app-smoke
    NAME "\"Probe\" & <Söhne> \\ 图片 🎵"
    VERSION 1.20.3
    ICON icon.svg
    COPYRIGHT "2027 Müller & Söhne"
    DESCRIPTION "Shows what \"lnv_add_app\" makes & <nothing> else"
    DEVELOPER "Müller & Söhne"
    HOMEPAGE "https://example.org/?a=1&b=2"
    LICENSE "MIT OR Apache-2.0"
    CATEGORY Audio
    FILE_TYPES FLAC mp3 probe9)
if(LNV_SMOKE_MODE STREQUAL "shared")
    target_link_libraries(app-smoke PRIVATE Lunivect::Lunivect)
else()
    # A library that is made only after the program, in another folder; what it is linked with is in the program, too.
    target_link_libraries(app-smoke PRIVATE Lunivect::Core app_smoke_late)
    target_compile_definitions(app-smoke PRIVATE APP_SMOKE_LATE=1)
    add_subdirectory(late)
endif()
if(APPLE)
    target_link_libraries(app-smoke PRIVATE "-framework CoreFoundation")
endif()
