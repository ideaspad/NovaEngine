#!/usr/bin/env python3
"""Standalone P08 verification harness (out-of-tree evidence in $env:TEMP/nova-swarm-p08)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
SHADER_COMPILER_DIR = REPO_ROOT / "tools" / "shader_compiler"

if str(SHADER_COMPILER_DIR) not in sys.path:
    sys.path.insert(0, str(SHADER_COMPILER_DIR))
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from nova_shader.toolchain import Toolchain


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output",
        type=Path,
        default=Path(tempfile.gettempdir()) / "nova-swarm-p08",
        help="Out-of-tree output directory for P08 verification artifacts",
    )
    args = parser.parse_args()

    out_dir = args.output.resolve()
    if out_dir.is_relative_to(REPO_ROOT):
        print(f"ERROR: output directory must be out-of-tree: {out_dir}", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)
    os.environ["NOVA_P08_TEMP"] = str(out_dir)

    loader = unittest.TestLoader()
    suite = unittest.TestSuite()
    suite.addTests(loader.discover(start_dir=str(HERE), pattern="test_*.py"))
    suite.addTests(loader.discover(start_dir=str(SHADER_COMPILER_DIR), pattern="test_*.py"))

    runner = unittest.TextTestRunner(verbosity=2)
    result = runner.run(suite)

    probe = Toolchain.probe()
    report = {
        "package": "P08",
        "ok": result.wasSuccessful(),
        "testsRun": result.testsRun,
        "failures": len(result.failures),
        "errors": len(result.errors),
        "skipped": len(result.skipped),
        "liveSdkAvailable": probe["available"],
        "missingSdkBinaries": probe["missing"],
    }
    report_path = out_dir / "p08_verify_report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Report written: {report_path}")
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main())
