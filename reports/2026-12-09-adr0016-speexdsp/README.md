# ADR-0016 SpeexDSP 1.2.1 实测复现说明

本目录保存 [`docs/adr/0016-audio-resampler.md`](../../docs/adr/0016-audio-resampler.md) 所引用的原始测量输出：

- `measurement_output.txt`：由仓库内的 [`tools/bench/bench_speex_resampler.c`](../../tools/bench/bench_speex_resampler.c) 实测生成（含线性基线与 SpeexDSP 1.2.1 Q6/Q8/Q9/Q10 通带纹波、镜像/混叠衰减、实时 0 分配探针与销毁后 `live_bytes == 0` 断言）。

## 复现步骤（SpeexDSP 源码在 ADR 批准前不入库）

1. 在仓库外临时目录下载官方发布包并核对 SHA-256：
   - URL：`https://downloads.xiph.org/releases/speex/speexdsp-1.2.1.tar.gz`（922,584 字节）
   - 官方校验文件：`https://downloads.xiph.org/releases/speex/SHA256SUMS.txt`
   - 预期 SHA-256：`8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d`
2. 解压至仓库外目录 `<SPEEX_DIR>`（例如 `<tmp>/speexdsp-1.2.1`）。
3. 编译并运行（不定义 `OUTSIDE_SPEEX`，走真实 `os_support.h` 的 `OVERRIDE_SPEEX_*` 分配器钩子路径）：
   - **Windows (MSVC x64 Developer Prompt)**：
     ```powershell
     cl /nologo /O2 /MD /DFLOATING_POINT /DUSE_SSE /DUSE_SSE2 ^
        /I"<SPEEX_DIR>\include" /I"<SPEEX_DIR>\libspeexdsp" ^
        tools\bench\bench_speex_resampler.c /Fe:bench_speex_resampler.exe
     .\bench_speex_resampler.exe
     ```
   - **Linux / macOS (Clang / GCC)**：
     ```sh
     cc -O2 -DFLOATING_POINT -DUSE_SSE -DUSE_SSE2 \
        -I"<SPEEX_DIR>/include" -I"<SPEEX_DIR>/libspeexdsp" \
        tools/bench/bench_speex_resampler.c -lm -o bench_speex_resampler
     ./bench_speex_resampler
     ```
     （ARM64 平台将 `-DUSE_SSE -DUSE_SSE2` 替换为 `-DUSE_NEON`。）
