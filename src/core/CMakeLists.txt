# Lunivect::Core
# SPDX-License-Identifier: MIT

set(LNV_CORE_SOURCES
    base.c
    alloc.c
    memory.c
    containers.c
    text.c
    math.c
    log.c
    thread.c
    job.c
    time.c
    fs.c
    native.c
    context.c)

if(LNV_BUILD_SHARED)
    add_library(lunivect_core SHARED ${LNV_CORE_SOURCES})
    target_compile_definitions(lunivect_core PUBLIC LNV_SHARED PRIVATE LNV_BUILDING_LIBRARY)
else()
    add_library(lunivect_core STATIC ${LNV_CORE_SOURCES})
endif()
add_library(Lunivect::Core ALIAS lunivect_core)
set_target_properties(lunivect_core PROPERTIES EXPORT_NAME Core OUTPUT_NAME lunivect_core)

target_include_directories(lunivect_core PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

lnv_apply_defaults(lunivect_core)

# Strict -std=c17 hides POSIX/GNU declarations (clock_gettime, nanosleep, posix_memalign,
# pthread_setname_np). The feature macro must be set before the first system header, so it is
# defined for the whole target rather than in src/core/os.h.
if(CMAKE_SYSTEM_NAME MATCHES "Linux|Android")
    target_compile_definitions(lunivect_core PRIVATE _GNU_SOURCE)
endif()

if(NOT WIN32)
    set(THREADS_PREFER_PTHREAD_FLAG ON)
    find_package(Threads REQUIRED)
    target_link_libraries(lunivect_core PUBLIC Threads::Threads)
    target_link_libraries(lunivect_core PRIVATE m)
endif()

install(TARGETS lunivect_core EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
