"""Standalone out-of-tree P09 verification runner."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
BAKER_ROOT = REPO_ROOT / "tools/asset_baker"


def main() -> int:
    parser = argparse.ArgumentParser(description="Run P09 presentation baker + legacy baker regression tests.")
    parser.add_argument("--output", type=Path, required=True, help="Out-of-tree temp root")
    parser.add_argument("--p12-cli", type=Path, default=None,
                        help="Optional path to compiled P12 nova_vfx_cook_cli binary for live native hook verification")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(REPO_ROOT) or REPO_ROOT.is_relative_to(out):
        raise SystemExit(f"output must be outside repository: {out}")
    out.mkdir(parents=True, exist_ok=True)

    env = dict(
        os.environ,
        PYTHONDONTWRITEBYTECODE="1",
        NOVA_P09_TEST_ROOT=str(out / "p09"),
        NOVA_COOK_TEST_ROOT=str(out / "legacy"),
    )
    if args.p12_cli is not None:
        env["NOVA_P12_COOK_CLI"] = str(args.p12_cli.resolve())

    for label, cmd in (
        ("p09_baker", [sys.executable, "-B", "-m", "unittest", "discover", "-s", str(HERE), "-p", "test_*.py", "-v"]),
        ("legacy_baker", [sys.executable, "-B", "-m", "unittest", "discover", "-s", str(BAKER_ROOT), "-p", "test_*.py", "-v"]),
    ):
        print(f"=== Running {label} ===", flush=True)
        proc = subprocess.run(cmd, cwd=str(REPO_ROOT), env=env, check=False)
        if proc.returncode != 0:
            return proc.returncode

    print("PASS P09 presentation baker + legacy asset_baker tests", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
