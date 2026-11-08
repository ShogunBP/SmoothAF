# B2-O12.1 Menu audit and traceability

## Approved root

The production root is exactly:

1. `Enable`
2. `AF Controller`
3. `AF Mode`
4. `Autofocus`
5. `Timing`
6. `Focus Tests`
7. `Logger / FIO`
8. `Diagnostics`

`SmoothAF Runtime` remains a temporary, flat, read-only menu during initialization. It contains the existing 12 initialization entries and is removed after successful initialization. `Diagnostics > Runtime Diagnostics` retains all 26 production runtime entries.

## Controller presentation layer

`AF Controller` is not a new persisted enum. It translates the existing persisted values:

| Displayed state | `smoothaf.vlog_algorithm` | Effective Adaptive Stages |
|---|---:|---:|
| Adaptive | Current Vlog | ON |
| Classic Vlog | Current Vlog | OFF |
| Legacy HC | Legacy HC | not applicable |
| Adaptive HC | Adaptive HC | not applicable |
| Normal AF | Normal AF | not applicable |

The persisted keys `smoothaf.vlog_algorithm`, `smoothaf.vlog_algorithm_pending`, and `smoothaf.adaptive_stages` remain unchanged. Active and pending controller values are applied only through the existing episode-boundary seam. A selected state may therefore be shown as `PENDING` while the effective state continues to describe the current episode.

The `Adaptive Stages` edit entry was removed from the user interface only. Its flag, code path, persistence declaration, and tests remain.

## Final tree

- `Autofocus`
  - Monitoring
  - Start AF Episode
  - AF Direction
  - AF Metric
  - AF CMD Limit
  - Adaptive Settings
    - Adaptive Status
    - Adaptive Budget
    - Extreme Travel
    - Medium Step
    - Fine Step
    - Far Focus Recovery
    - Budget Status
    - Stage / Step Status
  - Non-Adaptive Settings
    - Alternative Controller
    - Vlog Step
    - Controller Status
  - Session State
  - AF State
  - EP Result
  - EP Lifecycle
  - No-EP Cancels
- `Timing`
  - Monitor Interval
  - Configured Interval
  - Post-Move Settle
  - Actual Interval
  - Processing Duration
  - Average Duration
  - Maximum Duration
- `Focus Tests`
  - Measure
  - Measure Result
  - D1 Collect
  - D1 Cadence
  - D1 Status
  - Focus Step
  - Manual Direction
  - Focus Test
    - Start Focus Test
    - Test Controller
    - Test Metric
    - Test Step
    - Test Direction
    - Test Status
    - Test Result
    - AUTO Result
    - AUTO Commands
    - AUTO Reversals
    - AUTO Scores
    - AUTO Deltas
    - Test Duration
    - Test Commands
    - Best Score
    - Best Logical Position
- `Logger / FIO`
  - Persistent Logger
  - Logger FIO Enable
  - Debug Logging
  - Logger Max File KB
  - Logger Max Files
  - Logger Status
  - RAM Log Viewer
  - Episode History
- `Diagnostics`
  - Status
  - STOP
  - Build Info
  - AF Performance
  - Monitor Performance
  - Algorithm Performance
  - Runtime Diagnostics

## Traceability inventory

The implementation preserves the source inventory rather than silently deleting capabilities:

| Original capability group | New location | Contract/callback treatment |
|---|---|---|
| Enable | Root > Enable | `smoothaf_enable_select`; volatile OFF at init |
| Vlog Monitor / Monitoring | Autofocus > Monitoring | `smoothaf_monitor_toggle_select`; independent from Enable |
| Start New AF Episode | Autofocus > Start AF Episode | `smoothaf_vlog_af_episode_select` |
| Vlog AF Mode | Root > AF Mode | same four choices and `smoothaf.vlog_af_mode` |
| AF Algorithm | Root > AF Controller | five-state presentation over legacy algorithm + flag |
| AF Direction | Autofocus > AF Direction | AUTO/A/B and migration unchanged |
| Vlog Metric | Autofocus > AF Metric | SAD/Laplacian |
| AF CMD Limit | Autofocus > AF CMD Limit | `smoothaf.vlog_episode_limit`, range and budget contract unchanged |
| Adaptive Stages | no editable entry | flag, logic, persistence, tests retained |
| Adaptive parameters and Far Focus Recovery | Autofocus > Adaptive Settings | existing values/callback behavior; inactive state shown |
| Vlog Step | Autofocus > Non-Adaptive Settings > Vlog Step | shown `NOT USED` for Adaptive |
| Sample Int | Timing > Monitor Interval | six historical indices unchanged; normalized value is also read-only under Configured Interval |
| Post-Move Settle | Timing > Post-Move Settle | three historical indices and 80 ms cooldown unchanged |
| EP Lifecycle / No-EP Cancels | Autofocus > lifecycle status | existing cancellation/publication diagnostics retained |
| Measure/D1/Focus Step | Focus Tests | stationary/manual actions and gates unchanged |
| Focus Test | Focus Tests > Focus Test | `Test Controller`; Legacy HC/Adaptive HC/Normal AF only |
| Logger/FIO controls | Logger / FIO | existing callbacks and file/ring contracts unchanged |
| RAM log navigation | Logger / FIO > RAM Log Viewer | existing page/entry/navigation callbacks |
| Episode history | Logger / FIO > Episode History | existing summary/navigation callbacks |
| Status/STOP/Build Info | Diagnostics | existing callbacks |
| AF, Monitor, Algorithm performance | Diagnostics submenus | existing read-only diagnostic callbacks |
| Runtime Diagnostics | Diagnostics > Runtime Diagnostics | all 26 entries retained |
| Temporary runtime init | `SmoothAF Runtime` | all 12 entries and registration/removal lifecycle retained |

The implementation distinguishes three kinds of entries: operational capabilities (actions and editable settings), navigation nodes (grouping submenus), and derived indicators (read-only status/performance values). The current source contains 161 named menu entries in total; this is not intended to equal the historical 145-capability inventory because navigation and derived indicators are counted in the source tree as well. Preservation is therefore established by the capability/callback table above and by the runtime/menu tests, not by raw entry-count equality.

The source declares 29 `CONFIG_INT` keys and registers all 29 in `MODULE_CONFIGS_START()`, including `smoothaf_vlog_af_mode`. No new five-value persisted configuration key was added. The original persisted names, defaults, and historical algorithm values remain unchanged.

## Safety and compatibility notes

- Monitoring is not stopped by `Enable=OFF`; physical movement remains gated by Enable and the existing technical gates. `STOP` separately requests cancellation and monitor-task shutdown.
- `Enable=OFF` invalidates the current authorization generation; a later `Enable=ON` cannot revive that episode. A new episode must be armed after the terminal boundary.
- Controller changes do not rewrite an armed episode. Adaptive and Classic Vlog transitions use the same safe-boundary mechanism and are applied after terminal publication.
- Preferences are not reset when moving between controllers. Adaptive Stages is effective only for Current Vlog and is never applied to the three historical alternative algorithms.
- Logger/FIO formats, rotation, RAM ring behavior, persistence keys, thresholds, budgets, stages, cooldown, settle, scheduler, STOP, cancellation, and lens-call gates are unchanged.
