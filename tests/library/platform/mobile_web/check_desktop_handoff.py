"""Bind a full desktop Chrome replay to the same four Web ZIPs and unpacked sites.

LBSHIP-03 -> LBSHIP-05 offline handoff only. No browser, server or device
is started. Use trusted local tools; never execute an argv taken from a report.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys

import verify_mobile as vm
from run_android_chrome import load_pinned_app_tree

PLATFORM = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(PLATFORM))
import check_deployment as deployment


require = deployment.require
TAGS = {key: ("dev-" if "/development/" in key else "ship-") + key.split("/")[-1]
        for key in vm.REQUIRED_PACKAGES}


def check_desktop_mode(summary: dict) -> None:
    require(summary["errors"] == [] and summary["startupOnly"] is False and summary["variantHalf"] is False,
            "expected full desktop interaction without diagnostics")
    require(set(summary["packages"]) == set(TAGS.values()), "need all four desktop packages")
    repeat, runs = summary["repeat"], summary["runs"]
    require(type(repeat) is int and repeat >= 1 and len(runs) == repeat * len(TAGS), "wrong desktop run count")
    expected = {(tag, f"{tag}-{n}") for tag in TAGS.values() for n in range(1, repeat + 1)}
    require(expected == {(r["tag"], r["name"]) for r in runs}
            and all(vm._is_digest(r["sha256"]) for r in runs), "missing or duplicate desktop run")


def site(root: Path, key: str) -> Path:
    return root / key.removeprefix("web/").replace("/", "-")


def bind_deployments(summary: dict, matrix: dict, root: Path) -> dict:
    """Read exactly the bytes the mobile host would serve, including non-WASM files."""
    vm._check_plain(root)
    bindings = {}
    for key, tag in TAGS.items():
        row, store = load_pinned_app_tree(matrix, key, site(root, key))
        desktop = summary["packages"][tag]
        require((desktop["receipt"], desktop["buildId"]) == (row["receipt"], row["buildId"]),
                f"{key}: desktop receipt or build mismatch")
        wasm = {name: {"sha256": row["files"][name], "bytes": len(data)}
                for name, data in store.items() if name.endswith(".wasm")}
        measured = desktop["files"]
        require(isinstance(measured, dict) and measured.keys() == wasm.keys() and wasm,
                f"{key}: different desktop WASM inventory")
        for name, values in wasm.items():
            require(all(measured[name][k] == v for k, v in values.items()), f"{key}: wrong WASM identity {name}")
        size = sum(map(len, store.values()))
        require(size == desktop["deployedBytes"], f"{key}: different deployment size")
        bindings[key] = {
            "desktopTag": tag, "receipt": row["receipt"], "buildId": row["buildId"],
            "archiveSha256": matrix["archives"][key]["sha256"],
            "inventorySha256": sha256(deployment.canonical(row["files"])).hexdigest(),
            "files": len(store), "bytes": size, "wasm": wasm,
        }
    return bindings


def replay(summary: Path, pin: str, deploy_root: Path, bindings: dict, node: Path, pngjs: Path, runs: int) -> None:
    command = [str(node.resolve(strict=True)), str(PLATFORM / "web/verify.cjs"),
               "--pngjs", str(pngjs.resolve(strict=True)), "--output", str(summary.parent.resolve()), "--sha256", pin]
    for key in TAGS:
        command += ["--case", str(site(deploy_root, key).resolve()), "--pin", bindings[key]["receipt"]]
    result = subprocess.run(command, cwd=PLATFORM, capture_output=True, timeout=300)
    require(result.returncode == 0, "desktop replay failed: " + result.stderr.decode("utf-8", "replace")[:600])
    expected = f"Verified {runs} Chrome runs (4 desktop deployments, default opacity, full interaction)"
    require(result.stdout.decode("utf-8").strip() == expected, "unexpected desktop replay scope")


def check(summary_path: Path, summary_pin: str, matrix_path: Path, matrix_pin: str,
          deploy_root: Path, node: Path, pngjs: Path) -> dict:
    require(summary_path.name == "summary.json", "expected a desktop summary.json")
    summary = vm._load_pinned_json(summary_path, summary_pin)
    check_desktop_mode(summary)
    matrix = vm.load_frozen_web_matrix(matrix_path, matrix_pin)
    totals = deployment.check(matrix_path, matrix_pin, targets=("web",))
    bindings = bind_deployments(summary, matrix, deploy_root)
    count = len(summary["runs"])
    replay(summary_path, summary_pin, deploy_root, bindings, node, pngjs, count)
    # Never infer mobile results from Chrome desktop records.
    mobile = vm.verify_gate(matrix_path, matrix_pin, [])
    require(mobile["verdict"] == "BLOCKED" and mobile["verifiedCount"] == 0, "unexpected mobile gate state")
    return {
        "schema": "nova.platform.mobile_web.desktop_handoff.v1", "status": "MATCHED_OFFLINE_ONLY",
        "desktopSummarySha256": summary_pin, "matrixSha256": matrix_pin, "kit": matrix["kit"],
        "desktopRunsReplayed": count, "desktopDeployments": bindings, "archives": totals["archives"],
        "files": totals["files"], "deviceExecution": "not_run", "mobileGate": mobile,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("summary", "matrix"):
        parser.add_argument("--" + name, nargs=2, required=True, metavar=("FILE", "SHA256"))
    for name in ("deploy-root", "node", "pngjs", "out"):
        parser.add_argument("--" + name, required=True, type=Path)
    args = parser.parse_args()
    try:
        summary, matrix = Path(args.summary[0]), Path(args.matrix[0])
        dest = args.out.resolve()
        for folder in (PLATFORM.parents[2], summary.parent, matrix.parent, args.deploy_root):
            require(not dest.is_relative_to(folder.resolve()), "use an independent external output")
        proof = check(summary, args.summary[1], matrix, args.matrix[1], args.deploy_root, args.node, args.pngjs)
        raw = deployment.canonical(proof) + b"\n"
        with args.out.open("xb") as out:
            out.write(raw)
    except (OSError, ValueError, KeyError, TypeError, AttributeError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))
    print(json.dumps({"status": proof["status"], "sha256": sha256(raw).hexdigest(),
                      "desktopRunsReplayed": proof["desktopRunsReplayed"], "files": proof["files"],
                      "mobileGate": proof["mobileGate"]["verdict"], "deviceExecution": proof["deviceExecution"]}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
