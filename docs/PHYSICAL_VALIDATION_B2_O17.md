# SmoothAF V2 — B2-O17 physical validation protocol

**Status:** preparation only; no installation or camera execution authorized by this document  
**Baseline:** `8b5c09d542ef1f7185092076a7228cf76f58ddc0`  
**Target:** Canon EOS 600D / T3i, firmware `600D.102`  
**Legacy runtime:** Magic Lantern Legacy Lua Fix  
**Lens:** Canon EF 50mm f/1.8 STM

## 1. Scope and authorization boundary

B2-O17 prepares a progressive, manually controlled physical-validation protocol for
B2-O16. It does not modify production code, autofocus algorithms, episode flow,
or the LiveView overlay. It does not install, copy to an SD card, execute, or
control the camera.

Each phase has an independent result:

- **GO:** the phase passed its own checks and the next phase may be considered;
- **NO-GO:** stop physical work, preserve evidence, and investigate;
- **BLOCKED:** the phase could not be performed or evidence is incomplete.

A GO in one phase is not authorization for a later phase. Phase 5 requires a new
explicit approval after Phases 1–4. Phase 6 requires another explicit approval
after Phase 5. No automatic progression is permitted.

## 2. Approved artifact identity

Use only the following B2-O16 artifact for this protocol:

```text
Path:
C:\Users\guigu\.local\share\opencode\worktree\f7a625\b2-o16-arm-followup\artifacts\arm-verify\smoothaf.mo

Build ID:
8b5c09d542ef-600D.102-obs-on

Size:
165364 bytes

SHA-256:
d836fecaa36cb7a11196b7077cf7dafe9f1a7eb5ee1f11b745f46e91fefdd398

Source commit:
8b5c09d542ef1f7185092076a7228cf76f58ddc0
```

### 2.1 Local integrity evidence

The preparation checks confirmed:

- the exact artifact path exists;
- the recalculated size is `165364` bytes;
- the recalculated SHA-256 is
  `d836fecaa36cb7a11196b7077cf7dafe9f1a7eb5ee1f11b745f46e91fefdd398`;
- the embedded Build ID is `8b5c09d542ef-600D.102-obs-on`;
- the Build ID contains no `dirty` marker;
- the file is `ELF 32-bit LSB relocatable, ARM, EABI5`;
- dependency validation reports `Will load on: 600D`;
- artifact metadata identifies Canon `600D / 600D.102`, OBS-ON, and the same hash;
- `python -B tools/validate_artifacts.py` passes in the isolated artifact
  worktree.

This is build-time identity and dependency evidence only. It does not establish
runtime ABI compatibility, loader safety, physical lens behavior, or camera
stability.

### 2.2 Legacy and symbol provenance

The validated private build inputs are:

```text
Legacy root:
D:\Projetos\Community\SmoothAF\docs\references\magic-lantern-branch-lua_fix

Symbol source:
D:\Projetos\Community\SmoothAF\docs\references\magic-lantern-branch-lua_fix\600D_102.SYM

Symbol size:
36745 bytes

Symbol SHA-256:
82b945f3e12b7b3ba27f61175673fd95756260cd1fb09990a2c9091ef642711f
```

The Legacy tree contains the `platform\600D.102` target and the build copied the
private symbol source into temporary staging only. Neither the Legacy tree nor
the private symbol file may be copied to the SD card or committed to the
repository.

Do not substitute:

- the historical B2-O15.2 artifact;
- the main-workspace historical `artifacts\arm-verify\smoothaf.mo`;
- a module with a different Build ID or hash;
- a symbol table for another camera or firmware;
- a module rebuilt from a dirty checkout.

If any identity field differs, record **NO-GO** and stop before installation.

## 3. Manual pre-install checklist

The operator must complete and record every item before requesting installation
approval.

### Camera and power

- [ ] Canon EOS 600D/T3i is identified and firmware is confirmed as `600D.102`.
- [ ] Battery is sufficiently charged, or stable external power is available.
- [ ] A safe method exists to turn the camera off if the display or module
      behaves unexpectedly.
- [ ] The camera is on a stable surface and the lens can move without contact
      with people or objects.
- [ ] The operator can observe the camera directly throughout all physical tests.

