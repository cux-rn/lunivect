# PoC-8: Dedicated Raw Input Thread Precise Timestamps (`T4-POC-01`)

Experimental PoC program comparing a dedicated high-priority Windows Raw Input (`RIDEV_INPUTSINK` + lock-free SPSC ring) timestamp thread against a main-thread Win32 message loop under both smooth 240 Hz pacing and 30–50 ms main-thread stalls (`SendInput` injection), plus offline audio content clock judgment simulation.

Never referenced or copied by `src/` (`AGENTS.md` §2 #8).

## Build & Run

```powershell
cmake --preset win-msvc-release -DLNV_BUILD_POC=ON
cmake --build --preset win-msvc-release --target poc8_raw_input
.\build\win-msvc-release\poc\8-raw-input\poc8_raw_input.exe --count 150 --json poc/8-raw-input/data/local_win11.json
```
