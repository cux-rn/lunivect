# SPDX-License-Identifier: MIT
add_library(app_smoke_late STATIC late.c)
set_target_properties(app_smoke_late PROPERTIES C_STANDARD 17)
target_link_libraries(app_smoke_late PRIVATE Lunivect::Image)