### Card and recovery

- [ ] The SD card is known-good and has sufficient free space.
- [ ] A complete card backup has been made and verified before modification.
- [ ] The backup is stored separately from the card.
- [ ] The operator knows how to restore the previous card contents without
      deleting the backup.
- [ ] The operator will not remove the battery or card during recording, card
      writing, FIO activity, or an active lens command.

### Runtime and lens

- [ ] Magic Lantern Legacy Lua Fix is already functional on this camera.
- [ ] The Legacy revision/tree is recorded in the report.
- [ ] The Canon EF 50mm f/1.8 STM is mounted and recognized.
- [ ] LiveView can be entered and displayed normally.
- [ ] No competing autofocus, focus-stack, rack-focus, follow-focus, or similar
      automation is active.
- [ ] The test environment is stable and free of avoidable movement or power
      interruptions.

### Evidence preparation

- [ ] A copy of `docs/PHYSICAL_TEST_REPORT_TEMPLATE.md` is available for notes.
- [ ] The operator has a way to record screen/menu observations and timestamps.
- [ ] The operator has identified the relevant `SMTH*.LOG` files if logger/FIO
      is later authorized.
- [ ] All future approvals will be recorded separately; this document does not
      authorize Phase 5 or Phase 6.

## 4. Conservative recovery procedure

If initialization fails, the menu is absent, the display becomes unstable, or
unexpected behavior occurs:

1. Stop all user interaction with SmoothAF. Do not select Start AF, Focus Test,
   Focus Step, STOP repeatedly, or any other operational control.
2. Do not attempt a dynamic module unload or reload. The Legacy loader does not
   provide a general task/callback join or kill guarantee.
3. If no lens command, recording, card write, or FIO operation is visibly in
   progress, use the camera's normal power-off procedure and wait for a complete
   shutdown indication.
4. Do not remove the battery or SD card while recording, writing, or a lens
   command may still be active.
5. If the camera does not respond, follow the camera/Legacy recovery procedure
   already known to the operator; do not invent a forced-removal procedure for
   this module.
6. Preserve the card contents and all `SMTH*.LOG` files before attempting any
   restoration. Make a separate copy of the observed state and timestamps.
7. Restore the prior card backup only after the camera is fully off and only if
   the operator's established recovery procedure permits it.
8. Record the exact phase, configuration, Build ID, visible state, lens state,
   recording state, and any error text. Mark the phase **NO-GO**.
9. Do not continue to another phase until the cause has been reviewed and a new
   explicit approval has been issued.

A normal power cycle is not evidence that unload was safe. A task or callback
that remains active is an unload hazard.

## 5. Manual installation plan

Installation is a separate operator action and requires explicit approval after
Section 3 is complete and Section 2 has been rechecked.

1. With the camera powered off and the verified card backup available, open the
   existing Magic Lantern card structure.
2. Place **only** the approved file as:

   ```text
   ML/modules/smoothaf.mo
   ```

   Use the existing `ML/modules` directory. Do not rename the file, replace
   `AUTOEXEC.BIN`, alter Canon firmware files, replace other modules, or copy
   the Legacy source tree or private symbol table.
3. Eject or close the card using the operator's normal safe procedure. Do not
   remove it during any camera or card activity.
4. Boot the camera using the already functional Magic Lantern procedure.
5. Confirm that the Magic Lantern module loader reports the module as loaded,
   then open the SmoothAF menu.
6. Confirm the displayed Build ID is exactly:

   ```text
   8b5c09d542ef-600D.102-obs-on
   ```

7. If the module is absent, rejected, reports a different Build ID, or the
   SmoothAF menu is incomplete, stop and record **NO-GO**. Do not try a second
   artifact during the same incident.

The approved artifact is a technical verification build, not a public release
and not general-use authorization.

## 6. Phase 1 — loading and menus

**Initial state:**

- SmoothAF Enable `OFF`;
- Monitoring `OFF`;
- Overlay `OFF`;
- no Start AF request;
- no Focus Test, Focus Step, D1 collection, recording, or focus operation.

After loading and confirming the exact Build ID, inspect without initiating AF:

