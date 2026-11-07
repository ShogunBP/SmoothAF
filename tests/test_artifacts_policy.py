#!/usr/bin/env python3
"""Regression tests for the permanent artifacts layout contract."""
from __future__ import annotations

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

    def tearDown(self) -> None:
        self.temp_dir.cleanup()

    def violations(self):
        return MODULE.validate_artifacts(self.root)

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

    def test_experimental_build_with_build_id_passes(self) -> None:
        stage = self.root / "experimental" / "b2-o7"
        stage.mkdir(parents=True)
        (stage / "smoothaf.mo").write_bytes(b"module")
        (stage / "smoothaf_build_id.h").write_text(
            '#define SMOOTHAF_BUILD_ID "63342c9-dirty-600D.102-obs-on"\n', encoding="utf-8"
        )
        self.assertEqual(self.violations(), [])

    def test_version_with_required_metadata_passes(self) -> None:
        version = self.root / "versions" / "v0.9"
        version.mkdir(parents=True)
        module = version / "smoothaf.mo"
        module.write_bytes(b"module")
        import hashlib

        digest = hashlib.sha256(module.read_bytes()).hexdigest()
        (version / "ARTIFACT_METADATA.md").write_text(
            "\n".join(
                [
                    "Build ID: test-build",
                    "Commit: abc123",
                    "Target: 600D.102",
                    "OBS: OFF",
                    f"Size: {module.stat().st_size}",
                    f"SHA-256: {digest}",
                    "Status: host-validated",
                ]
            )
            + "\n",
            encoding="utf-8",
        )
        self.assertEqual(self.violations(), [])

    def test_arm_verify_fixed_output_is_authorized(self) -> None:
        arm = self.root / "arm-verify"
        arm.mkdir()
        (arm / "smoothaf.mo").write_bytes(b"module")
        (arm / "smoothaf_build_id.h").write_text('#define SMOOTHAF_BUILD_ID "abc-600D.102"\n', encoding="utf-8")
        self.assertEqual(self.violations(), [])

    def test_existing_repository_layout_passes(self) -> None:
        errors = MODULE.validate_artifacts(ROOT / "artifacts")
        self.assertEqual(errors, [], "\n".join(error.format() for error in errors))


if __name__ == "__main__":
    unittest.main()
