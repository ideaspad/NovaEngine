#!/usr/bin/env python3
"""WIRE-07 build gate wrapping tools/binding_generator/ (read-only).

Enforces backwards-compatibility of required persisted/bound fields against a
baseline canonical api_schema.json BEFORE invoking generate.py to overwrite any
generated binding artifacts. Exits non-zero without touching existing outputs
whenever a required stableFieldId, property type, Save flag, enum member, or
method signature is removed or broken.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
GEN_DIR = REPO_ROOT / "tools" / "binding_generator"
if str(GEN_DIR) not in sys.path:
    sys.path.insert(0, str(GEN_DIR))

from export_schema import check_schema_compatibility  # noqa: E402


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def run_tool(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=120,
    )


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path, help="Candidate raw schema JSON")
    parser.add_argument("--out-dir", required=True, type=Path, help="Binding output directory")
    parser.add_argument("--baseline", type=Path, default=None, help="Baseline canonical api_schema.json for compat gate")
    parser.add_argument("--schema-out", type=Path, default=None, help="Where to write canonical api_schema.json")
    parser.add_argument("--manifest", type=Path, default=None, help="Where to write bindings manifest JSON")
    args = parser.parse_args(argv)

    python = sys.executable
    with tempfile.TemporaryDirectory(prefix="wire07_gate_") as tmp_str:
        tmp_dir = Path(tmp_str)
        staged_schema = tmp_dir / "api_schema.json"
        staged_digest = tmp_dir / "api_schema.sha256"

        exp = run_tool(
            [
                python,
                "-B",
                str(GEN_DIR / "export_schema.py"),
                "--input",
                str(args.input),
                "--output",
                str(staged_schema),
                "--digest-out",
                str(staged_digest),
            ]
        )
        if exp.returncode != 0:
            sys.stderr.write(f"BINDING_GATE_ERROR export_schema failed:\n{exp.stderr}\n")
            return 2

        candidate_obj = json.loads(staged_schema.read_text(encoding="utf-8"))
        if args.baseline is not None:
            baseline_obj = json.loads(args.baseline.read_text(encoding="utf-8"))
            compat_errors = list(check_schema_compatibility(baseline_obj, candidate_obj))
            # CORE-27: enforce type layout (size/alignment/triviallyRelocatable) stability against baseline.
            cand_types_by_guid = {str(t.get("guid")): t for t in candidate_obj.get("types", [])}
            for bt in baseline_obj.get("types", []):
                ct = cand_types_by_guid.get(str(bt.get("guid")))
                if ct is None:
                    continue
                if (
                    ct.get("size") != bt.get("size")
                    or ct.get("alignment") != bt.get("alignment")
                    or ct.get("triviallyRelocatable") != bt.get("triviallyRelocatable")
                ):
                    compat_errors.append(
                        f"type '{bt.get('name')}' layout changed: "
                        f"size={bt.get('size')} align={bt.get('alignment')} reloc={bt.get('triviallyRelocatable')} -> "
                        f"size={ct.get('size')} align={ct.get('alignment')} reloc={ct.get('triviallyRelocatable')}"
                    )
            if compat_errors:
                sys.stderr.write(f"BINDING_GATE_FIRST_INCOMPATIBLE: {compat_errors[0]}\n")
                for err in compat_errors:
                    sys.stderr.write(f"BINDING_GATE_REJECTED: {err}\n")
                return 2

        staged_bindings = tmp_dir / "bindings"
        staged_manifest = tmp_dir / "manifest.json"
        gen = run_tool(
            [
                python,
                "-B",
                str(GEN_DIR / "generate.py"),
                "--schema",
                str(staged_schema),
                "--out-dir",
                str(staged_bindings),
                "--manifest",
                str(staged_manifest),
            ]
        )
        if gen.returncode != 0:
            sys.stderr.write(f"BINDING_GATE_ERROR generate.py failed:\n{gen.stderr}\n")
            return 2

        # All checks passed: publish staged outputs.
        args.out_dir.mkdir(parents=True, exist_ok=True)
        for name in ("engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md"):
            shutil.copyfile(staged_bindings / name, args.out_dir / name)
        if args.schema_out is not None:
            args.schema_out.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(staged_schema, args.schema_out)
        if args.manifest is not None:
            args.manifest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(staged_manifest, args.manifest)

        digest = staged_digest.read_text(encoding="utf-8").strip()
        print(f"PASS binding_gate schema_sha256={digest}")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