- [ ] initialization completes without a persistent freeze or crash;
- [ ] the main SmoothAF menu is present with its 11 top-level entries;
- [ ] all submenus can be opened and closed;
- [ ] AF Controller presents Smart AF, Classic AF, Legacy HC, Adaptive HC, and
      Normal AF;
- [ ] AF Operation presents AUTO and EPISODE;
- [ ] Smart AF and Classic AF are visible;
- [ ] Focus Tests is visible;
- [ ] Logger / FIO is visible;
- [ ] Diagnostics is visible;
- [ ] Diagnostics > LiveView Overlay is visible;
- [ ] no lens movement occurs;
- [ ] no unexpected card or FIO write occurs.

**Phase 1 GO:** all checks pass, exact Build ID remains visible, and no physical
or runtime anomaly is observed.  
**Phase 1 NO-GO:** any initialization failure, menu mismatch, Build ID mismatch,
unexpected movement, persistent stall, screen corruption, or unexplained write.

## 7. Phase 2 — overlay-only behavior

Keep Enable `OFF`, Monitoring `OFF`, and do not use Start AF or Focus Tests.

Record the initial preference before changing it.

- [ ] Overlay Enable is `OFF` on the first valid configuration load.
- [ ] Turning Overlay Enable `ON` displays the panel in the upper-right.
- [ ] Turning it `OFF` stops drawing and the panel is removed through the normal
      redraw path.
- [ ] Opening the Magic Lantern menu suppresses the panel.
- [ ] Closing the menu allows the panel to reappear when the gates are safe.
- [ ] The panel does not interfere with the left-side zoom/thumbnail region.
- [ ] Text remains inside the panel and is not visibly clipped.
- [ ] Disabling the overlay leaves no persistent visual residue.
- [ ] No movement, autofocus request, or command count is caused by overlay
      changes.
- [ ] No persistent freeze, abnormal latency, or material UI slowdown occurs.
- [ ] After all activity is ended and no operation is pending, a normal
      power-off/power-on cycle is used to check preference persistence.
- [ ] No dynamic unload/reload is attempted.

**Phase 2 GO:** overlay-only behavior passes and the preference is recorded as
persistent or non-persistent without any unexplained side effect.  
**Phase 2 NO-GO:** graphical corruption, residue, clipping that affects other UI,
movement, crash, serious slowdown, or unsafe unload behavior.

## 8. Phase 3 — passive Monitoring

Set Enable `OFF`. Monitoring may be turned `ON`; Overlay may remain `OFF` or be
turned `ON` after the phase starts.

- [ ] passive observations occur at the configured interval;
- [ ] observed interval and diagnostic values are recorded;
- [ ] AF state and Monitoring state remain understandable and coherent;
- [ ] the overlay, if enabled, updates without invalid or contradictory display;
- [ ] no lens movement occurs;
- [ ] no AF command is issued;
- [ ] no unexpected FIO/card write occurs.

Any unrequested lens movement is an immediate **NO-GO**. Do not continue to
collect additional observations after that event; preserve the state and logs.

## 9. Phase 4 — blocked paths without movement

Keep Enable `OFF`. Do not use physical Focus Tests or change Enable to `ON`.
Use only read-only menu inspection and the already available request controls,
while confirming that no physical command is accepted.

Verify and record:

- [ ] Start AF does not produce movement without authorization;
- [ ] AF Mode `OFF` blocks physical execution;
- [ ] DRY RUN produces no physical movement;
- [ ] Current Block identifies the applicable current impediment;
- [ ] Last EP Reason remains a terminal-history field and is not mistaken for
      the current block;
- [ ] STOP invalidates pending requests;
- [ ] Enable `OFF` does not resurrect a previous episode;
- [ ] the overlay, if enabled, reflects these states without causing commands.

Do not treat a displayed state transition as proof that no already accepted
synchronous lens command is still completing. If any path produces unexpected
movement, stop immediately and mark **NO-GO**.

## 10. Phase 5 — one minimum movement

**Not authorized by B2-O17 preparation. Requires a new explicit approval after
Phases 1–4 have independently passed.**

Prepare, but do not execute automatically, one controlled, minimum, reversible
movement using only the module control already validated by the operator.

Before approval, confirm:

