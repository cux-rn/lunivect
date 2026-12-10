# PoC-9: Media Foundation + D3D11 NV12 zero-copy hardware decode & recovery (T4-POC-02, ADR-0008).
# Experimental code only; never referenced or copied by src/ (13-repo-layout).
# SPDX-License-Identifier: MIT

if(NOT WIN32)
    message(STATUS "PoC-9 skipped: Windows Media Foundation + D3D11 evaluation")
    return()
endif()

add_executable(poc9_mf_video
    poc9_mf_video.cpp)
target_link_libraries(poc9_mf_video PRIVATE
    d3d11
    dxgi
    dxguid
    mfplat
    mfreadwrite
    mfuuid
    ole32)
target_compile_definitions(poc9_mf_video PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS)
lnv_apply_defaults(poc9_mf_video)
