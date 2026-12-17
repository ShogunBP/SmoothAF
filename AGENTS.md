# Agent instructions

Before creating, moving, or validating any build, benchmark, backup, diagnostic, JSON, CSV, or release artifact, read [`docs/ARTIFACTS_POLICY.md`](docs/ARTIFACTS_POLICY.md).

Use the policy's authorized destination before generating output, preserve historical files without overwriting them, record provenance for relevant builds, and run `python -B tools/validate_artifacts.py` before handoff. The validator is mandatory and read-only; do not repair violations by automatic deletion or movement. Do not add an artifacts root category without updating the policy and validator.
