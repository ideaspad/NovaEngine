"""Verify an already claimed local receipt and replay only its lookup on two private CPU copies."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess


KINDS = {"ledger": "ledger/ledger.json", "credential": "client/credential.json",
         "progress": "client/progress.json"}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def dump(doc):
    return json.dumps(doc, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()


def encode(kind, data, app="starfall"):
    doc = dict(version=1, kind=kind, app=app, player="local", activity="flight", data=data, checksum="")
    doc["checksum"] = sha(dump(doc))
    return dump(doc)


def snapshot(save):
    records = {}
    for key, name in KINDS.items():
        path = save / "badge" / name
        require(0 < path.stat().st_size <= 1 << 20, f"invalid {key} size")
        records[key] = path.read_bytes()
    return records


def verify(records, request):
    """Independent, strict check for the single settled A receipt and both client copies."""
    require(re.fullmatch("[0-9a-f]{32}", request), "expected the original request id")
    data = json.loads(records["ledger"])["data"]
    gems = data["requests"][0]["crystals"]
    require(type(gems) is int and 6 <= gems <= 8, "invalid gem count")
    ticket = dict(requestId=request, won=True, crystals=gems, minimum=6, state="claimed")
    book = dict(balance=1, requests=[ticket])
    expected = {key: encode(key, book if key == "ledger" else ticket) for key in KINDS}
    require(records == expected, "missing, modified or unrelated receipt")
    return ticket


def stage(save, records):
    root = save / "badge"
    root.mkdir(parents=True)
    (root / ".writer").touch(exist_ok=False)
    for key, value in records.items():
        dest = root / KINDS[key]
        dest.parent.mkdir(exist_ok=True)
        dest.write_bytes(value)


def load(check, pin):
    data = (check / "summary.json").read_bytes()
    require(sha(data) == pin, "wrong check receipt")
    report = json.loads(data)
    require(report["ok"] is True and report["cpuOnly"] is True and
            set(report["profiles"]) == {"preview", "pack"}, "unexpected check profiles")
    for profile, info in report["profiles"].items():
        app = check / profile / "app"
        actual = {p.relative_to(app).as_posix(): sha(p.read_bytes()) for p in app.rglob("*") if p.is_file()}
        require(actual == info["app"] and "BadgeCheck.dll" in actual, "wrong check application")
    return report["profiles"]


def read_twice(dotnet, check, profile, save, request="-"):
    app = check / profile / "app/BadgeCheck.dll"
    env = {key: os.environ[key] for key in ("SystemRoot", "SystemDrive", "WINDIR") if key in os.environ}
    env.update(PATH="", DOTNET_ROOT=str(dotnet.parent), DOTNET_MULTILEVEL_LOOKUP="0",
               DOTNET_CLI_HOME=str(save.parent), TEMP=str(save.parent), TMP=str(save.parent))
    result = subprocess.run([dotnet, app, save, request], cwd=save.parent, env=env, check=True,
                            capture_output=True, timeout=30)
    return json.loads(result.stdout)


def replay(save, request, check, pin, dotnet, out):
    require(not out.exists() and not any(out.is_relative_to(x) for x in
            (save, check, dotnet.parent, Path(__file__).resolve().parents[4])), "use a fresh external directory")
    originals = snapshot(save)
    ticket = verify(originals, request)
    versions = load(check, pin)
    out.mkdir(parents=True)
    results = {}
    for name in versions:
        copy = out / name
        stage(copy, originals)
        status = read_twice(dotnet, check, name, copy, request)
        require(status == dict(status="claimed", requestId=request, balance=1, requests=1, credited=False),
                "query issued another grant or returned the wrong receipt")
        require(snapshot(copy) == originals, "copy changed during lookup")
        results[name] = status
    require(snapshot(save) == originals, "source receipt changed")
    report = dict(ok=True, cpuOnly=True, check=pin, ticket=ticket,
                  original={k: sha(v) for k, v in originals.items()}, doubleLookups=results)
    (out / "replay.json").write_bytes(dump(report) + b"\n")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(allow_abbrev=False, description=__doc__)
    for key in ("save", "check", "dotnet", "out"):
        parser.add_argument("--" + key, required=True, type=lambda p: Path(p).resolve())
    parser.add_argument("--request", required=True)
    parser.add_argument("--pin", required=True)
    print(json.dumps(replay(**vars(parser.parse_args()))))
