# Lunivect - shared compiler settings.
# SPDX-License-Identifier: MIT

# lnv_configure_reproducible_build(): deterministic path mapping and archive/linker timestamps
# across all targets, including vendored third_party/ (T4S-SDK-01, ADR-0018 §4.3).
# Source path mapping (/pathmap, -ffile-prefix-map, /experimental:deterministic) and /BREPRO
# are gated to non-Debug configurations so local Debug builds preserve full source paths for
# debuggers (VS/gdb/lldb) and __FILE__ diagnostics.
function(lnv_configure_reproducible_build)
    if(NOT LNV_REPRODUCIBLE_BUILD)
        return()
    endif()
    if(MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
        # MSVC cl.exe / lib.exe / link.exe deterministic hashes, path mapping, and timestamps.
        # Gate compile flags to C/CXX so Windows resource compiler (rc.exe) never sees them.
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/Brepro>)
        if(MSVC_VERSION GREATER_EQUAL 1930)
            file(TO_NATIVE_PATH "${PROJECT_BINARY_DIR}" _lnv_bin_native)
            file(TO_NATIVE_PATH "${PROJECT_SOURCE_DIR}" _lnv_src_native)
            add_compile_options(
                "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:/experimental:deterministic>"
                "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:/pathmap:${_lnv_bin_native}=build>"
                "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:/pathmap:${_lnv_src_native}=.>")
        endif()
        # Gate /BREPRO to non-Debug builds to preserve Debug /INCREMENTAL linking.
        add_link_options($<$<NOT:$<CONFIG:Debug>>:/BREPRO>)
        set(CMAKE_STATIC_LINKER_FLAGS "${CMAKE_STATIC_LINKER_FLAGS} /Brepro" PARENT_SCOPE)
    elseif(MSVC)
        # clang-cl on Windows: pass non-Debug prefix-map through /clang: plus /Brepro.
        # Note: llvm-lib is already deterministic by default and rejects /Brepro as a filename;
        # only pass /Brepro to MSVC lib.exe.
        add_compile_options(
            $<$<COMPILE_LANGUAGE:C,CXX>:/Brepro>
            "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:/clang:-ffile-prefix-map=${PROJECT_BINARY_DIR}=build>"
            "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:/clang:-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.>")
        add_link_options($<$<NOT:$<CONFIG:Debug>>:/BREPRO>)
        if(NOT CMAKE_AR MATCHES "llvm-lib")
            set(CMAKE_STATIC_LINKER_FLAGS "${CMAKE_STATIC_LINKER_FLAGS} /Brepro" PARENT_SCOPE)
        endif()
    else()
        if(APPLE)
            add_compile_options(
                "$<$<AND:$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>,$<NOT:$<CONFIG:Debug>>>:-ffile-prefix-map=${PROJECT_BINARY_DIR}=build>"
                "$<$<AND:$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>,$<NOT:$<CONFIG:Debug>>>:-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.>")
            # ZERO_AR_DATE=1 instructs Apple ar/ranlib to write zero member timestamps.
            set(CMAKE_C_ARCHIVE_CREATE "${CMAKE_COMMAND} -E env ZERO_AR_DATE=1 <CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>" PARENT_SCOPE)
            set(CMAKE_C_ARCHIVE_APPEND "${CMAKE_COMMAND} -E env ZERO_AR_DATE=1 <CMAKE_AR> q <TARGET> <LINK_FLAGS> <OBJECTS>" PARENT_SCOPE)
            set(CMAKE_C_ARCHIVE_FINISH "${CMAKE_COMMAND} -E env ZERO_AR_DATE=1 <CMAKE_RANLIB> <TARGET>" PARENT_SCOPE)
            set(CMAKE_CXX_ARCHIVE_CREATE "${CMAKE_COMMAND} -E env ZERO_AR_DATE=1 <CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>" PARENT_SCOPE)
            set(CMAKE_CXX_ARCHIVE_APPEND "${CMAKE_COMMAND} -E env ZERO_AR_DATE=1 <CMAKE_AR> q <TARGET> <LINK_FLAGS> <OBJECTS>" PARENT_SCOPE)
            set(CMAKE_CXX_ARCHIVE_FINISH "${CMAKE_COMMAND} -E env ZERO_AR_DATE=1 <CMAKE_RANLIB> <TARGET>" PARENT_SCOPE)
        else()
            add_compile_options(
                "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:-ffile-prefix-map=${PROJECT_BINARY_DIR}=build>"
                "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.>")
            if(UNIX AND NOT ANDROID)
                # Deterministic GNU/LLVM ar member timestamps, uid/gid, and permissions.
                set(CMAKE_C_ARCHIVE_CREATE "<CMAKE_AR> qcD <TARGET> <LINK_FLAGS> <OBJECTS>" PARENT_SCOPE)
                set(CMAKE_C_ARCHIVE_APPEND "<CMAKE_AR> qD <TARGET> <LINK_FLAGS> <OBJECTS>" PARENT_SCOPE)
                set(CMAKE_C_ARCHIVE_FINISH "<CMAKE_RANLIB> -D <TARGET>" PARENT_SCOPE)
                set(CMAKE_CXX_ARCHIVE_CREATE "<CMAKE_AR> qcD <TARGET> <LINK_FLAGS> <OBJECTS>" PARENT_SCOPE)
                set(CMAKE_CXX_ARCHIVE_APPEND "<CMAKE_AR> qD <TARGET> <LINK_FLAGS> <OBJECTS>" PARENT_SCOPE)
                set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_RANLIB> -D <TARGET>" PARENT_SCOPE)
            endif()
        endif()
    endif()
endfunction()

