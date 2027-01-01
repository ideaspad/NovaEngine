"""Measure pinned Starfall modules on a common CPU-only host fixture."""
import argparse
import json
from pathlib import Path
import re
import shutil
from statistics import median
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
try:
    from measure import ROOT, digest, environment, run
finally:
    del sys.path[0]


def summarize(rows):
    def stats(values):
        return dict(median=median(values), worst=max(values))

    result = {k: stats([r[k] for r in rows]) for k in
              ("processToHangarNs", "createNs", "firstShownNs", "readNs", "readBytes")}
    for step in ("first", "press", "launch", "next"):
        result[step] = {k: stats([r[step][k] for r in rows]) for k in rows[0][step]}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("dotnet", "app", "out"):
        parser.add_argument("--" + name, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--module", nargs=3, metavar=("LABEL", "DLL", "SHA256"), action="append", required=True)
    parser.add_argument("--rounds", type=int, default=16)
    parser.add_argument("--cpu", type=int, help="optional Windows logical CPU for the probe process only")
    args = parser.parse_args()
    out, app, dotnet = args.out, args.app, args.dotnet
    modules = {}
    for label, dll, pin in args.module:
        path = Path(dll).resolve(strict=True)
        if not re.fullmatch("[a-zA-Z0-9_-]+", label) or label in modules or digest(path) != pin:
            parser.error("use distinct labels and exact lowercase module hashes")
        modules[label] = path
    if len(modules) < 2 or args.rounds < 2:
        parser.error("compare at least two modules in at least two rounds")
    if out.exists() or any(out.is_relative_to(p) for p in (ROOT, app, dotnet.parent)):
        parser.error("use a fresh external output directory")
    config = json.loads((app / "application.json").read_bytes())
    content = config["content"]
    if config["project"] != "starfall" or (config["profile"], content) not in (
            ("pack", "delivery"), ("preview", "project")):
        parser.error("expected a Starfall pack or preview fixture")

    def inputs():
        files = [*app.glob("*.dll"), app / "application.json",
                 *(p for p in (app / content).rglob("*") if p.is_file())]
        return dict(host={p.relative_to(app).as_posix(): digest(p) for p in sorted(files)},
                    modules={label: digest(path) for label, path in modules.items()})

    before = inputs()
    env = environment(dotnet, out)
    (out / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf8")
    for name in ("ApplicationProbe.cs", "ApplicationProbe.csproj"):
        shutil.copyfile(HERE / name, out / name)
    subprocess.run([dotnet, "build", "ApplicationProbe.csproj", "-c", "Release", "-p:HostBin=" + str(app),
                    "--disable-build-servers"], env=env, cwd=out, check=True, timeout=180)
    probe = out / "bin/Release/net10.0/ApplicationProbe.dll"
    samples = out / "samples.jsonl"
    groups = {name: [] for name in modules}
    labels = list(modules)
    with samples.open("x", encoding="utf8") as stream:
        for i in range(args.rounds):
            offset = i % len(labels)
            for label in labels[offset:] + labels[:offset]:
                save = out / "saves" / str(i) / label
                save.mkdir(parents=True)
                affinity = [] if args.cpu is None else [str(args.cpu)]
                ready, row = run(dotnet, probe, env, app, modules[label], save, *affinity)
                row["processToHangarNs"] = ready
                groups[label].append(row)
                print(json.dumps(dict(round=i, module=label, **row)), file=stream, flush=True)
    commands = {(r["flight"], r["delayed"]) for rows in groups.values() for r in rows}
    # Keep failure injection out of the timing series and off the input files.
    recovery = {}
    fixture = out / "recovery"
    fixture.mkdir()
    shutil.copyfile(app / "application.json", fixture / "application.json")
    shutil.copytree(app / content, fixture / content)
    for label, module in modules.items():
        save = out / "saves" / "recovery" / label
        save.mkdir(parents=True)
        _, row = run(dotnet, probe, env, fixture, module, save, "blocked")
        if not row["blocked"] or (row["flight"], row["delayed"]) not in commands:
            raise ValueError("failed to launch after restoring access")
        recovery[label] = row
    if len(commands) != 1 or before != inputs():
        raise ValueError("drawing diverged or inputs changed")
    flight, delayed = commands.pop()
    stats = {label: summarize(rows) for label, rows in groups.items()}
    report = out / "report.json"
    result = dict(inputs=before, profile=config["profile"], rounds=args.rounds, cpuOnly=True, cpu=args.cpu, probe=digest(probe),
                  flight=flight, delayed=delayed, samples=digest(samples), recovery=recovery, stats=stats)
    report.write_text(json.dumps(result, indent=2), encoding="utf8")
    print(json.dumps(dict(pin=digest(report), launch={k: v["launch"] for k, v in stats.items()})))


if __name__ == "__main__":
    main()
