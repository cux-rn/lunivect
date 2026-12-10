# 2026-12-10 · Neon · RFC-0013 小修订：`LnvMediaFeederStats` 改名为 `LnvMediaAudioFeederStats` 与 `SKILL.md` 补全

- 分支：`neon/T3-MED-01-rename-feeder-stats`（基于并指向 `main`）
- 状态：`implemented (untested on Linux/macOS/Android)`（回应 PR #122 / #129 AI 评测 T30 暴露出的类型命名不一致与 `SKILL.md` 缺失类型名问题；本机 Windows `win-clang-debug` 与 `win-msvc-release` 构建并运行 `media.*`、`cpp.headers`、`doc.skill.examples` 及 `tools/ai-eval/run_eval.py --mode reference` 全绿，未改 `HANDOFF.md`）

## 做了什么
- `include/lunivect/media.h`、`src/media/audio_feeder.c`、`tests/media/test_media.c`、`tools/ai-eval/reference/T30/solution.c`、`docs/rfc/0013-media-audio-api.md`：将 `@stability experimental` 结构体 `LnvMediaFeederStats` 统一改名为 `LnvMediaAudioFeederStats`，与同组 `LnvMediaAudioFeeder` / `LnvMediaAudioFeederDesc` 命名一致；
- `tools/metagen/skill_rules.md`：在 `lnv_media_audio_feeder_stats(feeder, &stats)` 旁显式写明类型名 `LnvMediaAudioFeederStats` 及其全部字段；
- `DECISIONS.md`：补记一行架构决定；
- 重跑 `tools/docs/api_reference.py` 与 `tools/metagen/metagen.py` 同步更新 `docs/api/reference/media.md`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`。
