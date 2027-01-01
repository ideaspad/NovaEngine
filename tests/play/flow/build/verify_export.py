"""PLRACE, CPU only. Move the initial application export, reject changed copies and recover it."""
from __future__ import annotations

import argparse
from hashlib import file_digest
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def verify(args):
    build, sdk, out = args.build, args.sdk, args.out
    require(not out.exists() and not any(out.is_relative_to(path) for path in
            (build, sdk, Path(__file__).resolve().parents[4])), "use a fresh external output")
    require(digest(sdk / "application-sdk.json") == args.sdk_pin and
            digest(build / "build.json") == args.pin, "unrecognized input")
    doc = json.loads((sdk / "application-sdk.json").read_bytes())
    require(digest(sdk / "build/application.py") == doc["files"]["build/application.py"], "wrong builder")
    out.mkdir(parents=True)
    records = []

    def check(root, case, reason=None, pin=args.pin):
        result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", sdk / "build/application.py",
                                 "--sdk-pin", args.sdk_pin, "--check", root, "--pin", pin],
                                cwd=out, stdin=subprocess.DEVNULL, capture_output=True, timeout=120)
        response = json.loads(result.stderr if result.returncode else result.stdout)
        record = dict(case=case, code=result.returncode, response=response)
        records.append(record)
        (out / f"{len(records):02d}-{case}.json").write_text(json.dumps(record, sort_keys=True), "utf-8")
        if reason is None:
            require(result.returncode == 0 and response["ok"] and response["pin"] == args.pin, case)
        else:
            require(result.returncode == 2 and response["ok"] is False and reason in response["error"], case)
        return response

    original = check(build, "original")
    name = original["archive"]["file"]
    require(name == Path(name).name, "archive not adjacent to receipt")
    with tempfile.TemporaryDirectory(dir=out) as isolated:
        root = Path(isolated) / "另一目录 验收"
        root.mkdir()
        shutil.copyfile(build / "build.json", root / "build.json")
        archive = root / name
        shutil.copyfile(build / name, archive)
        app = shutil.copytree(build / "app", root / "app")
        require(check(root, "without-work") == original, "relocation changed identity")
        check(root, "wrong-receipt", "SHA-256 mismatch", pin="0" * 64)
        target = app / "business/Game.Business.dll"
        held = Path(isolated) / "held"
        target.rename(held)
        check(root, "missing-module", "business/Game.Business.dll")
        held.rename(target)
        declaration = app / "declarations/application.json"
        previous = declaration.read_bytes()
        declaration.write_bytes(previous + b"\n")
        check(root, "changed-declaration", "declarations/application.json")
        declaration.write_bytes(previous)
        added = app / "other.dll"
        added.write_bytes(b"unexpected archive input")
        check(root, "extra-file", "other.dll")
        added.unlink()
        with zipfile.ZipFile(archive, "a") as stream:
            stream.writestr("outside.txt", b"unexpected zip member")
        check(root, "extra-zip-member", "archive member mismatch")
        shutil.copyfile(build / name, archive)
        require(check(root, "recovered") == original, "restored copy changed")
    require(check(build, "original-unchanged") == original, "original changed")
    report = dict(sdkPin=args.sdk_pin, buildPin=args.pin, mode="offline-archive", records=records)
    (out / "report.json").write_text(json.dumps(report, sort_keys=True, indent=2) + "\n", "utf-8")
    return dict(ok=True, cases=len(records), pin=digest(out / "report.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for argument in ("sdk", "build", "out"):
        parser.add_argument("--" + argument, required=True, type=lambda s: Path(s).resolve())
    for argument in ("sdk-pin", "pin"):
        parser.add_argument("--" + argument, required=True)
    print(json.dumps(verify(parser.parse_args())))
