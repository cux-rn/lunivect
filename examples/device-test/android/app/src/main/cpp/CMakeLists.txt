# The library of the program is a target of examples/CMakeLists.txt, so that every build for Android compiles and links it.
cmake_minimum_required(VERSION 3.22)
project(lnv_device_test_app C CXX)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../.." "${CMAKE_CURRENT_BINARY_DIR}/lunivect")
