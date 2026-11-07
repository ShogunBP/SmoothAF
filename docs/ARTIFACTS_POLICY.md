# SmoothAF artifacts policy

**Status:** mandatory repository contract

This policy is the single source of truth for the local `artifacts/` directory. It applies to humans, agents, build scripts, benchmark tools, report generators, and CI jobs. Read it before generating or moving any artifact.

## Official structure

```text
artifacts/
├── versions/      # identified version modules and their metadata
├── experimental/  # experimental builds, grouped by stage and commit
├── backups/       # historical snapshots and backups
├── reports/       # JSON, CSV, benchmarks, and diagnostic reports
├── releases/      # hash-addressed artifacts intended for publication
├── arm-verify/    # fixed technical output of ARM verification
└── README.md
```

The root may contain only the authorized directories above, `README.md`, and explicitly approved technical essentials such as `.gitkeep`. A `.mo`, `.bak`, `.backup`, `.json`, or `.csv` must never be created directly in the root.

`artifacts/` is not a generic temporary directory. Compiler intermediates belong in the build staging directory or the operating system temporary directory. Temporary files must not be retained in the permanent artifact tree unless they are classified and documented.

## Placement rules

- **Versions:** use `versions/v<major>.<minor>/`. A primary module is named `smoothaf.mo` and is accompanied by `ARTIFACT_METADATA.md` containing Build ID, commit, target, OBS state, size, SHA-256, and validation status.
- **Experimental:** use `experimental/<stage-or-commit>/`. Keep experimental output separate from named versions and releases. Include a manifest, `ARTIFACT_METADATA.md`, or an explicit build-ID header for provenance. Dirty builds must say `dirty` and `non-installable` in their provenance.
- **Backups:** use `backups/<version-or-source>/`. Preserve original filenames where possible. Never overwrite a historical file and never promote a backup to a release.
- **Reports:** use `reports/<kind>/` for JSON, CSV, benchmark output, and diagnostics. Report generators must default to a report subdirectory.
- **Releases:** use `releases/smoothaf-<sha256>/` only for artifacts that have passed the distribution process. Each release module must have `SHA256.txt`. Experimental and dirty builds are not releases.
- **ARM verification:** use `arm-verify/` for the fixed technical output of `build-smoothaf.ps1 -ArmVerify`. This is verification evidence, not a public release and not camera-installation authorization. The fixed output is intentionally separate from `experimental/`.

Names must make version, commit, stage, or source clear where that information is known. Unknown metadata must be recorded as `unknown`; it must not be invented.

## Agent and tool contract

Before generating a build, benchmark, backup, report, or diagnostic:

1. Read this document.
2. Select the destination category and final subdirectory.
3. Use a provenance-aware filename or metadata file.
4. Preserve existing historical files; choose a new path rather than overwriting them.
5. Run `python -B tools/validate_artifacts.py` before handing off the work.

Do not add a new root category without updating this policy and the validator. Do not mix official versions with experiments. Do not use `artifacts/` for disposable compiler output. Every relevant build must record its source commit, Build ID, target, configuration, size, hash, and validation status.

## Automatic enforcement

`tools/validate_artifacts.py` is read-only: it reports violations and never moves or deletes anything. It rejects unauthorized root files and categories, checks report and backup placement, checks module placement, validates required metadata when present/applicable, verifies release checksum manifests, and scans repository text for retired artifact paths. Historical inventories and path maps under `docs/dev/` are excluded from the retired-path scan because they intentionally record original locations. It exits non-zero on any violation and prints the offending path plus a recommended destination or correction.

The validator is invoked by:

- `build-smoothaf.ps1 -TestOnly`;
- `build-smoothaf.ps1 -ArmVerify`;
- normal and distribution builds;
- the artifact-policy tests in `tests/test_artifacts_policy.py`.

Run it directly when reviewing an artifact tree:

```powershell
python -B tools/validate_artifacts.py
```

No automatic repair is performed. A violation must be corrected deliberately, with hashes and provenance checked before any move.

## Compatibility and history

Historical path maps and inventories under ignored `docs/dev/` remain records of the reorganization and are not build destinations. Existing release staging remains under `artifacts/releases/`. Legacy source trees, `600D_102.SYM`, and autofocus code are outside this policy and must not be changed by artifact validation.
