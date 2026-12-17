# SmoothAF artifacts policy

**Status:** mandatory repository contract

This policy is the single source of truth for the `artifacts/` directory. It applies to humans, agents, build scripts, benchmark tools, report generators, and CI jobs. Read it before generating or moving any artifact.

## Official structure

```text
artifacts/
├── VERSION        # current major version integer (0, 1, 2, ...) — tracked in Git
├── versions/      # final authorized versions (v1.0/, v2.0/, ...) — tracked in Git
├── releases/      # sequential local builds (v0.01/, v0.02/, ..., v1.01/) — local only
├── reports/       # JSON, CSV, benchmarks, and diagnostic reports — local only
├── archive/       # frozen historical artifacts preserved byte-for-byte — local only
└── README.md
```

The root may contain only the authorized directories above, `VERSION`, `README.md`, and `.gitkeep`. A `.mo`, `.bak`, `.backup`, `.json`, `.csv`, or archive file must never be created directly in the root.

`artifacts/` is not a generic temporary directory. Compiler intermediates belong in the build staging directory or the operating system temporary directory. Temporary files must not be retained in the permanent artifact tree unless they are classified and documented.

## Placement rules

- **`VERSION`:** plain text file at `artifacts/VERSION` containing a single non-negative integer (`0`, `1`, `2`, ...) representing the current major version base for sequential releases.
- **Versions (`versions/v<major>.0/` with `major >= 1`):** final authorized versions tracked in Git, created only via explicit authorization (`build-smoothaf.ps1 -PromoteVersion`). Each version directory must contain `smoothaf.mo`, `SHA256.txt`, and `ARTIFACT_METADATA.md` (`Build ID`, `Commit`, `Target`, `OBS`, `Size`, `SHA-256`, `Status`). Existing version directories must never be overwritten, and dirty builds are forbidden.
- **Releases (`releases/v<major>.<seq>/` with `seq >= 01`, at least 2 digits):** sequential local builds automatically numbered from `artifacts/VERSION` (e.g., `v0.01/`, `v0.02/` when `VERSION=0`; `v2.01/`, `v2.02/` when `VERSION=2`). Each release directory must contain `smoothaf.mo`, `SHA256.txt`, and `ARTIFACT_METADATA.md`. Existing release directories must never be overwritten.
- **Reports (`reports/<kind>/`):** JSON, CSV, benchmark output, and diagnostics. Report generators must default to a report subdirectory. `.mo` modules must never be placed under `reports/`.
- **Archive (`archive/`):** frozen historical snapshots preserved byte-for-byte (including `archive/legacy-pre-v1/`). Not a build destination and exempt from new build naming rules. Never overwrite or delete historical files.

Names must make version, commit, stage, or source clear where that information is known. Unknown metadata must be recorded as `unknown`; it must not be invented.

## Agent and tool contract

Before generating a build, benchmark, backup, report, or diagnostic:

1. Read this document.
2. Select the destination category and final subdirectory.
3. Use a provenance-aware filename or metadata file.
4. Preserve existing historical files; choose a new path rather than overwriting them.
5. Run `python -B tools/validate_artifacts.py` before handing off the work.

Do not add a new root category without updating this policy and the validator. Do not mix final versions with sequential releases. Do not use `artifacts/` for disposable compiler output. Every relevant build must record its source commit, Build ID, target, configuration, size, hash, and validation status.

## Automatic enforcement

`tools/validate_artifacts.py` is read-only: it reports violations and never moves or deletes anything. It rejects unauthorized root files and categories, validates `VERSION`, checks `versions/` and `releases/` naming, metadata, and `SHA256.txt` manifests, checks report placement, and scans repository text for retired artifact paths. Historical inventories and path maps under `docs/dev/` are excluded from the retired-path scan because they intentionally record original locations. It exits non-zero on any violation and prints the offending path plus a recommended destination or correction.

The validator is invoked by:

- `build-smoothaf.ps1 -TestOnly`;
- `build-smoothaf.ps1 -ArmVerify`;
- `build-smoothaf.ps1 -PromoteVersion`;
- normal and `-Release` builds;
- the artifact-policy tests in `tests/test_artifacts_policy.py`.

Run it directly when reviewing an artifact tree:

```powershell
python -B tools/validate_artifacts.py
```

No automatic repair is performed. A violation must be corrected deliberately, with hashes and provenance checked before any move.

## Compatibility and history

Historical path maps and inventories under ignored `docs/dev/` remain records of the reorganization and are not build destinations. Legacy source trees, `600D_102.SYM`, and autofocus code are outside this policy and must not be changed by artifact validation.
