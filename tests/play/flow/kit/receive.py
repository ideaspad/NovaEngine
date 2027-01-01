"""Receive an application SDK offline, check both nested tools, and try reversible installation faults."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile


ROOT = Path(__file__).absolute().parents[4]
KIT = ROOT / "sdk/packaging/application/kit"
PY = [sys.executable, "-I", "-B", "-S", "-X", "utf8"]


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(path):
    return {f.relative_to(path).as_posix(): digest(f) for f in path.rglob("*") if f.is_file()}


def run(args):
    workspace = args.out.resolve()
    archive = args.archive.resolve(strict=True)
    require(not workspace.is_relative_to(ROOT) and not workspace.exists(), "use a new external output")
    require(digest(archive) == args.archive_pin, "wrong received ZIP")
    workspace.mkdir(parents=True)
    sdk = workspace / "接收 新安装"
    records = []
    env = dict(os.environ, TEMP=str(workspace), TMP=str(workspace), TMPDIR=str(workspace))

    def call(case, program, *params, reject=None):
        answer = subprocess.run([*PY, program, *params], cwd=workspace, capture_output=True, timeout=60, env=env)
        log = workspace / (case + ".json")
        log.write_bytes(answer.stdout)
        if answer.stderr:
            (workspace / (case + ".err")).write_bytes(answer.stderr)
        require(answer.returncode == (2 if reject else 0), f"unexpected return code: {case}")
        body = json.loads(answer.stdout)
        require(body["ok"] is (reject is None), f"unexpected verdict: {case}")
        if reject:
            require(reject in body["reason"], f"wrong rejection: {case}")
        records.append(dict(case=case, code=answer.returncode, pin=digest(log)))
        return body

    params = ["--archive", archive, "--archive-pin", args.archive_pin, "--sdk-pin", args.sdk_pin, "--out", sdk]
    received = call("install", KIT / "install.py", *params)
    call("overwrite", KIT / "install.py", *params, reject="new directory")
    pinned = ["--sdk-pin", args.sdk_pin]
    initial = call("kit", sdk / "kit/verify.py", *pinned)
    require(initial == received and initial["pin"] == args.sdk_pin, "receiver pin mismatch")
    windows = call("windows", sdk / "NovaSDK/nova.py", "doctor", "--pin", received["sourcePin"])
    runtime = call("runtime", sdk / "RuntimeSDK/runtime.py", "--runtime-pin", received["runtimePin"], "doctor")
    require(windows["result"]["installPin"] == runtime["sourcePin"] == received["sourcePin"]
            and runtime["runtimePin"] == received["runtimePin"], "nested identities")
    files = inventory(sdk)
    manifest = json.loads((sdk / "application-sdk.json").read_bytes())
    require(files == {**manifest["files"], "application-sdk.json": args.sdk_pin}
            and len(files) == received["fileCount"], "independent inventory mismatch")
    with zipfile.ZipFile(archive) as stream:
        require(stream.namelist() == ["NovaApplicationSDK/" + k for k in sorted(files)], "archive layout")
        for key, value in files.items():
            require(sha256(stream.read("NovaApplicationSDK/" + key)).hexdigest() == value, key)
    checks = [
        ("remove-issuer", "signing/Program.cs", None),
        ("remove-direct", "native/preview/NovaDirectPreview.dll", None),
        ("remove-coreclr", "runtime/shared/Microsoft.NETCore.App/10.0.16/coreclr.dll", None),
        ("remove-notices", "licenses/LICENSE-Godot.txt", None),
        ("change-input", "source/Business.csproj", b"unrelated"),
        ("wrong-surface", "native/pack/NovaSurface.dll", (sdk / "native/preview/NovaSurface.dll").read_bytes()),
        ("extra-file", "native/pack/NovaDirectPreview.dll", (sdk / "native/preview/NovaDirectPreview.dll").read_bytes()),
    ]
    broken = workspace / "故障 副本"
    shutil.copytree(sdk, broken)
    for case, key, altered in checks:
        target = broken / key
        original = target.read_bytes() if target.exists() else None
        if altered is None:
            target.unlink()
        else:
            target.write_bytes(altered)
        call(case, KIT / "verify.py", "--sdk", broken, *pinned, reject=key)
        if original is None:
            target.unlink()
        else:
            target.write_bytes(original)
        restored = call(case + "-restored", KIT / "verify.py", "--sdk", broken, *pinned)
        require(restored == initial, case + ": did not recover")
    require(files == inventory(sdk) == inventory(broken) and digest(archive) == args.archive_pin,
            "original or repaired bytes changed")
    result = dict(ok=True, kit=initial, archivePin=args.archive_pin, windowsFiles=windows["result"]["files"] + 1,
                  managedFiles=runtime["fileCount"], records=records)
    receipt = workspace / "report.json"
    receipt.write_text(json.dumps(result, indent=2, sort_keys=True), encoding="utf-8")
    return dict(ok=True, reportPin=digest(receipt), sdkPin=args.sdk_pin, count=len(records),
                rejects=sum(r["code"] == 2 for r in records))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("archive", "out", "archive-pin", "sdk-pin"):
        parser.add_argument("--" + key, type=str if key.endswith("pin") else Path, required=True)
    print(json.dumps(run(parser.parse_args())))
