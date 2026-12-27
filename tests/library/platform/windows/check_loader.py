"""LBSHIP-01. Exercise Windows CoreCLR loader refusal using disposable package copies.

Run only during the assigned Windows test slot. A matching healthy run of the
same receipt is required separately. Nothing here alters a delivered package.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import shutil
import subprocess


def require(valid, message):
    if not valid:
        raise ValueError(message)


def inventory(folder):
    return {p.relative_to(folder).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in sorted(folder.rglob("*")) if p.is_file()}


def read_package(folder, pin):
    raw = (folder / "receipt.json").read_bytes()
    require(sha256(raw).hexdigest() == pin, "wrong receipt")
    receipt = json.loads(raw)
    require(receipt.get("target") == "windows" and receipt.get("profile") in {"development", "shipping"}
            and receipt.get("language") == "managed" and receipt.get("entry") == "NovaGame.exe",
            "expected an installed Windows managed package")
    files = inventory(folder / "app")
    require(files == receipt["files"], "installed files changed")
    require({"NovaGame.exe", "Game.dll", "Game.runtimeconfig.json", "Game.deps.json"} <= files.keys(),
            "incomplete Windows package")
    fxr = [name for name in files if re.fullmatch(r"dotnet/host/fxr/10\.0\.\d+/hostfxr\.dll", name)]
    require(len(fxr) == 1, "expected a single app-local hostfxr")
    return files, fxr[0]


def verify_failure(result, status, stage, detail):
    diagnostic = re.fullmatch(rb"WIN_LOAD status=(\d+) stage=(\d+) detail=(-?\d+)", result.stderr.strip())
    require(result.returncode == 3 and diagnostic is not None, "unexpected process or loader failure")
    code, position, value = map(int, diagnostic.groups())
    require((code, position) == (status, stage) and (value == detail if detail is not None else value != 0),
            "wrong loader diagnostic")
    require(not result.stdout.strip(), "application ran after a loader failure")
    return {"status": code, "stage": position, "detail": value}


def exercise(package, pin, out):
    package = package.resolve(strict=True)
    app = package / "app"
    files, hostfxr = read_package(package, pin)
    require(out.is_absolute() and not out.resolve().is_relative_to(package)
            and not out.resolve().is_relative_to(Path(__file__).resolve().parents[4]), "use an external directory")
    out.mkdir(parents=True, exist_ok=False)
    trial = out / "trial"
    shutil.copytree(app, trial)
    require(inventory(trial) == files, "incorrect input copy")
    cwd = out / "other-cwd"
    cwd.mkdir()
    for name in ("Game.dll", "Game.runtimeconfig.json", "Game.deps.json"):
        shutil.copyfile(app / name, cwd / name)
    traces = []
    cases = [
        ("no-game", "Game.dll", None, 10, 1, 2),
        ("no-config", "Game.runtimeconfig.json", None, 10, 1, 2),
        ("no-deps", "Game.deps.json", None, 10, 1, 2),
        ("wrong-assembly", "Game.dll", "wrong", 1, 1, 23),
        ("bad-config", "Game.runtimeconfig.json", "bad", 1, 1, 23),
        ("bad-deps", "Game.deps.json", "bad", 1, 1, 23),
        ("no-resolver", hostfxr, None, 10, 2, None),
    ]
    for name, target, mutation, status, stage, code in cases:
        folder = out / name
        folder.mkdir()
        path = trial / target
        saved = folder / path.name
        path.rename(saved)
        try:
            if mutation == "wrong":
                # A different valid managed image, without the game entry.
                other = next(trial.glob("dotnet/shared/Microsoft.NETCore.App/*/System.dll"))
                shutil.copyfile(other, path)
            elif mutation == "bad":
                path.write_bytes(b"{}")
            before = inventory(trial)
            require({k for k in files.keys() | before.keys() if files.get(k) != before.get(k)} == {target},
                    "expected one altered input")
            command = [str(trial / "NovaGame.exe")]
            result = subprocess.run(command, cwd=cwd, capture_output=True, timeout=30)
            (folder / "stdout.log").write_bytes(result.stdout)
            (folder / "stderr.log").write_bytes(result.stderr)
            diagnostic = verify_failure(result, status, stage, code)
            require(inventory(trial) == before, "trial changed during the run")
            traces.append({"case": name, "argv": command, "cwd": str(cwd), "returncode": result.returncode,
                           "file": target, "modified": before.get(target), "diagnostic": diagnostic})
        finally:
            if path.exists():
                path.rename(folder / "rejected-input")
            saved.rename(path)
            require(inventory(trial) == files, "copy did not recover")
    require(read_package(package, pin) == (files, hostfxr), "original package changed")
    report = {"receipt": pin, "package": str(package), "cases": traces, "restored": True}
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{len(traces)} loader rejections, byte-for-byte recovery verified")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    exercise(args.package, args.pin, args.out)
