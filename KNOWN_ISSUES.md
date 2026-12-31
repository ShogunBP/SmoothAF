# SmoothAF Known Issues & Technical Limits

SmoothAF is **experimental** and is validated only on the **Canon EOS 600D / Rebel T3i** (Firmware **1.0.2**, **Magic Lantern Legacy Lua Fix**) with the **Canon EF 50mm f/1.8 STM**.

## Compatibility & Evidence Boundaries

- No other camera body, firmware version, Magic Lantern branch, loader revision, or lens is validated.
- Host tests validate deterministic C state machines and safety invariants only; they do not prove camera ABI compatibility, optical focus accuracy, or DryOS interrupt scheduling.
- ARM compilation and `Will load on: 600D` prove build-time symbol resolution only.
- `lens_focus()` returning success proves API acceptance, not guaranteed optical displacement on uncalibrated lenses.

## Focus & Lens Behavior (EF 50mm f/1.8 STM)

- **Step Sizes:** Physical logs (`SMTH000..069`) show **Step Size 2** (~`78–80 ms` median across 12,931 calls) and **Step Size 3** (~`351–352 ms` median across 2,165 calls) moving the EF 50mm f/1.8 STM. **Step Size 1** did not reliably move the lens in recorded tests and is excluded from automated AF.
- **Asymmetric Reversal Jump:** On the EF 50mm f/1.8 STM, reversing direction after an overshoot can jump farther than the forward step. SmoothAF mitigates this with `Peak Tolerance %`, post-`BRACKET` continuation, and a single forward re-approach (`reapproach_active`), though extreme shallow-DoF scenes (e.g., f/1.8 side-profile with high-contrast glasses against a plain wall) can still lock onto higher-contrast edges.
- **Severe Defocus & Flat Curves:** Very low-contrast, flat-wall, or dimly lit scenes can hit `SEARCH_LIMIT` or `WAIT SCENE` until `Far Focus` triggers (`1x..3x` `Far Flat Retry`) or contrast changes.
- **No Face Detection:** `Learn Background` and ROI selection use contrast/luminance grids (`SAD` / `Laplacian` + 9×7 background matching), not face or eye detection. Large dark foreground objects (e.g., a chair) can compete with the subject if not excluded or centered.

## Movie, Continuous Modes & Unload Safety

- `ACTIVE` and `ACTIVE CONTINUOUS` remain experimental, bounded paths; they can still hunt, pause, or exhaust acquisition budgets under challenging lighting or motion.
- Movie Active is restricted by source gates to normal H.264 recording (`RAW`/custom recording and competing Canon focus controllers remain blocked). Movie Dry Run is read-only.
- **Cooperative STOP:** `STOP` cannot interrupt an in-flight synchronous `lens_focus(wait=1)` call until the Canon driver returns.
- **Module Unload Hazard:** The Magic Lantern Legacy loader provides no general task join/kill guarantee. Never unload or reload `smoothaf.mo` while a task is active.

## Logging & Diagnostics

- `Auto Save` and `Save RAM Log` write to `ML/LOGS/SMTHnnn.LOG` via a separate consumer task; if the RAM ring saturates under high event rates, `DROP` counters record lost events while reserving terminal `EPISODE_END` / `SESSION_END` slots.
- `(SIMULATION)` rows in host test output are deterministic host traces, not physical camera telemetry.
