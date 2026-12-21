# Android builds (T1-AND-01): the NDK is pinned to r30, the version CI builds with
# (docs/architecture/12-build-test-release.md §4). The presets use the NDK's own toolchain file;
# this check makes a build with another NDK fail at configure time instead of differing silently.
# LNV_ANDROID_NDK_CHECK=OFF lets a developer try another NDK on purpose.
# SPDX-License-Identifier: MIT

set(LNV_ANDROID_NDK_MAJOR 30)
option(LNV_ANDROID_NDK_CHECK "Require Android NDK r${LNV_ANDROID_NDK_MAJOR}" ON)

set(_lnv_ndk "${CMAKE_ANDROID_NDK}")
if(NOT _lnv_ndk)
    set(_lnv_ndk "${ANDROID_NDK}")
endif()
set(_lnv_ndk_revision "")
if(_lnv_ndk AND EXISTS "${_lnv_ndk}/source.properties")
    file(STRINGS "${_lnv_ndk}/source.properties" _lnv_ndk_line REGEX "^Pkg\\.Revision *=")
    string(REGEX REPLACE "^Pkg\\.Revision *= *" "" _lnv_ndk_revision "${_lnv_ndk_line}")
endif()
string(REGEX MATCH "^[0-9]+" _lnv_ndk_major "${_lnv_ndk_revision}")

if(NOT _lnv_ndk_major STREQUAL "${LNV_ANDROID_NDK_MAJOR}")
    string(CONCAT _lnv_ndk_msg "Android NDK r${LNV_ANDROID_NDK_MAJOR} is required; found '${_lnv_ndk_revision}' at '${_lnv_ndk}'. "
                  "Point ANDROID_NDK_HOME at NDK ${LNV_ANDROID_NDK_MAJOR}, or configure with -DLNV_ANDROID_NDK_CHECK=OFF to try another NDK.")
    if(LNV_ANDROID_NDK_CHECK)
        message(FATAL_ERROR "${_lnv_ndk_msg}")
    else()
        message(WARNING "${_lnv_ndk_msg}")
    endif()
else()
    message(STATUS "Android NDK ${_lnv_ndk_revision}")
endif()

# RFC-0025 §10.1: enforce 16 KB ELF PT_LOAD alignment on all Android shared libraries & executables.
add_link_options("-Wl,-z,max-page-size=16384")
