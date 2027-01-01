cmake_minimum_required(VERSION 3.22)
project(permission C CXX)

find_package(lunivect REQUIRED CONFIG)

add_library(permission SHARED main.c)
set_target_properties(permission PROPERTIES C_STANDARD 17 LINKER_LANGUAGE CXX)
target_link_libraries(permission PRIVATE lunivect::lunivect lunivect::lunivect_android_entry android log m)
# Java looks for these two by name, and nothing in main.c calls them.
target_link_options(permission PRIVATE
    "-Wl,-u,GameActivity_onCreate"
    "-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode"
    "-Wl,-z,max-page-size=16384")
