# SmoothAF

**Fast focus. Minimal movement.**

**Languages:** English · [Português (BR)](README.pt-BR.md) · [Español](README.es.md)

> **Status:** Experimental autofocus module for **Canon EOS 600D / Rebel T3i** (Firmware **1.0.2**, **Magic Lantern Legacy Lua Fix**), physically tested with the **Canon EF 50mm f/1.8 STM**. Final promoted baseline: [`v1.0`](artifacts/versions/v1.0/ARTIFACT_METADATA.md) (`artifacts/VERSION = 1`), with active enhancements on `main` (Simple/Advanced UI, 32-preset matrix, Step-2-only `Vlog` & `Cinematic` profiles, independent `Far Focus` recovery, `Learn Background`, asymmetric EF 50mm STM reversal re-approach, configurable `Episode Cooldown`, and optional RAM/FIO logging).

- [Interactive Preset Speed & Timing Report (HTML)](docs/preset-timing-report.html)
- [Installation & STOP/PANIC Recovery](INSTALL.md) · [Known Issues](KNOWN_ISSUES.md) · [Changelog](CHANGELOG.md)
- [Architecture](docs/ARCHITECTURE.md) · [Testing & Validation](docs/TESTING.md) · [Development](docs/DEVELOPMENT.md) · [Artifacts Policy](docs/ARTIFACTS_POLICY.md)
- Additional Guides (PT-BR): [Vlog & Learn Background](docs/VLOG-TRACKING.md) · [RAM & SD Logging](docs/SmoothAF-logs.md) · [Internal Dev Archive](docs/dev/README.md)

---

## Overview

SmoothAF is an experimental contrast autofocus module for Magic Lantern LiveView. It measures contrast inside a bounded 64×64 UYVY/YUV422 ROI (using `SAD` by default for presets, with `Laplacian` selectable manually) and drives bounded focus episodes without interfering with `AUTOEXEC.BIN`, Canon firmware, or native lens internals.

Safety remains conservative by construction:

