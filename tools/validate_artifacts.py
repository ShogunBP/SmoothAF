#!/usr/bin/env python3
"""Validate the permanent SmoothAF artifacts layout.

This checker is intentionally read-only. It reports violations and never moves,
deletes, or rewrites files.
"""
from __future__ import annotations

import argparse
import hashlib
import re
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

AUTHORIZED_CATEGORIES = {
    "versions",
    "releases",
    "reports",
    "archive",
}
AUTHORIZED_ROOT_FILES = {"README.md", ".gitkeep", "VERSION"}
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
VERSION_DIR_RE = re.compile(r"^v[1-9][0-9]*\.0$")
RELEASE_DIR_RE = re.compile(r"^v[0-9]+\.[0-9]{2,}$")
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


def _validate_version_file(artifacts_root: Path, violations: list[Violation]) -> None:
    version_file = artifacts_root / "VERSION"
    if not version_file.is_file():
        return
    text = version_file.read_text(encoding="utf-8", errors="replace").strip()
    if not re.fullmatch(r"[0-9]+", text):
        violations.append(
            Violation(
                _relative(version_file, artifacts_root),
                f"VERSION must contain a single non-negative integer, got {text!r}",
                "set artifacts/VERSION to a non-negative integer such as 0, 1, or 2",
            )
        )


def _validate_metadata(directory: Path, artifact: Path, violations: list[Violation], root: Path) -> None:
    metadata = directory / METADATA_FILE
    if not metadata.is_file():
        violations.append(
            Violation(
                _relative(artifact, root),
                "build has no ARTIFACT_METADATA.md",
                f"add {METADATA_FILE} beside the module",
            )
        )
        return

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
        actual = hashlib.sha256(artifact.read_bytes()).hexdigest()
        if sha_match.group(1).lower() != actual:
            violations.append(
                Violation(
                    _relative(metadata, root),
                    "metadata SHA-256 does not match the module",
                    "regenerate metadata from the existing module",
                )
            )


def _validate_sha256_file(directory: Path, artifact: Path, violations: list[Violation], root: Path) -> None:
    sha_file = directory / "SHA256.txt"
    if not sha_file.is_file():
        violations.append(
            Violation(
                _relative(directory, root),
                "build has no SHA256.txt",
                "generate the SHA256.txt checksum manifest",
            )
        )
        return

    text = sha_file.read_text(encoding="utf-8", errors="replace")
    match = re.search(r"([0-9a-fA-F]{64})", text)
    if not match:
        violations.append(
            Violation(
                _relative(sha_file, root),
                "SHA256.txt does not contain a valid 64-character hex digest",
                "regenerate SHA256.txt from the module",
            )
        )
        return

    actual = hashlib.sha256(artifact.read_bytes()).hexdigest()
    if match.group(1).lower() != actual:
        violations.append(
            Violation(
                _relative(sha_file, root),
                "SHA256.txt digest does not match the module",
                "regenerate SHA256.txt from the module",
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
                    "place it under versions/, releases/, reports/, or archive/",
                )
            )
        elif item.is_dir() and item.name not in AUTHORIZED_CATEGORIES:
            violations.append(
                Violation(
                    _relative(item, artifacts_root),
                    "unknown artifacts category",
                    "use an authorized category (versions, releases, reports, archive) or update docs/ARTIFACTS_POLICY.md first",
                )
            )

    _validate_version_file(artifacts_root, violations)

    for path in _files(artifacts_root):
        relative = path.relative_to(artifacts_root)
        parts = relative.parts
        category = parts[0] if parts else ""
        if category == "archive":
            continue
        suffix = path.suffix.lower()
        if suffix in REPORT_SUFFIXES and category != "reports":
            violations.append(
                Violation(
                    _relative(path, artifacts_root),
                    f"{suffix} report is outside reports/",
                    "move reports to reports/<kind>/",
                )
            )
        if any(path.name.lower().endswith(marker) for marker in BACKUP_MARKERS):
            violations.append(
                Violation(
                    _relative(path, artifacts_root),
                    "backup-looking file is outside archive/",
                    "move historical copies to archive/",
                )
            )
        if suffix == ".mo":
            if category == "versions" and (len(parts) != 3 or not VERSION_DIR_RE.fullmatch(parts[1]) or parts[2] != "smoothaf.mo"):
                violations.append(
                    Violation(
                        _relative(path, artifacts_root),
                        "version module is not under versions/v<major>.0/smoothaf.mo",
                        "use versions/v<major>.0/smoothaf.mo (major >= 1)",
                    )
                )
            elif category == "releases" and (len(parts) != 3 or not RELEASE_DIR_RE.fullmatch(parts[1]) or parts[2] != "smoothaf.mo"):
                violations.append(
                    Violation(
                        _relative(path, artifacts_root),
                        "release module is not under releases/v<major>.<seq>/smoothaf.mo",
                        "use releases/v<major>.<seq>/smoothaf.mo (e.g. v0.01, v2.01)",
                    )
                )
            elif category == "reports":
                violations.append(
                    Violation(
                        _relative(path, artifacts_root),
                        "module is in the reports category",
                        "place modules under versions/ or releases/",
                    )
                )

    versions_root = artifacts_root / "versions"
    if versions_root.is_dir():
        for directory in sorted(item for item in versions_root.iterdir() if item.is_dir()):
            if not VERSION_DIR_RE.fullmatch(directory.name):
                violations.append(
                    Violation(
                        _relative(directory, artifacts_root),
                        "version directory name does not match v<major>.0 (major >= 1)",
                        "use versions/v<major>.0/ (e.g. v1.0, v2.0)",
                    )
                )
                continue
            for module in sorted(directory.rglob("*.mo")):
                if module.is_file():
                    _validate_metadata(directory, module, violations, artifacts_root)
                    _validate_sha256_file(directory, module, violations, artifacts_root)

    releases_root = artifacts_root / "releases"
    if releases_root.is_dir():
        for directory in sorted(item for item in releases_root.iterdir() if item.is_dir()):
            if not RELEASE_DIR_RE.fullmatch(directory.name):
                violations.append(
                    Violation(
                        _relative(directory, artifacts_root),
                        "release directory name does not match v<major>.<seq> (e.g. v0.01, v2.01)",
                        "use releases/v<major>.<seq>/ with at least 2 sequence digits",
                    )
                )
                continue
            for module in sorted(directory.rglob("*.mo")):
                if module.is_file():
                    _validate_metadata(directory, module, violations, artifacts_root)
                    _validate_sha256_file(directory, module, violations, artifacts_root)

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
