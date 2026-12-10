# PoC-9: Media Foundation + D3D11 NV12 Zero-Copy Hardware Decode (`T4-POC-02`)

Experimental PoC program verifying Windows Media Foundation (`IMFSourceReader` + `IMFDXGIDeviceManager`) zero-copy NV12 decode, dual-SRV (`R8_UNORM` + `R8G8_UNORM`) BT.709 YUV→RGB shader rendering, software fallback, real D3D11On12 GPU device-loss recovery, and MF codec capability inventory on both local Windows 11 and GitHub Windows Server CI runners.

Never referenced or copied by `src/` (`AGENTS.md` §2 #8).

## Build & Run

```powershell
cmake --preset win-msvc-release -DLNV_BUILD_POC=ON
cmake --build --preset win-msvc-release --target poc9_mf_video
.\build\win-msvc-release\poc\9-media-video\poc9_mf_video.exe --json poc/9-media-video/data/local_win11.json
```

Use `--ci-probe` on headless CI runners to print codec inventory and WARP decode/recovery diagnostics without requiring a hardware GPU.