- `Enable` always resets to `OFF` on module load; no task is started and no lens command is issued automatically at boot.
- Physical lens movement is manual-enable (`Monitoring` press #1 = passive monitor, press #2 = armed AF, press #3 = off) or explicitly authorized during normal H.264 recording. RAW/custom recording and competing Canon AF modes remain blocked.
- Every search enforces strict per-episode command budgets, an 8,000 ms safety timeout, cooperative `STOP`, and single-task ownership.

---

## Key Features

- **Simple / Advanced Menu & Composable 32-Preset Matrix:** Independently choose **Preset** (`Vlog`, `Subject`, `Movement`, `Static`), **AF Profile** (`Stable`, `Balanced`, `Fast`, `Cinematic`), and **Lighting** (`Normal`, `Low Light`), with dynamic `*` (customized) and `PENDING` status markers.
- **Step-2-Only `Vlog` & `Cinematic` Profiles:** All `Vlog` presets (`Stable`, `Balanced`, `Fast`, `Cinematic`) and all `Cinematic` scenarios constrain `Max Step = 2`, `Medium Step = 2`, and `Fine Step = 2`, eliminating slow, high-overshoot Step 3 jumps (`~351 ms` vs `~78 ms` for Step 2 on the EF 50mm f/1.8 STM).
- **Independent `Far Focus` Recovery (`OFF`, `Fast`, `Cinematic`):**
  - `Cinematic` (`Vlog` default and all `Cinematic` profiles): Step-2-only progressive recovery (`Far Budget = 16` default, configurable `4..24`).
  - `Fast` (`Subject`/`Movement`/`Static` in `Stable`/`Balanced`/`Fast`): coarse Step 3 + Step 2 fine refinement (`Far Budget = 8` default).
  - Gated on genuine low contrast or severe valid-reference loss + configurable `Far Flat Retry` (`OFF`, `1x`, `2x`, `3x`).
- **EF 50mm f/1.8 STM Asymmetric Reversal Recovery:** Includes configurable `Peak Tolerance %` (soft-crest completion without spurious reversal), post-`BRACKET` uphill continuation, and single forward re-approach when a physical lens reversal jumps past peak worse than the preceding overshoot.
- **`Learn Background` & LiveView Focus Map (`Vlog`):** Fixed-camera 9×7 coarse background scan (`Quick` 1 plane / `Standard` 7 planes / `Full` 17 planes) with perimeter exposure-drift rejection, partial-scan preservation on lens limit rejection, center-subject priority, and optional `ROI` / `Edges` / `Tracking` LiveView overlay.
- **Configurable `Timing` & `Episode Cooldown`:** Independently configure `Sample Int` (`50..1000 ms`), `Post-Move Settle` (`50 / 80 / 120 ms`), and `Episode Cooldown` (`1000 / 750 / 500 / 300 / 200 ms`, defaulting to `1000 ms` across all presets to prevent premature hunting).
- **Structured `AF Logging`:** `OFF`, `RAM Only` (exportable via `Save RAM Log`), `Auto Save`, `Diagnostic`, or `Custom` via a lockless MPSC RAM ring (256 records) and consumer-owned FIO task (`ML/LOGS/SMTHnnn.LOG`), plus `tools/analisar_af.py`.
- **Standalone HTML Menu Simulator & Preset Timing Report:** Reproducible host tools to inspect menus (`tools/generate_menu.py`) and speed breakdowns (`tools/generate_preset_timing_report.py`).

---

## Preset Speed & Timing Report

Full interactive dashboard with live phase timelines and sortable tables across all **32 preset combinations**:
👉 **[Open Interactive Preset Speed & Timing Report (`docs/preset-timing-report.html`)](docs/preset-timing-report.html)**

To regenerate locally into the authorized report directory (`artifacts/reports/preset-timing/preset-timing-report.html`):

```powershell
python -B tools/generate_preset_timing_report.py
```

### 1. Where Every Millisecond Goes (Canon EOS 600D / 1.0.2 + EF 50mm f/1.8 STM)

The table below separates **directly measured hardware timings** (`logs/SMTH000..069` & recent Dec 29 sessions `logs/SMTH054..069`) from **code-defined timing constants** in `src/`.

| Component / Phase | Measured HW Latency (SMTH054..069) | Code / Architectural Rule |
|---|---|---|
| **`lens_focus()` Step 2** | **78 ms median** (89.7 ms mean, IQR 71–111 ms, `n=7,484`; `80 ms` across all 70 logs `n=12,931`) | Synchronous blocking API call; used exclusively by `Vlog` and all `Cinematic` presets |
| **`lens_focus()` Step 3** | **351 ms median** (346.0 ms mean, `n=533`; `352 ms` across all 70 logs `n=2,165`) | **~4.5× slower** per call than Step 2; allowed for `Subject`/`Movement`/`Static` (`Stable`/`Balanced`/`Fast`) when `score < ref/2` |
| **Post-Move Settle + Read** | **58 ms median** (60.3 ms mean, p90 74 ms, `n=8,004`) | Nominal `50 ms` wait after `lens_focus()` returns, polled in `<= 20 ms` sleep slices |
| **Total 1 Command Cycle** | **~136 ms clean** / **~150 ms amortized** (Step 2)<br>**~409 ms clean** / **~423 ms amortized** (Step 3) | Actuation + settle + VRAM read + amortized `SAMPLE_RETRY` overhead |
| **Frame Retries (`SAMPLE_RETRY`)** | Flat **17.9%** (+57 ms med), Spike **3.7%** (+60 ms med), Light **1.3%** (+59 ms med) across `8,017` cmds | Re-reads `+50..100 ms` on flat plateau, `>50%` score jump/drop, or `>=32` mean luma jump |
| **VRAM Measure (`SAD`)** | BG OFF: **0 ms med / 0.34 ms mean** (`n=382`)<br>BG ON: **2 ms med / 2.23 ms mean** (`n=167`) | 64×64 UYVY ROI (`Edge Assist` startup scan reads 3 windows once when center `SAD < 2048`) |
| **Stationary Peak Confirm** | **106 ms median** (last command → `CONVERGED` `EPISODE_END`, `n=319`) | `CANDIDATE` requires **2 consecutive stationary** 50 ms post-settle checks before locking `HOLD` |
| **Observed `CONVERGED` Episode** | **795 ms median** (IQR 611–1,032 ms, median 4 cmds, `n=319`) | **432 ms (59.9%) `lens_focus()`** vs **293 ms (40.1%) settle + retries + confirm** |
| **Observed `SEARCH_LIMIT` Episode** | **1,534 ms median** (median 9 cmds, `n=206`) | **48.2% `lens_focus()`** vs **51.8% settle + retries** |
| **Observed `Far Focus` Episode** | **796 ms median** (median 4 cmds, **456 ms** lens + **340 ms** wait/retries, `n=388`) | Triggered on low signal, severe loss (`< ref/2`), or `Far Flat Retry` (`1x/2x/3x`) |
| **`HOLD` Exit Detection** | **~150–200 ms** at `50 ms` interval | 4 consecutive idle samples below `100 - HOLD Loss %` |
| **Post-Converge / Cooldowns** | Converged lockout: **100 ms**<br>Non-converged `Episode Cooldown`: **1,000 ms** default (`200..1000 ms`)<br>Neutral / Acquire Backoff: **2,000 ms** | Neutral backoff triggers at `neutral_limit_streak >= 3`; episode hard timeout = **8,000 ms** |
| **`Learn Background` Scan** | `Quick`: **~5.0 s** (0 moves)<br>`Standard`: **~6.5–7.2 s** (12 Step-2 moves)<br>`Full`: **~9.1–10.5 s** (32 Step-2 moves) | Includes fixed **5,000 ms** countdown (`5 × 1,000 ms`) to exit frame; `+100 ms` return waits |

### 2. Preset Speed & Timing Summary Matrix (All 32 Presets)

All 32 presets share `Metric = SAD`, `Sample Int = 50 ms`, `Post-Move Settle = 50 ms`, `Fine Step = 2`, `Spike Filter = ON`, and `Episode Cooldown = 1000 ms` (configurable `200..1000 ms`).

**Lighting modifier (all 16 Scenario × Profile pairs below apply in both `Normal` and `Low Light`):**
- **`Normal` (`lighting = 0`):** Base `HOLD Loss %`, `Edge Assist = OFF` (center 64×64 ROI).
- **`Low Light` (`lighting = 1`):** **`+3%` looser `HOLD Loss %`** (slightly slower blur trigger on gradual drift) and **`Edge Assist = ON`** (one-time 3-window ~1–2 ms ROI check at monitor start if center `SAD < 2048`).

| Scenario | Profile | Max / Fine Step | Budget (+4 AUTO) | Peak Tol / HOLD Loss (Normal \| Low Light) | HOLD Exit + `saf_resume` Confirm | Sudden-Drop Guard | 1 Cmd (Clean / Amort) | Modeled Blur-to-HOLD (4 Cmds: Mod \| Deep) | Far Focus (Budget, Flat Trigger) | Pre-Far Local+Cooldown Delay | Far Max Ceiling |
|---|---|---:|---:|---:|---:|---:|---:|---:|---|---:|---:|
| **Vlog** | **Stable** | `2 / 2` | `8` (+4) | `7%` / `30%` \| `33%` | `200 + 400 ms` | `1,500 ms` | `136 / 150 ms` | `1.31 s` \| `1.31 s` | `Cinematic` (`16`, `3x`) | `~9.63 s` | `~2.51 s` |
| **Vlog** | **Balanced** | `2 / 2` | `8` (+4) | `5%` / `22%` \| `25%` | `200 + 200 ms` | `750 ms` | `136 / 150 ms` | `1.11 s` \| `1.11 s` | `Cinematic` (`16`, `2x`) | `~5.75 s` | `~2.51 s` |
| **Vlog** | **Fast** | `2 / 2` | `8` (+4) | `4%` / `14%` \| `17%` | `200 + 0 ms` | `0 ms` | `136 / 150 ms` | `0.91 s` \| `0.91 s` | `Cinematic` (`16`, `1x`) | `~2.88 s` | `~2.51 s` |
| **Vlog** | **Cinematic** | `2 / 2` | `8` (+4) | `5%` / `25%` \| `28%` | `200 + 250 ms` | `750 ms` | `136 / 150 ms` | `1.16 s` \| `1.16 s` | `Cinematic` (`16`, `2x`) | `~5.75 s` | `~2.51 s` |
| **Subject** | **Stable** | `3 / 2` | `8` (+4) | `7%` / `22%` \| `25%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `3x`) | `~16.18 s` | `~2.94 s` |
| **Subject** | **Balanced** | `3 / 2` | `8` (+4) | `5%` / `15%` \| `18%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `2x`) | `~10.12 s` | `~2.94 s` |
| **Subject** | **Fast** | `3 / 2` | `8` (+4) | `4%` / `12%` \| `15%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `1x`) | `~5.06 s` | `~2.94 s` |
| **Subject** | **Cinematic** | `2 / 2` | `8` (+4) | `5%` / `25%` \| `28%` | `200 + 250 ms` | `750 ms` | `136 / 150 ms` | `1.16 s` \| `1.16 s` | `Cinematic` (`16`, `2x`) | `~5.75 s` | `~2.51 s` |
| **Movement** | **Stable** | `3 / 2` | `10` (+4) | `7%` / `20%` \| `23%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `3x`) | `~17.90 s` | `~2.94 s` |
| **Movement** | **Balanced** | `3 / 2` | `10` (+4) | `5%` / `13%` \| `16%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `2x`) | `~11.26 s` | `~2.94 s` |
| **Movement** | **Fast** | `3 / 2` | `10` (+4) | `4%` / `10%` \| `13%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `1x`) | `~5.63 s` | `~2.94 s` |
| **Movement** | **Cinematic** | `2 / 2` | `10` (+4) | `5%` / `25%` \| `28%` | `200 + 250 ms` | `750 ms` | `136 / 150 ms` | `1.16 s` \| `1.16 s` | `Cinematic` (`16`, `2x`) | `~6.35 s` | `~2.51 s` |
| **Static** | **Stable** | `3 / 2` | `8` (+4) | `7%` / `26%` \| `29%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `3x`) | `~16.18 s` | `~2.94 s` |
| **Static** | **Balanced** | `3 / 2` | `8` (+4) | `5%` / `19%` \| `22%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `2x`) | `~10.12 s` | `~2.94 s` |
| **Static** | **Fast** | `3 / 2` | `8` (+4) | `4%` / `16%` \| `19%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0.91 s` \| `2.00 s` | `Fast` (`8`, `1x`) | `~5.06 s` | `~2.94 s` |
| **Static** | **Cinematic** | `2 / 2` | `8` (+4) | `5%` / `25%` \| `28%` | `200 + 250 ms` | `750 ms` | `136 / 150 ms` | `1.16 s` \| `1.16 s` | `Cinematic` (`16`, `2x`) | `~5.75 s` | `~2.51 s` |

