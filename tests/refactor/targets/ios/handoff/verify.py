"""Exercise pack.py and the extracted Windows example using only Python."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
IOS = "tests/refactor/targets/ios"
TRACE = "example/receipts.jsonl"
PREFIX = "NovaIosProbe/"


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def invoke(out, label, cwd, *args, reject=None):
    command = [sys.executable, "-I", "-B", "-X", "utf8", *map(str, args)]
    run = subprocess.run(command, cwd=cwd, capture_output=True, encoding="utf8", timeout=60)
    with (out / "commands.jsonl").open("a", encoding="utf8") as log:
        print(json.dumps(dict(case=label, cwd=str(cwd), command=command, exit=run.returncode,
                              stdout=run.stdout, stderr=run.stderr)), file=log)
    if reject:
        require(run.returncode != 0 and reject in run.stderr, f"{label}: expected rejection for {reject}")
    else:
        require(run.returncode == 0, f"{label}: failed, see commands.jsonl")
        return json.loads(run.stdout)


def inventory(host, pin):
    raw = (host / "result.json").read_bytes()
    require(sha(raw) == pin, "wrong result.json pin")
    result = json.loads(raw)
    files = dict(result["inputs"])
    require(len(files) == 25, "wrong source count")
    require(files[f"{IOS}/check_receipts.py"] == sha((HERE.parent / "check_receipts.py").read_bytes()),
            "unrecognized receipt checker")
    for name in ("README.md", "TRANSFER.md", "test_ios.py", "test_transfer.py", "transfer.py"):
        files[f"{IOS}/{name}"] = sha((HERE.parent / name).read_bytes())
    plan = (host / "expected.json").read_bytes()
    trace = (host / "data/Documents/receipts.jsonl").read_bytes()
    require((sha(plan), sha(trace)) == (result["planPin"], result["tracePin"]), "host example changed")
    files["example/expected.json"], files[TRACE] = sha(plan), sha(trace)
    guide = (HERE / "Start.md.in").read_text(encoding="utf8").rstrip("\n")
    files["Start.md"] = sha(guide.replace("@RUNTIME@", json.loads(plan)["runtime"]).encode())
    check = (HERE / "Check.py.in").read_text(encoding="utf8")
    files["Check.py"] = sha(check.replace("@PLAN@", sha(plan)).replace("@TRACE@", sha(trace)).encode())
    return dict(task="RFPORT-03-PREP", origin=pin, files=files)


def unpack(archive, destination, expected):
    # Only the locally generated archive and our own test copy are accepted.
    names = set(expected) | {"manifest.json"}
    with zipfile.ZipFile(archive) as bundle:
        require(len(bundle.infolist()) == len(names) and
                set(bundle.namelist()) == {PREFIX + name for name in names}, "unexpected ZIP paths")
        require(all(stat.S_ISREG(item.external_attr >> 16) for item in bundle.infolist()), "non-file entry")
        bundle.extractall(destination)
    return destination / "NovaIosProbe"


def reject_recordings(host, out):
    # Re-pin each altered recording so a stale outer digest cannot explain its rejection.
    for label, missing in (("no-signature", "baseline/manifest.sig"),
                           ("no-runtime", "Host.runtimeconfig.json"), ("wrong-sdk", None)):
        copy = out / label / "host"
        for folder in ("install", "Candidates"):
            shutil.copytree(host / folder, copy / folder)
        trace = "data/Documents/receipts.jsonl"
        (copy / trace).parent.mkdir(parents=True)
        shutil.copyfile(host / trace, copy / trace)
        result = json.loads((host / "result.json").read_bytes())
        plan = (host / "expected.json").read_bytes()
        if missing:
            (copy / "install" / missing).unlink()
            del result["frozen"][missing]
            reason = "complete installed file set"
        else:
            plan = json.dumps(json.loads(plan) | {"sdkBuildId": "0" * 64}).encode()
            result["planPin"] = sha(plan)
            reason = "SDK build ID does not match"
        (copy / "expected.json").write_bytes(plan)
        data = json.dumps(result).encode()
        (copy / "result.json").write_bytes(data)
        destination = out / label / "packed"
        invoke(out, label, out, HERE / "pack.py", "--host", copy, "--pin", sha(data),
               "--out", destination, reject=reason)
        require(not destination.exists(), f"{label}: rejected recording produced output")


def verify(host, pin, out):
    host, out = host.resolve(strict=True), out.resolve()
    require(not out.is_relative_to(ROOT) and not out.is_relative_to(host), "use a new external directory")
    out.mkdir(parents=True, exist_ok=False)
    packed = out / "packed"
    pack = (HERE / "pack.py", "--host", host, "--pin")
    summary = invoke(out, "pack", out, *pack, pin, "--out", packed)
    expected = inventory(host, pin)
    files = expected["files"]
    archive = packed / "NovaIosProbe.zip"
    original = unpack(archive, out / "clean", files)
    manifest = (original / "manifest.json").read_bytes()
    require(json.loads(manifest) == expected, "manifest differs from input records")
    require({p.relative_to(original).as_posix(): sha(p.read_bytes()) for p in original.rglob("*")
             if p.is_file() and p.name != "manifest.json"} == files, "different extracted bytes")
    report = (packed / "summary.json").read_bytes()
    digest = sha(archive.read_bytes())
    measured = dict(sha256=digest, bytes=archive.stat().st_size, files=35, manifest=sha(manifest), repeated=True)
    require(summary == json.loads(report) == measured and summary["repeated"] is True, "wrong summary")

    def replay(label, folder, reject=None):
        # Never execute an archive-supplied replacement for either Python entry point.
        for name in ("Check.py", f"{IOS}/check_receipts.py"):
            require(sha((folder / name).read_bytes()) == files[name], f"untrusted {name}")
        return invoke(out, label, folder, "Check.py", reject=reject)

    record = replay("clean", original)
    host_report = dict(status="matched_offline_only", family="host", starts=5, events=14,
                       deviceExecution="not_run", distributionApproved=False)
    require(json.dumps(record, sort_keys=True) == json.dumps(dict(verifiedFiles=34, example=host_report), sort_keys=True),
            "unexpected host replay")

    wrong = ("1" if pin[0] == "0" else "0") + pin[1:]
    invoke(out, "wrong-pin", out, *pack, wrong, "--out", out / "wrong-pin", reject="file pin mismatch")
    require(not (out / "wrong-pin").exists(), "wrong pin produced output")
    invoke(out, "reuse", out, *pack, pin, "--out", packed, reject="use a new output")
    require(sha(archive.read_bytes()) == digest and (packed / "summary.json").read_bytes() == report,
            "reused output changed")
    reject_recordings(host, out)

    source = "probes/refactor/startup/Rule/B.cs"
    missing = unpack(archive, out / "missing", files)
    (missing / source).unlink()
    replay("missing", missing, source)
    changed = unpack(archive, out / "changed", files)
    content = (original / source).read_bytes()
    (changed / source).write_bytes(bytes([content[0] ^ 1]) + content[1:])
    replay("changed", changed, source)
    extra = unpack(archive, out / "extra", files)
    (extra / "extra.txt").write_text("unexpected", encoding="utf8")
    replay("extra", extra, "extra.txt")

    # Same JSON events, new bytes and a matching inventory. The independent trace pin must still reject it.
    trace = b" " + (original / TRACE).read_bytes()
    updated = expected | {"files": files | {TRACE: sha(trace)}}
    replacements = {TRACE: trace, "manifest.json": json.dumps(updated).encode()}
    repacked = out / "repacked.zip"
    with zipfile.ZipFile(archive) as src, zipfile.ZipFile(repacked, "x") as dst:
        for member in src.infolist():
            key = member.filename.removeprefix(PREFIX)
            dst.writestr(member, replacements[key] if key in replacements else src.read(member))
    replay("repacked", unpack(repacked, out / "repacked", files), "file pin mismatch")
    require(replay("restored", unpack(archive, out / "restored", files)) == record, "recovery failed")
    return dict(archive=summary, replay=record, rejected=9, restored=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        print(json.dumps(verify(args.host, args.pin, args.out), sort_keys=True))
    except (KeyError, OSError, TypeError, ValueError, zipfile.BadZipFile, subprocess.TimeoutExpired) as error:
        parser.error(str(error))
