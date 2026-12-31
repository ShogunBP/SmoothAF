# Changelog

## Unreleased — Vlog Step-2, EF 50mm STM Reversal Fix, Timing Report & Docs Cleanup

- **Vlog Step-2-Only Presets:** Removed Step 3 from all `Vlog` presets (`Stable`, `Balanced`, `Fast`, `Cinematic`), standardizing `Vlog` on `Max Step = 2`, `Far Focus = Cinematic`, and `Far Budget = 16`.
- **EF 50mm f/1.8 STM Asymmetric Reversal Fix:** Added `Peak Tolerance %` soft-crest completion, post-`BRACKET` uphill continuation, and single forward re-approach (`reapproach_active` / `reapproached`) when a reversal jumps past peak worse than the preceding overshoot.
- **Configurable `Episode Cooldown`:** Added `Episode Cooldown` (`1000`, `750`, `500`, `300`, `200 ms`; default `1000 ms`) in `Timing` to balance retry speed against hunting.
- **Environmental Albedo Guard:** Broadened `subject_albedo_ok` during `AUTO_PROBE` so moderate luminance shifts (`mean_delta < 64`) with solid texture do not trigger false `ENVIRONMENTAL` aborts.
- **Preset Speed & Timing Report:** Added `tools/generate_preset_timing_report.py` and the interactive EOS 600D-themed report (`docs/preset-timing-report.html`) covering all 32 presets and real `SMTH054..069` hardware baselines.
- **Documentation & Multilingual READMEs:** Reorganized `docs/` (public) vs `docs/dev/` (`phases/`, `audits/`, `studies/`, `reports/`), updated `INSTALL.md`, `KNOWN_ISSUES.md`, `docs/ROADMAP.md`, and published synchronized `README.md` (EN), `README.pt-BR.md` (PT-BR), and `README.es.md` (ES).

## SmoothAF v1.0 — Promoted Clean Release

- Promoted clean release [`artifacts/versions/v1.0/`](artifacts/versions/v1.0/ARTIFACT_METADATA.md) (`Build ID: f7720686b95b-600D.102`, `SHA-256: bb5d11c0a3ed1d956343ac0d5eb6fcb4fa1278fc9644747b0b10f7300ce85091`, size `192108` bytes).
- Added Simple / Advanced menu architecture with 32 composable presets (`Vlog`, `Subject`, `Movement`, `Static` × `Stable`, `Balanced`, `Fast`, `Cinematic` × `Normal`, `Low Light`).
- Added Step-2-only `Cinematic` profile, independent `Far Focus` (`OFF`, `Fast`, `Cinematic`), `Learn Background` (1/7/17 planes), LiveView Focus Map (`ROI` / `Edges` / `Tracking`), `AF Logging` (`OFF`, `RAM Only`, `Auto Save`, `Diagnostic`), and standalone HTML menu simulator (`tools/generate_menu.py`).

## SmoothAF v0.8.0-beta.1 — Historical Experimental Pre-release

- Prepared the initial public source tree with bounded AF, passive monitor, RAM/FIO logger, and cooperative `STOP` safety gates (`Build ID: 31912f4d2e08-600D.102`, size `131444` bytes).
- Superseded by `v1.0` and current `main`.

## SmoothAF v0.2.0 — Historical Experimental Baseline

- Preserved Legacy HC as the initial bounded controller alongside experimental Adaptive HC, 32-entry debug circular buffer, and host test/benchmark harness.
