cmake_minimum_required(VERSION 3.25)
project(lunivect_aar_consumer LANGUAGES C CXX)

find_package(lunivect REQUIRED CONFIG)

add_library(lnv_consumer SHARED consumer.c)
set_target_properties(lnv_consumer PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    LINKER_LANGUAGE CXX)
target_compile_options(lnv_consumer PRIVATE -Wall -Wextra -Werror)
target_link_options(lnv_consumer PRIVATE
    "-Wl,-z,max-page-size=16384"
    "-Wl,-u,GameActivity_onCreate"
    "-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode")
target_link_libraries(lnv_consumer PRIVATE
    lunivect::lunivect
    lunivect::lunivect_android_entry
    android
    log
    m)
