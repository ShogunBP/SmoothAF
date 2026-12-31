# SmoothAF Installation Guide

SmoothAF is an experimental contrast autofocus module for **Magic Lantern Legacy Lua Fix**. It is not a replacement for Magic Lantern, its loader, Canon firmware, or your SD-card backups.

## Supported Validation Target

- **Camera:** Canon EOS 600D / Rebel T3i
- **Canon Firmware:** 1.0.2
- **Magic Lantern:** Legacy Lua Fix tree
- **Physically Tested Lens:** Canon EF 50mm f/1.8 STM

No compatibility claim is made for other camera bodies, firmware versions, Magic Lantern branches, lenses, or loader revisions.

## Before Installation

1. Make and verify a complete backup of your SD card.
2. Confirm that your camera, firmware (`1.0.2`), and Magic Lantern Legacy Lua Fix revision match the target above.
3. Obtain `smoothaf.mo` from the promoted release ([`artifacts/versions/v1.0/`](artifacts/versions/v1.0/ARTIFACT_METADATA.md)) or build a clean sequential release via `.\build-smoothaf.ps1 -Build`.
4. Verify the SHA-256 checksum before copying to the card:

```powershell
Get-FileHash .\smoothaf.mo -Algorithm SHA256
```

Promoted **`v1.0`** reference manifest:

```text
SHA256  bb5d11c0a3ed1d956343ac0d5eb6fcb4fa1278fc9644747b0b10f7300ce85091
SIZE    192108 bytes
BUILD   f7720686b95b-600D.102
```

If you built a newer local sequential release (e.g., `artifacts/releases/v1.xx/`), verify against that release's `SHA256.txt` and `ARTIFACT_METADATA.md`. Do not install a file with a mismatched hash.

## Manual Installation

With the camera powered off, copy the verified file to:

```text
ML/MODULES/smoothaf.mo
```

The repository and build scripts never write to an SD card automatically. Do not rename `smoothaf.mo` to another module name, and never replace `AUTOEXEC.BIN`, Canon firmware, or the Magic Lantern loader.

Boot the camera and confirm `smoothaf.mo` appears in the Magic Lantern module list. Loading must not move the lens, and `Enable` always resets to `OFF` at startup.

## First Checks & Safe Operation (Simple Menu)

1. Start in LiveView with recording stopped.
2. Confirm zero lens movement occurred on load and `Enable` is `OFF`.
3. Choose **Preset** (`Vlog`, `Subject`, `Movement`, or `Static`), **AF Profile** (`Stable`, `Balanced`, `Fast`, or `Cinematic`), and **Lighting** (`Normal` or `Low Light`).
4. Flip `Enable` to `ON`.
5. Press **Monitoring** once for passive contrast tracking (verifies score, `HOLD` behavior, and `Overlay` without moving the motor).
6. Press **Monitoring** a second time to arm autofocus (`AF ACTIVE`). Press a third time or select **STOP** to disarm.
7. Do not unload, reload, or replace the module while a task is active.

`ACTIVE` / `ACTIVE CONTINUOUS` and H.264 Movie tracking remain experimental bounded paths. RAW/custom recording and competing Canon AF modes (MF, Continuous AF, Follow/Rack/Stack Focus) remain blocked.

## STOP / PANIC and Emergency Recovery

Use the module's **STOP** entry to request cooperative cancellation. A synchronous `lens_focus(wait=1)` call already in flight may finish before the task exits.

Immediately stop testing and power the camera off if you observe unexpected lens activity, a task stall, recording corruption, abnormal heat, or a battery/card warning. Power off, remove `ML/MODULES/smoothaf.mo` using a computer or card reader, and boot without it.

## Reproducing the Build

Host tests and ARM builds require Docker Desktop, a compatible Magic Lantern Legacy Lua Fix checkout, and the private `600D_102.SYM` symbol file. See [Development](docs/DEVELOPMENT.md) for setup and staging details.
