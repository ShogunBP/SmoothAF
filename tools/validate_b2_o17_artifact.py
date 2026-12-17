#!/usr/bin/env python3
"""Read-only integrity check for the B2-O17 physical-test artifact.

This tool never copies, writes, installs, or modifies the module, camera, SD
card, Legacy tree, symbol table, or artifact directory. It validates the exact
identity recorded by docs/PHYSICAL_VALIDATION_B2_O17.md.
"""
from __future__ import annotations

import argparse
import hashlib
import re
import struct
import sys
from pathlib import Path

EXPECTED_BUILD_ID = "8b5c09d542ef-600D.102-obs-on"
EXPECTED_COMMIT = "8b5c09d542ef1f7185092076a7228cf76f58ddc0"
EXPECTED_SIZE = 165364
EXPECTED_SHA256 = "d836fecaa36cb7a11196b7077cf7dafe9f1a7eb5ee1f11b745f46e91fefdd398"
EXPECTED_SYMBOL_SIZE = 36745
EXPECTED_SYMBOL_SHA256 = "82b945f3e12b7b3ba27f61175673fd95756260cd1fb09990a2c9091ef642711f"
EXPECTED_TARGET = "Canon 600D / 600D.102"


def fail(message: str) -> None:
    raise SystemExit(f"B2-O17 artifact NO-GO: {message}")


def metadata_value(text: str, field: str) -> str:
    match = re.search(rf"^-\s*{re.escape(field)}:\s*(.+)$", text, re.MULTILINE)
    if not match:
        fail(f"metadata field missing: {field}")
    return match.group(1).strip()


def validate_elf(data: bytes) -> None:
    if len(data) < 52 or data[:4] != b"\x7fELF":
        fail("artifact is not an ELF file")
    if data[4] != 1 or data[5] != 1:
        fail("artifact is not ELF32 little-endian")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    e_flags = struct.unpack_from("<I", data, 36)[0]
    if e_type != 1:
        fail(f"ELF type is {e_type}, expected relocatable type 1")
    if e_machine != 40:
        fail(f"ELF machine is {e_machine}, expected ARM machine 40")
    if e_flags != 0x05000000:
        fail(f"ELF flags are 0x{e_flags:08x}, expected ARM EABI5 0x05000000")


def check_file(path: Path, expected_size: int, expected_hash: str, label: str) -> bytes:
    if not path.is_file():
        fail(f"{label} does not exist: {path}")
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if len(data) != expected_size:
        fail(f"{label} size is {len(data)}, expected {expected_size}")
    if digest != expected_hash:
        fail(f"{label} SHA-256 is {digest}, expected {expected_hash}")
    return data


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--artifact",
        type=Path,
        default=Path(
            r"C:\Users\guigu\.local\share\opencode\worktree\f7a625"
        ) / "b2-o16-arm-followup" / "artifacts" / "arm-verify" / "smoothaf.mo",

    )
    parser.add_argument("--metadata", type=Path)
    parser.add_argument(
        "--symbol",
        type=Path,
        default=Path(
            r"D:\Projetos\Community\SmoothAF\docs\references"
        ) / "magic-lantern-branch-lua_fix" / "600D_102.SYM",

    )
    parser.add_argument(
        "--legacy-root",
        type=Path,
        default=Path(
            r"D:\Projetos\Community\SmoothAF\docs\references"
        ) / "magic-lantern-branch-lua_fix",

    )
    args = parser.parse_args()

    metadata_path = args.metadata or args.artifact.parent / "ARTIFACT_METADATA.md"
    data = check_file(args.artifact, EXPECTED_SIZE, EXPECTED_SHA256, "artifact")
    validate_elf(data)
    if EXPECTED_BUILD_ID.encode("ascii") not in data:
        fail("embedded Build ID is absent or differs")
    if b"dirty" in data.lower():
        fail("artifact contains a dirty marker")

    if not metadata_path.is_file():
        fail(f"metadata does not exist: {metadata_path}")
    metadata = metadata_path.read_text(encoding="utf-8")
    expected_fields = {
        "Build ID": EXPECTED_BUILD_ID,
        "Commit": EXPECTED_COMMIT[:12],
        "Target": EXPECTED_TARGET,
        "OBS": "ON",
        "Size": str(EXPECTED_SIZE),
        "SHA-256": EXPECTED_SHA256,
    }
    for field, expected in expected_fields.items():
        if metadata_value(metadata, field) != expected:
            fail(f"metadata {field} differs from {expected!r}")

    check_file(args.symbol, EXPECTED_SYMBOL_SIZE, EXPECTED_SYMBOL_SHA256, "symbol source")
    if not (args.legacy_root / "platform" / "600D.102").is_dir():
        fail(f"Legacy tree lacks platform/600D.102: {args.legacy_root}")
    if not (args.legacy_root / "src" / "bmp.h").is_file():
        fail(f"Legacy tree is missing expected src/bmp.h: {args.legacy_root}")

    print("B2-O17 artifact integrity: PASS")
    print(f"artifact={args.artifact}")
    print(f"build_id={EXPECTED_BUILD_ID}")
    print(f"size={EXPECTED_SIZE}")
    print(f"sha256={EXPECTED_SHA256}")
    print("format=ELF32 ARM/EABI5 relocatable")
    print(f"target={EXPECTED_TARGET}")
    print(f"symbol_sha256={EXPECTED_SYMBOL_SHA256}")
    print("dependency_evidence=Will load on: 600D (recorded ARM validation output)")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        print("B2-O17 artifact check interrupted", file=sys.stderr)
        raise SystemExit(2)
