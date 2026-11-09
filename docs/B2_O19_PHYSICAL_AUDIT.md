# B2-O19 physical log audit

## Scope and integrity

This report decodes the captures using the fixed event and payload contracts in `src/smoothaf_logger.h` and the producer mappings in `src/smoothaf.c`. It is descriptive evidence only; the logs do not serialize build identity or prove installation/runtime provenance.

- `logs\SMTH015.LOG`: 262099 bytes, 4772 lines, SHA-256 `0712965ff82755bc0e1e07a0ccc5d66ec8052b344035d1c18cfcea77a3fa22a2`, final LF `True`, parse errors `0`
- `logs\SMTH016.LOG`: 262113 bytes, 4955 lines, SHA-256 `db83ae029f9ab39989b99daf1d2bd2049b6885627b6e509039edee42e9c41ff5`, final LF `True`, parse errors `0`
- `logs\SMTH017.LOG`: 262124 bytes, 4906 lines, SHA-256 `59ae8864c5ca4b683fb6be263c8b93d29f264054680a19e254604bedc9f8f323`, final LF `True`, parse errors `0`
- `logs\SMTH018.LOG`: 31764 bytes, 551 lines, SHA-256 `e2d44b153f06cf508888f3034230ef3479766cf36d36949b61810497e0539814`, final LF `True`, parse errors `0`

Operator context claims build `eb0c01eac07a-600D.102-obs-on`; that claim is not independently encoded in these TSV records.

## Decoded totals

- Records: **15184**; COMMAND: **352**; EPISODE_START/END: **63/63**; ADAPTIVE_V1: **242**.
- COMMAND steps: `{1: 33, 2: 282, 3: 37}`.
- COMMAND_ORIGIN: `{'2': {'name': 'AUTO_PROBE', 'count': 228}, '5': {'name': 'OTHER', 'count': 124}}`.
- COMMAND_ORIGIN API return values are `[1]`; accepted API returns do not prove optical displacement, requested position, or focus quality.

## Adaptive enablement conclusion

The corrected reconstruction identifies **63 Current Vlog episode starts** and **242 `ADAPTIVE_V1` lifecycle records**, including **192 enabled** records and **50 disabled** records. This supports the selected Current Vlog/Adaptive presentation, but does not prove camera installation, build provenance, independent pixel-frame novelty, optical displacement, or focus quality.

Adaptive lifecycle records are a separate snapshot namespace. They must not be joined to AF episode IDs or `OBS_SNAPSHOT_V1` wire IDs by numeric equality.

## Outcomes and bounded behavior

- EPISODE_END results: `IMPROVED=11`, `WORSE=28`, `UNCERTAIN=17`, `TIMEOUT=1`, `BLOCKED=1`, `NO_IMPROVEMENT=3`, `CANCELLED=2`.
- No LIMIT record is present in this capture set; bounded behavior is instead visible through terminal outcomes and lifecycle snapshots.
- Command traces show repeated direction reversals and accepted API commands. They are capture evidence, but do not independently establish optical displacement or focus quality.

## Command timing and cadence

- Lens duration by physical step: `{'1': {'count': 33, 'median': 50, 'min': 35, 'max': 99}, '2': {'count': 282, 'median': 111.0, 'min': 65, 'max': 220}, '3': {'count': 37, 'median': 322, 'min': 314, 'max': 382}}`.
- MEASUREMENT timestamp deltas: min `50` ms, median `62` ms, max `191497` ms. These are effective record intervals, not guaranteed independent LiveView-frame intervals.
- OBS_SNAPSHOT_V1 records: `11836`; same-timestamp adjacent snapshot pairs: `3794`. No frame novelty is proven: metadata snapshots and polling cadence cannot establish independent pixel frames.

## MOVIE_GATE_REJECT

The capture set includes **2 records**. These are lifecycle/safety rejections, not evidence that REC-OFF movement must be blocked:

- `D1_OWNER | TASK_LIFECYCLE` (MONITOR_ACTIVE) while origin `REC_EDGE` was observed; compact state `56183`.
- `CANCEL` (CANCEL) while origin `REC_EDGE` was observed; compact state `119`.

The retained safety gates remain required. The capture does not independently validate installation or optical behavior of the newly authorized Movie standby/REC-OFF path.

## GO/NO-GO

**NO-GO for installation, optical-focus, or independent-frame claims.** The logs support the decoded Current Vlog/Adaptive lifecycle presentation only. A controlled follow-up must independently verify the build, camera installation, scene, and focus outcome while retaining STOP/Enable OFF safety, serial lens access, cooldown, and Movie gates.

## Coarse interval inference (not phase decomposition)

`COMMAND` is timestamped at lens return. For adjacent commands, `gap - next_lens_ms` estimates the pre-next-command interval. Subtracting only the nominal successful-command cooldown of 80 ms and configured settle produces a mixed residual containing scheduler wake-up, monitor cadence, measurement/processing, decision, logging, and unmodeled wait.

Exact cooldown elapsed time, decision duration, scheduler sleep, and non-overlapping sample wait are not serialized. `COMMAND.payload[5]` is zero in production, so it cannot allocate this residual. Do not remove cooldown, settle, scheduler sleep, Movie gates, STOP, or Enable behavior based on this mixed residual alone.