- camera is stable and physically observed;
- no recording is active;
- LiveView is functioning;
- the STM lens is recognized;
- no prior anomaly remains unresolved;
- no command or episode is pending;
- Enable, mode, controller, and step are explicitly recorded;
- the operator understands that `lens_focus()` acceptance is not proof of
  physical displacement.

The approved execution should contain exactly one movement request, then stop
and record:

- direction and step;
- state immediately before and after;
- start/end timestamps and elapsed time;
- lens response;
- AF lens-call and result fields;
- overlay state, if enabled;
- all visible errors or anomalies.

Do not run repeated movements, an automatic search, recovery, or a second
attempt in the same authorization window.

## 11. Phase 6 — bounded AUTO/EPISODE and cancellation

**Not authorized by B2-O17 preparation. Requires separate approval after Phase 5.**

Prepare bounded tests for:

- EPISODE with manual Start AF;
- AUTO with Monitoring;
- Classic AF controller;
- Smart AF controller;
- blocked and restart behavior;
- STOP;
- Enable `OFF` during an active request;
- overlay state updates during those transitions.

Use strict limits for episode count, command budget, duration, and scene
complexity. Start with the smallest permitted case. Do not test STOP as a
guarantor of instantaneous physical halt: an already accepted synchronous
`lens_focus()` call may complete after STOP. Never interrupt power, remove the
battery/card, or induce a forced shutdown during a lens movement.

Stop after the first unexpected command, abnormal lens behavior, persistent
stall, repeated runtime error, recording/card anomaly, or unexplained display
state. Preserve the report and logs before any recovery action.

## 12. Immediate stop and NO-GO criteria

Declare immediate **NO-GO** for any of the following:

- movement without explicit authorization;
- concurrent or duplicate physical commands;
- persistent camera or module lockup;
- initialization or menu-load failure;
- Build ID, hash, target, or firmware mismatch;
- invalid graphics, screen corruption, or unsafe residue;
- unexpected lens noise, direction, or response;
- repeated runtime errors;
- evidence of an unintended SD/card write;
- active task/callback uncertainty during unload or reload;
- any unexplained behavior that cannot be classified from the current report.

After an anomaly, do not continue to the next phase. Preserve logs and describe
the exact observed state.

## 13. Evidence and reporting

Use `docs/PHYSICAL_TEST_REPORT_TEMPLATE.md` for every phase, including blocked
or aborted phases. Record the exact artifact identity again in every report.
Include associated `SMTH*.LOG` files only when they exist and their origin is
known. Never invent measurements, timings, camera results, or lens outcomes.

The report must distinguish:

- host evidence;
- ARM build/dependency evidence;
- physical camera evidence;
- simulation output.

Only the last category is simulation; it is never physical evidence.

## 14. Known limitations

- The pinned Legacy tree declares `bmp_enabled`, but the validated 600D symbol
  table does not provide a usable module-linkable `bmp_enabled` symbol. The
  implementation uses the documented `bmp_vram()` validity gate instead; this
  is a Legacy integration limitation, not proof that bitmap drawing is enabled.
- Overlay cleanup uses Legacy's asynchronous global `redraw()` path because no
  region-owned restore API is available. The module does not own the rest of the
  bitmap or claim exact compositor behavior.
- Callback/task quiescence and safe dynamic unload are not fully guaranteed by
  the Legacy loader. Do not unload or reload while any task or callback may be
  active.
- STOP invalidates future work but cannot guarantee instantaneous cancellation
  of a synchronous lens command already accepted by `lens_focus()`.
- Host tests and simulations do not reproduce DryOS scheduling, runtime ABI,
  VRAM ownership, cache/DMA behavior, lens mechanics, or camera safety.
- B2-O16 has no physical validation yet. ARM dependency resolution is not a
  physical approval and does not establish absence of crash, stall, or damage
  risk.

## 15. Current status and next authorization

**Preparation status:** protocol ready after documentation and artifact review.  
**Installation performed:** no.  
**Camera execution performed:** no.  
**Physical result:** BLOCKED pending operator action.  
**First phase eligible for explicit authorization:** Phase 1, but only after
completing the manual pre-install checklist, rechecking artifact identity, and
explicitly approving the manual SD installation described in Section 5.

No Phase 5 or Phase 6 authorization is implied.