\* *Code note (`smoothaf_vlog_profile()`): in `Subject`, `Movement`, and `Static`, `Stable`/`Balanced`/`Fast` inherit profile 2 hysteresis (`0 ms` `saf_resume` delay and `0 ms` sudden-drop guard), while `Cinematic` preserves its `250 ms` confirm delay and `750 ms` sudden-drop guard across all four scenarios. Modeled blur-to-HOLD totals scale per-step EF 50mm f/1.8 STM hardware medians (`SMTH054..069`); `Subject`/`Movement`/`Static` drop to Step 2 when `score >= ref/2` (`Mod`) and use Step 3 when `score < ref/2` (`Deep`).*

---

## Compatibility

Validated hardware and software target:

- **Camera:** Canon EOS 600D / Rebel T3i
- **Canon Firmware:** 1.0.2
- **Magic Lantern:** Legacy Lua Fix tree
- **Lens (physically tested):** Canon EF 50mm f/1.8 STM

No compatibility claim is made for other camera bodies, firmware versions, Magic Lantern branches, or lenses.

---

## Installation

See [INSTALL.md](INSTALL.md) for manual installation, SHA-256 verification, SD-card backup instructions, and `STOP` / emergency recovery.

1. Back up your SD card first.
2. Copy your verified `smoothaf.mo` manually to `ML/MODULES/smoothaf.mo`.
3. Never overwrite `AUTOEXEC.BIN`, Canon firmware, or the Magic Lantern loader. This repository never writes directly to SD cards.

