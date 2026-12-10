# Lunivect 30-Task AI Coding Evaluation Suite (`tools/ai-eval/`, T3-AI-02)

Standardized, fully automated, headless evaluation suite verifying whether AI coding assistants can build real Lunivect Phase 3 native UI and audio applications from `SKILL.md` v1 and `llms.txt` alone (`docs/ai/01-ai-native.md` §5, `docs/tasks/phase3-taskbook.md` T3-AI-02).

## Layout

- `tasks.json`: 30 standardized tasks (`T01`–`T30`) across 6 categories (`forms`, `settings_bindings`, `lists_shell`, `dialogs_menus_tabs`, `components_hotreload`, `audio_media_canvas`) plus 6 deliberate negative test specifications (`N01`–`N06`).
- `reference/T01..T30/`: Clean reference solutions verified 30/30 by CI (`ai_eval.self_test`), each strictly decoupled from single `SKILL.md` code blocks (`< 0.80` normalized single-block coverage).
- `negatives/N01..N06/`: 6 deliberate broken solutions proving the verifier rejects syntax errors, misspelled properties, zero-size visible widgets, viewport overflows, missing required node IDs, and hallucinated C17 APIs at the exact expected stage.
- `eval_harness.c`: C17 headless verifier (`lnv_ai_eval_harness`) running `.lnvl`/`.lnvlb` load, `LnvStore`/handler wiring, 1280×720 layout, zero-size & viewport-overflow layout lint, node/widget/property/child-count/hot-reload/offline-Audio assertions, and `lnv_context_live_objects(ctx) == 0`.
- `run_eval.py`: Runner supporting `--self-test` (CI gate) and `--solutions DIR --agent NAME --out BASE` (evaluation report generator).

## Anti-Contamination & Anti-Overlap Gates

1. **SKILL.md Overlap Gate (`--self-test`)**: Every reference deliverable in `reference/T01..T30/` is checked against every fenced code block in `SKILL.md`. Normalized single-block coverage must be strictly `< 0.80`.
2. **Reference Similarity / Contamination Check (`--solutions`)**: Every candidate deliverable is compared against the corresponding reference solution after stripping comments and whitespace. Any task with normalized similarity `>= 0.95` is flagged as `contamination_suspect` in both JSON and Markdown reports, alongside `median_ref_similarity` and `max_ref_similarity`.
3. **Isolation Protocol for Agent Runs**: Candidate agents must run in a brand-new session with a working directory **outside** the repository containing **only** `SKILL.md`, `llms.txt`, and the extracted task prompts (never `tools/ai-eval/reference/` or `src/`), with zero compiler/`layoutc` feedback. Generated candidate solutions are committed under `reports/ai-eval/<date>-<agent>-roundN/T01..T30/` and evaluated on a clean committed git tree (no `-modified` commit suffix).

## Running Locally

```sh
# Self-test (30/30 reference + 6/6 negatives + < 0.80 SKILL.md overlap gate):
ctest --preset <preset> -R ai_eval.self_test --output-on-failure

# Evaluate an agent's submitted solutions (committed on a clean working tree):
python tools/ai-eval/run_eval.py \
  --layoutc build/<preset>/tools/layoutc/layoutc \
  --harness build/<preset>/tests/lnv_ai_eval_harness \
  --cc <c-compiler> \
  --solutions reports/ai-eval/<date>-<agent>-round1 \
  --agent "<agent name>" \
  --out reports/<date>-ai-eval-<agent>-round1
```
