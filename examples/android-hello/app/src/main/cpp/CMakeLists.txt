cmake_minimum_required(VERSION 3.22)
project(lnv_android_hello C CXX)

set(LNV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../..")
add_subdirectory("${LNV_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/lunivect")

add_library(lnv_android_hello SHARED main.c ime_probe.c)
target_link_libraries(lnv_android_hello PRIVATE
    Lunivect::App
    Lunivect::UI
    Lunivect::Text
    Lunivect::Render2D
    Lunivect::AndroidEntry
    lnv_agdk
    android
    log
    m)
# Ensure GameActivity entry symbols are retained and exported by the app's native library.
target_link_options(lnv_android_hello PRIVATE
    "-Wl,-u,GameActivity_onCreate"
    "-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode"
    "-Wl,-u,JNI_OnLoad"
    "-Wl,-z,max-page-size=16384")
set_target_properties(lnv_android_hello PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
target_compile_options(lnv_android_hello PRIVATE -Wall -Wextra -Werror)
