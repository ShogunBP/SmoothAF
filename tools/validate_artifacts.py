#!/usr/bin/env python3
"""Validate the permanent SmoothAF artifacts layout.

This checker is intentionally read-only. It reports violations and never moves,
deletes, or rewrites files.
"""
from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

AUTHORIZED_CATEGORIES = {
    "versions",
    "experimental",
    "backups",
    "reports",
    "releases",
    "arm-verify",
}
AUTHORIZED_ROOT_FILES = {"README.md", ".gitkeep"}
REPORT_SUFFIXES = {".json", ".csv"}
BACKUP_MARKERS = (".bak", ".backup", ".orig", ".old")
METADATA_FILE = "ARTIFACT_METADATA.md"
REQUIRED_METADATA_FIELDS = (
    "Build ID",
    "Commit",
    "Target",
    "OBS",
    "Size",
    "SHA-256",
    "Status",
)
STALE_REFERENCE_PATTERNS = (
    (re.compile(r"artifacts[\\/]v0\.[0-9]", re.IGNORECASE), "artifacts/versions/v<version>/"),
    (re.compile(r"artifacts[\\/]experimental[\\/]arm-verify", re.IGNORECASE), "artifacts/arm-verify/"),
    (re.compile(r"artifacts[\\/]b2-o5-diagnostic-d9efe064", re.IGNORECASE), "artifacts/experimental/b2-o5/"),
    (re.compile(r"artifacts[\\/]b2-o7f-63342c9", re.IGNORECASE), "artifacts/experimental/b2-o7/"),
)


@dataclass(frozen=True)
class Violation:
    path: str
    message: str
    recommendation: str

    def format(self) -> str:
        return f"ERROR: {self.path}: {self.message} Recommended: {self.recommendation}"


def _relative(path: Path, root: Path) -> str:
    return path.relative_to(root).as_posix()


def _files(path: Path) -> list[Path]:
    return [item for item in path.rglob("*") if item.is_file()]


def _has_module(directory: Path) -> bool:
    return any(item.is_file() and item.suffix.lower() == ".mo" for item in directory.rglob("*"))


def _metadata_candidates(directory: Path) -> list[Path]:
    candidates = [directory / METADATA_FILE]
    candidates.extend(sorted(directory.glob("MANIFEST*.md")))
    candidates.append(directory / "smoothaf_build_id.h")
    return [candidate for candidate in candidates if candidate.is_file()]


def _validate_metadata(directory: Path, artifact: Path, violations: list[Violation], root: Path) -> None:
    metadata = directory / METADATA_FILE
    if metadata.is_file():
        text = metadata.read_text(encoding="utf-8", errors="replace")
        for field in REQUIRED_METADATA_FIELDS:
            if not re.search(rf"(?:^|\n).*{re.escape(field)}\s*[:|]", text, re.IGNORECASE):
                violations.append(
                    Violation(
                        _relative(metadata, root),
                        f"metadata is missing the required field '{field}'",
                        f"add '{field}: <value-or-unknown>' without changing the module",
                    )
                )
        size_match = re.search(r"Size\s*[:|]\s*`?([0-9]+)", text, re.IGNORECASE)
        if size_match and int(size_match.group(1)) != artifact.stat().st_size:
            violations.append(
                Violation(
                    _relative(metadata, root),
                    f"metadata size {size_match.group(1)} does not match {artifact.stat().st_size}",
                    "regenerate metadata from the existing module",
                )
            )
        sha_match = re.search(r"SHA-256\s*[:|]\s*`?([0-9a-f]{64})", text, re.IGNORECASE)
        if sha_match:
            import hashlib

            actual = hashlib.sha256(artifact.read_bytes()).hexdigest()
            if sha_match.group(1).lower() != actual:
                violations.append(
                    Violation(
                        _relative(metadata, root),
                        "metadata SHA-256 does not match the module",
                        "regenerate metadata from the existing module",
                    )
                )
        return

    if _metadata_candidates(directory):
        return
    violations.append(
        Violation(
            _relative(artifact, root),
            "build has no provenance metadata",
            f"add {METADATA_FILE} beside the module, or preserve a manifest/build-id header",
        )
    )


def _validate_references(repo_root: Path, violations: list[Violation]) -> None:
    excluded = {".git", ".claude", "artifacts", "docs/dev", "tools"}
    text_suffixes = {
        ".md", ".rst", ".txt", ".ps1", ".py", ".sh", ".bat", ".cmd",
        ".yml", ".yaml", ".toml", ".json", ".csv", ".c", ".h", ".mk",
    }
    for path in repo_root.rglob("*"):
        if not path.is_file() or path.suffix.lower() not in text_suffixes:
            continue
        try:
            relative_parts = path.relative_to(repo_root).parts
        except ValueError:
            continue
        if relative_parts[:2] == ("docs", "dev") or any(part in excluded for part in relative_parts):
            continue
        text = path.read_text(encoding="utf-8", errors="ignore")
        for pattern, recommendation in STALE_REFERENCE_PATTERNS:
            if pattern.search(text):
                violations.append(
                    Violation(
                        _relative(path, repo_root),
                        f"reference uses a retired artifacts path ({pattern.pattern})",
                        recommendation,
                    )
                )