To remove on any issue: power off the camera, delete `ML/MODULES/smoothaf.mo` from a computer or card reader, and reboot.

---

## Building & Running Tests

Requirements:

- Windows PowerShell 5.1 or PowerShell 7
- Docker Desktop running with permission to build `smoothaf-legacy-build:bookworm` from `docker/Dockerfile`
- A compatible Magic Lantern Legacy Lua Fix checkout and private `600D_102.SYM` symbol file for ARM builds (both intentionally untracked)

From the repository root:

```powershell
.\build-smoothaf.ps1              # opens interactive build/test/release manager menu
.\build-smoothaf.ps1 -Build       # non-interactive sequential ARM release build (OBS OFF)
.\build-smoothaf.ps1 -ArmVerify   # non-interactive ARM verification build (OBS ON)
.\build-smoothaf.ps1 -TestOnly    # run host C tests and Python verification suite in Docker
.\build-smoothaf.ps1 -PromoteVersion [-FromRelease v1.09]  # promote clean release to artifacts/versions/
python -B tools/validate_artifacts.py                      # mandatory artifacts policy check
```

Sequential ARM builds are stored locally under `artifacts/releases/v<major>.<seq>/` alongside `SHA256.txt`, `ARTIFACT_METADATA.md`, and the generated `smoothaf-menu.html` simulator. Clean promoted builds go to `artifacts/versions/v<major>.0/`. See [docs/ARTIFACTS_POLICY.md](docs/ARTIFACTS_POLICY.md).

