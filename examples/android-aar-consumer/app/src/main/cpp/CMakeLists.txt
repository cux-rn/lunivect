cmake_minimum_required(VERSION 3.25)
project(lunivect_aar_consumer LANGUAGES C)

find_package(lunivect REQUIRED CONFIG)

add_library(lnv_consumer SHARED consumer.c)
target_compile_options(lnv_consumer PRIVATE -Wall -Wextra -Werror -std=c17)
target_link_options(lnv_consumer PRIVATE "-Wl,-z,max-page-size=16384")
target_link_libraries(lnv_consumer PRIVATE lunivect::lunivect log)