def validate_artifacts(artifacts_root: Path, repo_root: Path | None = None) -> list[Violation]:
    """Return all layout violations without changing the filesystem."""
    artifacts_root = artifacts_root.resolve()
    violations: list[Violation] = []
    if not artifacts_root.is_dir():
        return [Violation(str(artifacts_root), "artifacts directory does not exist", "create the authorized artifacts root")]

    for item in artifacts_root.iterdir():
        if item.is_file() and item.name not in AUTHORIZED_ROOT_FILES:
            violations.append(
                Violation(
                    _relative(item, artifacts_root),
                    "file is not authorized at the artifacts root",
                    "place it under versions/, experimental/, backups/, reports/, releases/, or arm-verify/",
                )
            )
        elif item.is_dir() and item.name not in AUTHORIZED_CATEGORIES:
            violations.append(
                Violation(
                    _relative(item, artifacts_root),
                    "unknown artifacts category",
                    "use an authorized category or update docs/ARTIFACTS_POLICY.md first",
                )
            )

    for path in _files(artifacts_root):
        relative = path.relative_to(artifacts_root)
        parts = relative.parts
        category = parts[0] if parts else ""
        suffix = path.suffix.lower()
        if suffix in REPORT_SUFFIXES and category != "reports":
            violations.append(
                Violation(
                    _relative(path, artifacts_root),
                    f"{suffix} report is outside reports/",
                    "move reports to reports/<kind>/",
                )
            )
        if any(path.name.lower().endswith(marker) for marker in BACKUP_MARKERS) and category != "backups":
            violations.append(
                Violation(
                    _relative(path, artifacts_root),
                    "backup-looking file is outside backups/",
                    "move historical copies to backups/<version-or-source>/",
                )
            )
        if suffix == ".mo":
            if category == "versions" and (len(parts) < 3 or not re.fullmatch(r"v[0-9]+(?:\.[0-9]+)+", parts[1])):
                violations.append(
                    Violation(_relative(path, artifacts_root), "version module is not under versions/<version>/", "use versions/v<major>.<minor>/")
                )
            elif category == "experimental" and len(parts) < 3:
                violations.append(
                    Violation(_relative(path, artifacts_root), "experimental module lacks an experiment stage", "use experimental/<stage-or-commit>/")
                )
            elif category == "reports":
                violations.append(
                    Violation(_relative(path, artifacts_root), "module is in the reports category", "place modules under versions/, experimental/, backups/, releases/, or arm-verify/")
                )

    for directory in sorted((artifacts_root / "versions").glob("*") if (artifacts_root / "versions").is_dir() else []):
        if directory.is_dir():
            modules = [item for item in directory.rglob("*.mo") if item.is_file()]
            for module in modules:
                _validate_metadata(directory, module, violations, artifacts_root)
    arm_root = artifacts_root / "arm-verify"
    if arm_root.is_dir():
        for module in arm_root.rglob("*.mo"):
            _validate_metadata(arm_root, module, violations, artifacts_root)
    experimental_root = artifacts_root / "experimental"
    if experimental_root.is_dir():
        for stage in sorted(item for item in experimental_root.iterdir() if item.is_dir()):
            modules = [item for item in stage.rglob("*.mo") if item.is_file()]
            if modules and not _metadata_candidates(stage):
                violations.append(
                    Violation(
                        _relative(stage, artifacts_root),
                        "experimental build has no provenance metadata",
                        f"add {METADATA_FILE}, MANIFEST*.md, or smoothaf_build_id.h beside the build",
                    )
                )

    releases_root = artifacts_root / "releases"
    if releases_root.is_dir():
        for release in sorted(item for item in releases_root.iterdir() if item.is_dir()):
            if any(item.suffix.lower() == ".mo" for item in release.iterdir() if item.is_file()) and not (release / "SHA256.txt").is_file():
                violations.append(
                    Violation(_relative(release, artifacts_root), "release module has no SHA256.txt", "generate the release checksum manifest")
                )

    if repo_root is not None:
        _validate_references(repo_root.resolve(), violations)
    return violations


def main(argv: Iterable[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Validate the SmoothAF artifacts policy")
    parser.add_argument("--artifacts-root", type=Path, default=None)
    parser.add_argument("--repo-root", type=Path, default=None)
    args = parser.parse_args(list(argv) if argv is not None else None)
    repo_root = (args.repo_root or Path(__file__).resolve().parents[1]).resolve()
    artifacts_root = (args.artifacts_root or repo_root / "artifacts").resolve()
    violations = validate_artifacts(artifacts_root, repo_root)
    if violations:
        for violation in violations:
            print(violation.format(), file=sys.stderr)
        print(f"Artifacts policy: FAIL ({len(violations)} violation(s))", file=sys.stderr)
        return 1
    print("Artifacts policy: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