---

## Usage (Simple Menu Quick Start)

1. Load `smoothaf.mo` in LiveView and confirm `Enable` starts `OFF` with zero lens movement.
2. Set **Preset** (`Vlog`, `Subject`, `Movement`, or `Static`), **AF Profile** (`Stable`, `Balanced`, `Fast`, or `Cinematic`), and **Lighting** (`Normal` or `Low Light`).
3. *(Optional for fixed-camera `Vlog`)* Set `Settings -> Vlog Tracking -> Scan Mode` (`Quick`, `Standard`, or `Full`) and press `SET` on `Learn Background`, leaving the frame empty during the 5 s countdown until `READY`.
4. Flip `Enable` to `ON`, press **Monitoring** once for passive contrast tracking (`HOLD` / score check), and press **Monitoring** a second time to arm autofocus (`AF ACTIVE`). Press a third time or select **STOP** to disarm and stop immediately.
5. In `Settings -> AF Logging`, keep `RAM Only` (export with `Save RAM Log` after `STOP` and recording stopped) or `Auto Save` (`ML/LOGS/SMTHnnn.LOG`), and inspect sessions offline with `python -B tools/analisar_af.py <file.LOG>`.

---

## HTML Menu Simulator & Build Diagnostics

- **Interactive Menu Simulator (`smoothaf-menu.html`):** Each new build generates an offline HTML simulator extracted directly from `src/smoothaf.c` so you can browse both `Simple` and `Advanced` menus and preview presets and overlays in a browser. To generate manually:
  ```powershell
  python -B tools/generate_menu.py artifacts\reports\menu-preview\smoothaf-menu.html
  ```
  In the interactive manager (`.\build-smoothaf.ps1`), option `[7]` builds a timestamped preview under `artifacts/reports/menu-preview/` without compiling ARM binaries.
- **Build Logs:** Every `build-smoothaf.ps1` execution writes a diagnostic session log under `artifacts/reports/build-logs/`. Review log paths before sharing externally.

---

## Known Limitations & Safety Model

See [KNOWN_ISSUES.md](KNOWN_ISSUES.md) and [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for full technical constraints:

- Continuous AF modes (`ACTIVE` / `ACTIVE CONTINUOUS`) and H.264 Movie tracking remain experimental, bounded paths; optical lock accuracy depends on scene contrast, lens mechanics, and lighting stability.
- Hardware timings and Step 2/Step 3 behavior above were measured specifically on a **Canon EF 50mm f/1.8 STM** on an **EOS 600D (1.0.2)**. Step Size 1 remains unconfirmed for automated motion on that lens; other lenses must be benchmarked before relying on these millisecond values.
- `lens_focus()` runs synchronously; cooperative `STOP` waits for an already dispatched in-flight lens command to return. Never unload or reload the module while a task is active.
- Host simulation suites validate deterministic C state machines and safety invariants; they do not emulate Canon optics or DryOS interrupt scheduling.

---

## Roadmap & Contributing

- See [docs/ROADMAP.md](docs/ROADMAP.md) for future lens calibration, recovery refinements, and multi-camera validation goals.
- Keep pull requests narrow, preserve the manual-enable and bounded-movement safety model, pass Docker host tests + `python -B tools/validate_artifacts.py`, and never commit SD-card backups, firmware dumps, or private `.SYM` tables. When filing issues, report camera body, firmware, Legacy revision, lens model, preset/step settings, Build ID, and `SMTHnnn.LOG` captures.

---

## License & Acknowledgments

SmoothAF integrates with Magic Lantern Legacy (`src/` headers, module loader, LiveView VRAM, tasks, semaphores, and `lens_focus()`). License and attribution obligations for surrounding Magic Lantern components must be reviewed before redistribution; see [docs/LICENSE-NOTES.md](docs/LICENSE-NOTES.md).

References:
- [Magic Lantern](https://www.magiclantern.fm/)
- [Magic Lantern source repository](https://github.com/reticulatedpines/magiclantern_simplified)
- [SmoothAF issue tracker](https://github.com/ShogunBP/SmoothAF/issues)
