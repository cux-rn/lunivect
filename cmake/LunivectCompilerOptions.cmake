# Lunivect - shared compiler settings.
# SPDX-License-Identifier: MIT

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
        VISIBILITY_INLINES_HIDDEN ON)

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
            -Wcast-qual -Wformat=2 -Wundef -Wnull-dereference)
        if(LNV_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()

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
