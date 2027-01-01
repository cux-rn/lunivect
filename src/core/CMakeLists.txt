# Lunivect::Core
# SPDX-License-Identifier: MIT

set(LNV_CORE_SOURCES
    base.c
    alloc.c
    memory.c
    containers.c
    text.c
    text_natural.c
    file_path.c
    os_path.c
    files.c
    files_copy.c
    files_ops.c
    files_tree.c
    files_save.c
    math.c
    shape_params.c
    color_ops.c
    path.c
    path_ops.c
    log.c
    thread.c
    job.c
    time.c
    date.c
    fs.c
    pak.c
    json_read.c
    json_write.c
    native.c
    event.c
    context.c
    undo.c
    settings.c
    url.c
    mime.c
    transfer.c
    android_java.c)
list(TRANSFORM LNV_CORE_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_CORE_SOURCES ${LNV_CORE_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# Settings of the Core sources, for the static module library and for liblunivect.
function(lnv_core_setup target)
    target_include_directories(${target} PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    # Strict -std=c17 hides POSIX/GNU declarations (clock_gettime, nanosleep, posix_memalign,
    # pthread_setname_np). The feature macro must be set before the first system header, so it is
    # defined for the whole target rather than in src/core/os.h.
    if(CMAKE_SYSTEM_NAME MATCHES "Linux|Android")
        target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    elseif(APPLE)
        target_compile_definitions(${target} PRIVATE _DARWIN_C_SOURCE)
    endif()
    if(NOT WIN32)
        set(THREADS_PREFER_PTHREAD_FLAG ON)
        find_package(Threads REQUIRED)
        target_link_libraries(${target} PUBLIC Threads::Threads PRIVATE m)
    endif()
    if(ANDROID)
        target_link_libraries(${target} PRIVATE log)
    endif()
endfunction()

add_library(lunivect_core STATIC ${LNV_CORE_SOURCES})
add_library(Lunivect::Core ALIAS lunivect_core)
set_target_properties(lunivect_core PROPERTIES EXPORT_NAME Core OUTPUT_NAME lunivect_core)
lnv_core_setup(lunivect_core)
lnv_apply_defaults(lunivect_core)

install(TARGETS lunivect_core EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
