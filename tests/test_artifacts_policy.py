#!/usr/bin/env python3
"""Regression tests for the permanent artifacts layout contract."""
from __future__ import annotations

import hashlib
import importlib.util
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MODULE_PATH = ROOT / "tools" / "validate_artifacts.py"
SPEC = importlib.util.spec_from_file_location("validate_artifacts", MODULE_PATH)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MODULE
assert SPEC.loader
SPEC.loader.exec_module(MODULE)


class ArtifactsPolicyTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp_dir = tempfile.TemporaryDirectory()
        self.root = Path(self.temp_dir.name) / "artifacts"
        self.root.mkdir()
        (self.root / "README.md").write_text("test\n", encoding="utf-8")
        (self.root / "VERSION").write_text("0\n", encoding="utf-8")

    def tearDown(self) -> None:
        self.temp_dir.cleanup()

    def violations(self):
        return MODULE.validate_artifacts(self.root)

    def _write_valid_module_dir(self, directory: Path) -> None:
        directory.mkdir(parents=True, exist_ok=True)
        module = directory / "smoothaf.mo"
        module.write_bytes(b"module")
        digest = hashlib.sha256(module.read_bytes()).hexdigest()
        (directory / "SHA256.txt").write_text(f"{digest}  smoothaf.mo\n", encoding="utf-8")
        (directory / "ARTIFACT_METADATA.md").write_text(
            "\n".join(
                [
                    "- Build ID: test-build",
                    "- Commit: abc123def456",
                    "- Target: 600D.102",
                    "- OBS: OFF",
                    f"- Size: {module.stat().st_size}",
                    f"- SHA-256: {digest}",
                    "- Status: host-validated",
                ]
            )
            + "\n",
            encoding="utf-8",
        )

    def test_mo_at_root_fails_with_recommended_destination(self) -> None:
        (self.root / "smoothaf.mo").write_bytes(b"module")
        errors = self.violations()
        self.assertTrue(any("not authorized at the artifacts root" in error.message for error in errors))
        self.assertTrue(any("versions/" in error.recommendation for error in errors))

    def test_csv_at_root_fails(self) -> None:
        (self.root / "benchmark.csv").write_text("x\n", encoding="utf-8")
        errors = self.violations()
        self.assertTrue(any("not authorized at the artifacts root" in error.message for error in errors))

    def test_unknown_category_fails(self) -> None:
        (self.root / "scratch").mkdir()
        errors = self.violations()
        self.assertTrue(any("unknown artifacts category" in error.message for error in errors))

    def test_version_file_valid_and_invalid(self) -> None:
        (self.root / "VERSION").write_text("2\n", encoding="utf-8")
        self.assertEqual(self.violations(), [])
        for bad in ("abc", "-1", "1.0", ""):
            (self.root / "VERSION").write_text(bad, encoding="utf-8")
            errors = self.violations()
            self.assertTrue(any("VERSION must contain" in error.message for error in errors), bad)

    def test_sequential_releases_pass(self) -> None:
        self._write_valid_module_dir(self.root / "releases" / "v0.01")
        self._write_valid_module_dir(self.root / "releases" / "v2.01")
        self.assertEqual(self.violations(), [])

    def test_invalid_release_names_or_missing_sha_fail(self) -> None:
        self._write_valid_module_dir(self.root / "releases" / "smoothaf-deadbeef")
        self._write_valid_module_dir(self.root / "releases" / "v0.1")
        errors = self.violations()
        self.assertGreaterEqual(len(errors), 2)

        valid_dir = self.root / "releases" / "v0.02"
        self._write_valid_module_dir(valid_dir)
        (valid_dir / "SHA256.txt").unlink()
        errors = self.violations()
        self.assertTrue(any("has no SHA256.txt" in error.message for error in errors))

        (valid_dir / "SHA256.txt").write_text("0" * 64 + "  smoothaf.mo\n", encoding="utf-8")
        errors = self.violations()
        self.assertTrue(any("SHA256.txt digest does not match" in error.message for error in errors))

    def test_final_versions_pass_and_invalid_versions_fail(self) -> None:
        self._write_valid_module_dir(self.root / "versions" / "v1.0")
        self._write_valid_module_dir(self.root / "versions" / "v2.0")
        self.assertEqual(self.violations(), [])

        self._write_valid_module_dir(self.root / "versions" / "v0.0")
        self._write_valid_module_dir(self.root / "versions" / "v1.01")
        errors = self.violations()
        self.assertTrue(any("version directory name" in error.message for error in errors))

    def test_archive_preserves_legacy_files_without_violations(self) -> None:
        legacy = self.root / "archive" / "legacy-pre-v1" / "experimental" / "b2-o7"
        legacy.mkdir(parents=True)
        (legacy / "smoothaf.mo").write_bytes(b"old")
        (legacy / "old.csv").write_text("a,b\n", encoding="utf-8")
        (legacy / "old.bak").write_bytes(b"bak")
        self.assertEqual(self.violations(), [])

    def test_existing_repository_layout_passes(self) -> None:
        errors = MODULE.validate_artifacts(ROOT / "artifacts", ROOT)
        self.assertEqual(errors, [], "\n".join(error.format() for error in errors))


if __name__ == "__main__":
    unittest.main()
