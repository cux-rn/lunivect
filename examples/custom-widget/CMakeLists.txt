# LogView and its test with an installed SDK of Lunivect. (In the repository of Lunivect, examples/CMakeLists.txt builds it.)
#   cmake -S examples/custom-widget -B build -DCMAKE_PREFIX_PATH=<where the SDK is>
#   cmake --build build
#   ctest --test-dir build --output-on-failure        writes pictures of the widget into build/
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)
project(custom-widget C CXX) # the program is C; CXX is for the C++ runtime that the static libraries need
find_package(Lunivect CONFIG REQUIRED)

add_executable(custom-widget log_view.c log_view_test.c ../widget-test-host/host.c)
target_compile_features(custom-widget PRIVATE c_std_17)
target_link_libraries(custom-widget PRIVATE Lunivect::Layout Lunivect::Image) # Layout: for view.lnvl. Without .lnvl: Lunivect::UI

enable_testing()
add_test(NAME custom-widget COMMAND custom-widget --res-dir "${CMAKE_CURRENT_SOURCE_DIR}")