# lnv_configure_section_gc(): place every function/object in its own section on non-Debug ELF
# builds (including vendored third_party/ compiled below) and pass --gc-sections / -dead_strip
# when linking (T5-PERF-06).
# Audit: src/** defines zero constructors, destructors, or custom sections; third_party/** only
# defines SDL3's optional .note.dlopen metadata (marked `used`, and SDL_DLOPEN_NOTES is OFF).
# Android NDK r30 (flags.cmake:29-30,88-89; android-legacy.toolchain.cmake:463-464,518-520)
# already enables these flags in non-Debug builds. MSVC enables /Gy and /OPT:REF,ICF in Release;
# lnv_apply_defaults adds /Gw for our own code, without which unused constant data stays in.
function(lnv_configure_section_gc)
    if(NOT LNV_DEAD_STRIP)
        return()
    endif()
    if(APPLE)
        # Mach-O supports subsections-via-symbols natively; linker flag removes unreferenced atoms.
        add_link_options("$<$<NOT:$<CONFIG:Debug>>:-Wl,-dead_strip>")
    elseif(UNIX AND NOT ANDROID)
        add_compile_options(
            "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:-ffunction-sections>"
            "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:-fdata-sections>")
        add_link_options("$<$<NOT:$<CONFIG:Debug>>:-Wl,--gc-sections>")
    endif()
endfunction()

# lnv_test_drag_zero_link(<target> [EXPECT_PRESENT | READS_LAYOUTS])
#   A test that the program was linked without the code of drag and drop, which it does not turn on (RFC-0040 §12), and
#   without the controls that choose dates (RFC-0041 §11) and what else is in that script; with EXPECT_PRESENT that all of
#   it is there. READS_LAYOUTS: the program reads .lnvl, and with that has what checks a date in it. Only builds that remove
#   unused functions can tell.
function(lnv_test_drag_zero_link target)
    if(NOT LNV_BUILD_TESTS OR NOT LNV_DEAD_STRIP OR ANDROID OR IOS OR LNV_SANITIZE OR NOT CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel)$")
        return()
    endif()
    find_package(Python3 COMPONENTS Interpreter)
    if(NOT Python3_Interpreter_FOUND)
        return()
    endif()
    set(map "${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
    if(MSVC)
        target_link_options(${target} PRIVATE "/MAP:${map}")
    elseif(APPLE)
        target_link_options(${target} PRIVATE "-Wl,-map,${map}")
    else()
        target_link_options(${target} PRIVATE "-Wl,-Map=${map}")
    endif()
    set(option "")
    if("${ARGN}" STREQUAL "EXPECT_PRESENT")
        set(option "--expect-present")
    elseif("${ARGN}" STREQUAL "READS_LAYOUTS")
        set(option "--reads-layouts")
    endif()
    add_test(NAME size.drag_zero_link.${target}
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/checks/check_drag_zero_link.py" "${map}" ${option})
    set_tests_properties(size.drag_zero_link.${target} PROPERTIES TIMEOUT 60 LABELS "unit")
endfunction()

# lnv_apply_defaults(<target>)
#   C17 (no extensions), C++17 for C++ sources, warnings, hidden visibility, sanitizers.
function(lnv_apply_defaults target)
    set_target_properties(${target} PROPERTIES
        C_STANDARD 17
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        OBJC_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)

    if(MSVC AND LNV_DEAD_STRIP)
        target_compile_options(${target} PRIVATE "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:/Gw>")
    endif()
    if(MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
        target_compile_options(${target} PRIVATE
            /W4 /utf-8 /permissive- /Zc:preprocessor
            /wd4324  # structure padded due to alignment specifier (intended for cache-line padding)
            /wd4200) # zero-sized array (not used, guard for C++ builds of headers)
        if(LNV_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        if(MSVC)
            # clang-cl: "-Wall" means -Weverything there, so use /W4 (= -Wall -Wextra).
            target_compile_options(${target} PRIVATE /W4 /utf-8)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
        target_compile_options(${target} PRIVATE
            -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
            -Wcast-qual -Wformat=2 -Wundef -Wnull-dereference
            $<$<COMPILE_LANGUAGE:OBJC>:-fno-objc-arc>)
        if(LNV_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()

    lnv_apply_sanitizers(${target})
endfunction()

# lnv_apply_third_party_defaults(<target>)
#   For unmodified upstream code in third_party/: the same C17/C++17 standards, hidden visibility
#   and sanitizers as the project (mixing instrumented and plain objects breaks some sanitizers),
#   but no warnings: they are upstream's to fix and must not fail -Werror builds.
function(lnv_apply_third_party_defaults target)
    set_target_properties(${target} PROPERTIES
        C_STANDARD 17
        C_STANDARD_REQUIRED ON
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        OBJC_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W0 /utf-8)
    else()
        target_compile_options(${target} PRIVATE -w)
    endif()
    lnv_apply_sanitizers(${target})
endfunction()

# lnv_apply_sanitizers(<target>): the sanitizers selected by LNV_SANITIZE.
function(lnv_apply_sanitizers target)
    if(LNV_SANITIZE)
        if(MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
            if("address" IN_LIST LNV_SANITIZE)
                target_compile_options(${target} PRIVATE /fsanitize=address)
            endif()
        else()
            string(REPLACE ";" "," _lnv_san "${LNV_SANITIZE}")
            target_compile_options(${target} PRIVATE -fsanitize=${_lnv_san} -fno-omit-frame-pointer
                                                      -fno-sanitize-recover=all)
            target_link_options(${target} PRIVATE -fsanitize=${_lnv_san})
        endif()
    endif()
endfunction()
