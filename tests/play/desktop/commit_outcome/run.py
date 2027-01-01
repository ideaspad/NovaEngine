"""Probe journal commit errors in private desktop saves and audit the retained observations."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
from time import perf_counter_ns

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from store_cut import capture
from store_cut.capture import BOOT, ROOT, UPDATE, application, archive, parse, read, require
from commit_outcome.proof import EXPECTED, PHASES, observations

CASES = tuple(EXPECTED)
PROBE = ("Outcome.cs", "Outcome.csproj")


def instrument(raw):
    """Bracket just the journal flush and replace. No edits to the installed selector."""
    write = b"        Write(temp, bytes);"
    move = b"        File.Move(temp, Journal, overwrite: true);"
    nl = b"\r\n" if b"\r\n" in raw else b"\n"
    require(raw.count(write) == raw.count(move) == 1, "ambiguous journal commit")

    def hook(point):
        return b'        Outcome.Fault(step, "' + point + b'", Journal, next.Attempt);'

    old = write + nl + move
    legacy_temp = b'        string temp = Path.Combine(root, step + "-" + Guid.NewGuid().ToString("N") + ".next");'
    if b"TakeConfirmation" not in raw and raw.count(legacy_temp + nl + old) == 1:
        return raw.replace(old, nl.join((hook(b"before-write"), write, hook(b"before-move"),
                                        move, hook(b"after-move"))))
    # The optional draft skips the write, never the move. Keep before-write
    # inside the braced fallback so instrumentation cannot change control flow.
    prefix = (b'        string? temp = step == "confirm" ? TakeConfirmation(bytes) : null;',
              b"        if (temp == null)", b"        {", b"            temp = DraftPath(step);")
    fallback = (*prefix, b"    " + write, b"        }")
    region = nl.join((*fallback, move))
    require(raw.count(region) == 1, "ambiguous journal commit")
    return raw.replace(region, nl.join((*prefix, b"    " + hook(b"before-write"), *fallback[-2:],
                                        hook(b"before-move"), move, hook(b"after-move"))))


def inputs(public, pin, builds):
    pairs = capture.pairs(public, pin, builds)
    boot = read(BOOT / "BusinessBoot.cs")
    for label in pairs:
        require(read(builds / label / "work/host/boot/BusinessBoot.cs") == boot, "different health reporter")
    return pairs


def build(out, dotnet):
    work = out / "work"
    work.mkdir()
    for name in PROBE:
        shutil.copyfile(HERE / name, work / name)
    shutil.copyfile(BOOT / "BusinessFormat.cs", work / "BusinessFormat.cs")
    (work / "BusinessStore.cs").write_bytes(instrument(read(BOOT / "BusinessStore.cs")))
    compiler = application.Compiler(work, dotnet)
    target = compiler.compile("cpu", work / "Outcome.csproj")
    return [dotnet, target / "CommitOutcome.dll"], compiler.env


def execute(folder, pair, case, command, env):
    """Four independent processes use one uninterrupted save. Only staging receives the candidate path."""
    app, candidate, trust, pins = pair
    folder.mkdir(parents=True)
    save = folder / "save"
    args = [app, save, trust, pins["host"], pins["original"], pins["files"]["manifest.json"]]
    first = "health-retry" if case.startswith("health-") else "read"
    log = []
    for phase, mode in zip(PHASES, ("stage", case, first, "read"), strict=True):
        line = [*command, mode, *args]
        if phase == "stage":
            line.append(candidate)
        start = perf_counter_ns()
        with (folder / (phase + ".err")).open("xb") as err, (folder / (phase + ".json")).open("xb") as response:
            with subprocess.Popen(line, cwd=folder, env=env, stdin=subprocess.DEVNULL, stdout=response, stderr=err,
                                  creationflags=subprocess.CREATE_NO_WINDOW) as process:
                try:
                    code = process.wait(timeout=45)
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait(timeout=15)
        log.append(dict(pid=process.pid, start=start, end=perf_counter_ns(), exit=code))
        require(code == 0 and parse(read(folder / (phase + ".json")))["pid"] == process.pid,
                "probe failed: " + str(folder / (phase + ".err")))
        if phase != "second":
            shutil.copytree(save, folder / phase)
    application.save(folder / "processes.json", log)


def evidence(out, pairs, pin):
    work = out / "work"
    require(read(work / "BusinessStore.cs") == instrument(read(BOOT / "BusinessStore.cs"))
            and read(work / "BusinessFormat.cs") == read(BOOT / "BusinessFormat.cs"), "different instrumented store")
    for name in PROBE:
        require(read(work / name) == read(HERE / name), "different probe source")
    files = (*PROBE, "run.py", "proof.py")
    records = {}
    for label, (_, _, _, pins) in pairs.items():
        results = {case: observations(out / label / case, label, case, pins) for case in CASES}
        records[label] = dict(inputs=pins, results=results)
    return dict(schema="nova.desktop.commit-outcome.v1", scope="CPU-only", publicPin=pin, records=records,
                original={name: archive.digest(BOOT / name) for name in (*capture.SOURCES, "BusinessBoot.cs")},
                driver={name: archive.digest(HERE / name) for name in files},
                shared=archive.digest(Path(capture.__file__)), injected=archive.digest(work / "BusinessStore.cs"),
                probe=archive.digest(archive.plain(work / "compiled/cpu/CommitOutcome.dll")))


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--public", type=Path, required=True, action=application.Once)
    parser.add_argument("--pin", required=True, action=application.Once)
    parser.add_argument("--build-root", type=Path, required=True, action=application.Once)
    parser.add_argument("--dotnet", type=Path, action=application.Once)
    parser.add_argument("--result-pin", action=application.Once)
    operation = parser.add_mutually_exclusive_group(required=True)
    operation.add_argument("--out", type=Path, action=application.Once)
    operation.add_argument("--check", type=Path, action=application.Once)
    args = parser.parse_args(argv)
    if bool(args.dotnet) != bool(args.out) or bool(args.result_pin) != bool(args.check):
        parser.error("use --out with --dotnet or --check with --result-pin")
    api = UPDATE["build_game"]
    public, builds = api.plain_path(args.public), api.plain_path(args.build_root)
    pairs = inputs(public, args.pin, builds)
    if args.check:
        out = api.plain_path(args.check)
        raw = read(out / "result.json", args.result_pin)
    else:
        exe = api.plain_path(args.dotnet)
        protected = [ROOT, builds, public.parent, exe.parent]
        for app, candidate, _, _ in pairs.values():
            protected.extend((app, candidate))
        out = application.fresh(api, args.out, *protected)
        out.mkdir(parents=True)
        command, env = build(out, exe)
        for label, pair in pairs.items():
            for case in CASES:
                execute(out / label / case, pair, case, command, env)
        require(inputs(public, args.pin, builds) == pairs, "changed sealed inputs")
    report = evidence(out, pairs, args.pin)
    data = archive.canonical(report) + b"\n"
    if args.check:
        require(raw == data, "changed observations")
    else:
        with (out / "result.json").open("xb") as stream:
            stream.write(data)
    return dict(ok=True, scope=report["scope"], cases=len(pairs) * len(CASES),
                operation="check" if args.check else "run", pin=archive.sha(data))


if __name__ == "__main__":
    try:
        print(json.dumps(main(sys.argv[1:])))
    except (KeyError, OSError, RuntimeError, TypeError, IndexError, ValueError, AttributeError,
            subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, error=str(error))), file=sys.stderr)
        sys.exit(2)
