# Lunivect 30-Task AI Coding Evaluation Suite (`T3-AI-02`)

Standardized 30-task evaluation benchmark for AI coding assistants building native Lunivect applications given **only** `SKILL.md` and `llms.txt` (zero extra repo context).

## Categories (30 Tasks)

| Range | Category | Coverage |
|---|---|---|
| `T01`–`T05` | `forms` | Login form, registration/validation, search bar, conditional wizard (`when`), `Grid` address form |
| `T06`–`T10` | `settings_bindings` | `Switch`/`Slider`/`RadioButton` `twoway` bindings, `Theme` tokens/rules, `fmt`/`round`/`clamp`, `tr()`, `dataContext` |
| `T11`–`T15` | `lists_shell` | `SplitView` master-detail, `Dock` IDE shell, 1k-row `ListView` (`LnvListModel` + ellipsis), `Repeat` + `when`, filtered counter |
| `T16`–`T20` | `dialogs_menus_tabs` | Modal `Dialog`, non-modal `Dialog`, `Menu`/`MenuItem`/`MenuSeparator`/`cmd`, `TabView` + `ProgressBar`, custom chrome `Window` |
| `T21`–`T25` | `components_hotreload` | `Component` + `param` + `Slot`, `Library` + `StyleSheet` states, nested `Component` scoped `id`, dynamic subscript `tracks[idx].title`, `lnv_layout_apply_patch` hot reload |
| `T26`–`T30` | `audio_media_canvas` | Offline `LnvAudioEngine` playback, `BITPERFECT` passthrough, 10-band EQ + Limiter + Stretch DSP, 2048-pt FFT + `Canvas`, full mini audio player |

## Verification Pipeline per Task

1. `layoutc check solution.lnvl` — syntax, schema, binding bytecode, and lint validation.
2. `layoutc build solution.lnvl -o out.lnvlb` — binary compilation check.
3. C17 compile check (`solution.c`, for C-API tasks `T13`, `T25`–`T30`) against `include/lunivect/`.
4. `lnv_ai_eval_harness` — loads both `.lnvl` and `.lnvlb`, populates deterministic `LnvStore` data, registers named handlers, lays out at `1280x720`, enforces zero-size and viewport-overflow layout lint, checks node/widget/property/binding/hot-reload/audio assertions, and asserts `lnv_context_live_objects(ctx) == 0`.

## Running

```sh
# CI self-test (30/30 references PASS + 6/6 deliberate negatives intercepted):
ctest --preset <preset> -R ai_eval.self_test --output-on-failure

# Evaluate an AI assistant's candidate solutions directory:
python tools/ai-eval/run_eval.py \
  --layoutc build/<preset>/tools/layoutc/layoutc \
  --harness build/<preset>/tests/lnv_ai_eval_harness \
  --cc <c-compiler> \
  --solutions <dir-with-T01..T30> \
  --agent <agent-name> \
  --out reports/<date>-ai-eval-<agent>
```
