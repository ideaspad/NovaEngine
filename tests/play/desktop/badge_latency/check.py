"""Exercise production badge replacements in private, instrumented .NET processes."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tests/play/flow/badge"))
try:
    from replay import dump, encode, require, sha, snapshot
    from run import TARGET_SDK, _environment, execute
finally:
    del sys.path[0]

BASE = "89d13e6bf23993156f242d3073750fc89d696ad85a52fbf2c3c2fd4bc68a5136"
SOURCE = "Application/Badge/BadgeAccount.cs"
ORDER = ["credential", "ledger", "ledger", "progress", "credential"]
EMPTY = dict(requestId="", won=False, crystals=0, minimum=0, state="unclaimed")


def instrument(data, baseline):
    source = data.decode("utf-8")
    key = "path" if baseline else "target"
    flush = "stream.Flush(flushToDisk: true);"
    move = f"File.Move(temp, {key}, overwrite: true);"
    require(source.count(flush) == source.count(move) == 1, "review instrumentation positions")
    source = source.replace(flush, f"Probe.BeforeFlush(); {flush} Probe.AfterFlush();")
    return source.replace(move, f"{move} Probe.Moved({key});").encode()


def build(out, net, name, path):
    src = out / name
    src.mkdir()
    raw = path.read_bytes()
    if name == "original":
        require(sha(raw) == BASE, "wrong sealed A source")
    patched = instrument(raw, name == "original")
    (src / "BadgeAccount.cs").write_bytes(patched)
    shutil.copyfile(HERE / "Probe.cs", src / "Probe.cs")
    proj = src / "Latency.csproj"
    proj.write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><TargetFramework>net10.0</TargetFramework>'
                    '<OutputType>Exe</OutputType><UseAppHost>false</UseAppHost><Nullable>enable</Nullable>'
                    '<TreatWarningsAsErrors>true</TreatWarningsAsErrors></PropertyGroup></Project>', encoding="utf-8")
    execute(out, f"build-{name}", net, net, "build", proj, "-c", "Release", "-o", src / "bin",
            "--configfile", out / "NuGet.Config", "--disable-build-servers", "-m:1", "-p:UseSharedCompilation=false",
            "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false", "-p:NuGetAudit=false",
            "-p:ImportDirectoryPackagesProps=false")
    return dict(source=sha(raw), instrumented=sha(patched), program=sha((src / "bin/Latency.dll").read_bytes()))


def run(out, net, name, save, gems, delay=0, fail=0, cut=0):
    cmd = [net, out / name / "bin/Latency.dll", save, gems, delay, fail, cut]
    proc = subprocess.run(list(map(str, cmd)), cwd=out, capture_output=True, timeout=45, env=_environment(out, net))
    with (out / "cases.jsonl").open("ab") as log:
        log.write(dump(dict(cmd=proc.args, code=proc.returncode, stdout=proc.stdout.decode("utf8"),
                            stderr=proc.stderr.decode("utf8", "replace"))) + b"\n")
    require(proc.returncode == (71 if cut else 0), f"failed {save}, see cases.jsonl")
    if not cut:
        return json.loads(proc.stdout)


def validate(save, minimum, gems, step):
    raw = snapshot(save)
    request = json.loads(raw["credential"])["data"]["requestId"]
    require(len(request) == (32 if step else 0), "missing credential")
    outcome = "claimed" if gems >= minimum else "rejected"
    ticket = dict(requestId=request, won=True, crystals=gems, minimum=minimum, state=outcome)
    pending = dict(ticket, state="pending")
    ledger = dict(balance=int(step >= 3 and outcome == "claimed"),
                  requests=[] if step < 2 else [pending if step == 2 else ticket])
    docs = dict(ledger=ledger, credential=EMPTY if not step else pending if step < 5 else ticket,
                progress=ticket if step >= 4 else EMPTY)
    require(raw == {kind: encode(kind, doc) for kind, doc in docs.items()}, f"wrong boundary {save} {step}")
    return request


def recovery(out, net, version, gems, step):
    minimum = 6 if version == "A" else 8
    save = out / f"cut-{version}-{gems}-{step}"
    run(out, net, version, save, gems, cut=step)
    request = validate(save, minimum, gems, step)
    reader = "original" if version == "B" else "B"
    results = run(out, net, reader, save, "recover")
    final = validate(save, minimum, gems, 0 if step == 1 else 5)
    require(final == ("" if step == 1 else request), "wrong request after restart")
    outcome = "unclaimed" if step == 1 else "claimed" if gems >= minimum else "rejected"
    require(results == [dict(Status=outcome, RequestId=final, Balance=int(outcome == "claimed"),
                             Requests=int(step >= 2), Credited=False)] * 2, "wrong recovered credit")
    return dict(save=save.name, reader=reader, result=results[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for opt in ("out", "dotnet", "original"):
        parser.add_argument("--" + opt, required=True, type=lambda s: Path(s).resolve())
    args = parser.parse_args()
    out, net = args.out, args.dotnet
    require(not out.exists() and not any(out.is_relative_to(p) for p in (ROOT, net.parent, args.original.parent)),
            "choose a fresh external output")
    out.mkdir(parents=True)
    (out / "global.json").write_bytes(dump(dict(sdk=dict(version=TARGET_SDK, rollForward="disable"))))
    (out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    require(execute(out, "version", net, net, "--version") == TARGET_SDK, "wrong SDK")
    sources = dict(original=args.original, A=ROOT / "games/Starfall" / SOURCE,
                   B=ROOT / "games/updates/Starfall/B" / SOURCE)
    builds = {v: build(out, net, v, path) for v, path in sources.items()}
    samples = []
    for delay in (0, 175):
        for version in sources:
            save = out / f"timing-{version}-{delay}"
            row = run(out, net, version, save, 8, delay)
            request = validate(save, 8 if version == "B" else 6, 8, 5)
            require(row["started"] == row["flushed"] == 5 and row["active"] == 0 and row["published"] == ORDER,
                    "flushes or publication order")
            require(row["answer"] == dict(Status="claimed", RequestId=request, Balance=1, Requests=1, Credited=True),
                    "incorrect first result")
            if delay:
                require((row["peak"] == 1) == (version == "original"), "no overlap under delayed I/O")
            samples.append(dict(version=version, delayMs=delay, **row))
    failures, cuts = [], []
    for version in ("A", "B"):
        for step in range(1, 6):
            save = out / f"fail-{version}-{step}"
            row = run(out, net, version, save, 8, fail=step)
            require(row["published"] == [] and row["active"] == 0 and row["flushed"] == 4 and
                    not list(save.rglob("*.tmp")), "incomplete cleanup")
            require(row["answer"]["Status"] == "pending" and not row["answer"]["Credited"], "premature feedback")
            validate(save, 8 if version == "B" else 6, 8, 0)
            failures.append(row)
            for gems in (6, 7, 8):
                cuts.append(recovery(out, net, version, gems, step))
    result = dict(cpuOnly=True, builds=builds, samples=samples, failures=failures, cuts=cuts)
    report = out / "summary.json"
    report.write_bytes(dump(result))
    print(json.dumps(dict(pin=sha(report.read_bytes()), cutCount=len(cuts), failureCount=len(failures),
                          ms=[round(r["ms"], 2) for r in samples])))


if __name__ == "__main__":
    main()
