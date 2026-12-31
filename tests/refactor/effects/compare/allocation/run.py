"""CPU allocation probe. Capture once on Windows, then verify the archive with Python only."""
import argparse
import gzip
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys


HERE = Path(__file__).resolve().parent
OLD = "72a5fc66b3314fe5294f41718f5b1e5811bfecbf41ec2ceaae3f06d8131aa40a"
COMMANDS = "140979cf9990f09c9ac428956c1e058a115ea8b314c13daf7e43190de2154886"
WARM, SAMPLES = 1200, 3000
COLUMNS = ("stepAndRead", "uiFrame", "layout", "composition", "present", "total")
SERVICE = {"NovaUiBinding.dll", "NovaGlyphs.dll", "NovaEffects.dll", "NovaFxLegacy.dll"}
CHANGES = {"sdk/presentation/ui/Nova.Ui.cs": "Nova.Ui.dll",
           "sdk/presentation/vfx/compose/Nova.Composition.cs": "Nova.Composition.dll"}
MANAGED = {"Game.Types.dll", "Nova.Effects.dll", "Nova.Assets.dll", *CHANGES.values()}
HOST = {"Measure.dll", "Measure.runtimeconfig.json", "Measure.deps.json"}
REPORTS = ("managed/summary.json", "managed/compose/summary.json", "managed/compose/ui/summary.json")
SAMPLE = "tests/refactor/effects/compare/sample/"
COUNT = struct.Struct("<Q6q")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as f:
        return file_digest(f, "sha256").hexdigest()


def read(path, pin):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pin, f"wrong digest: {path}")
    return json.loads(raw)


def inventory(root):
    files = {}
    for item in sorted(root.rglob("*")):
        require(not item.is_symlink() and item.resolve().is_relative_to(root.resolve()), f"link: {item}")
        if item.is_file():
            files[item.relative_to(root).as_posix()] = digest(item)
    return files


def install(path, pin):
    doc = read(path / "prepared.json", pin)
    require(doc["task"] == "RFFX-03", "unexpected task")
    app = doc["apps"]["plain"]
    require(app == inventory(path / "runtime/plain"), "plain deployment changed")
    require(app["Consumer.dll"] == doc["buildId"] and app["data/catalog.json"] == doc["contentRevision"],
            "package identity changed")
    managed = read(path / REPORTS[0], doc["reports"][REPORTS[0]])
    base = read(path / REPORTS[1], managed["baseline"])
    ui = read(path / REPORTS[2], base["ui"])
    require(all(app[k] == managed["files"][k] for k in MANAGED), "inconsistent installed references")
    require(all(app[k] == base["files"]["package"][k] for k in MANAGED)
            and app["Nova.Ui.dll"] == ui["files"]["Nova.Ui.dll"], "wrong SDK lineage")
    inputs = {**managed["inputs"], **ui["inputs"]}
    sample = {key.removeprefix(SAMPLE): value for key, value in inputs.items() if key.startswith(SAMPLE)}
    require(sample == inventory(path / "managed/sample"), "sample changed")
    return doc, inputs


def changed(a, b):
    require(a.keys() == b.keys(), "different file sets")
    return {key for key, value in a.items() if value != b[key]}


def pair(before, after):
    a, left = before
    b, right = after
    require(all(a[key] == b[key] for key in ("buildId", "contentRevision", "gpu", "dotnet", "runner")),
            "different consumer, package, toolchain or runner")
    sources = changed(left, right)
    require(sources and sources <= CHANGES.keys(), "expected only Composition or UI source changes")
    different = changed(a["apps"]["plain"], b["apps"]["plain"])
    require(different <= SERVICE | {"NovaCompose.dll", *CHANGES.values()}, "unrelated package or DLL change")
    require(all(CHANGES[k] in different for k in sources), "changed source has no new DLL")
    return dict(sources=sorted(sources), differentFiles=sorted(different),
                serviceIdentical={name: name not in different for name in sorted(SERVICE)})


def exact(stream, n):
    raw = stream.read(n)
    require(len(raw) == n, "truncated frame")
    return raw


def frames(folder):
    with (folder / "counts.bin").open("rb") as counts, gzip.open(folder / "frames.gz") as raw:
        previous = 0
        for tick in range(1, WARM + SAMPLES + 1):
            index, *points = COUNT.unpack(exact(counts, COUNT.size))
            require(index == tick and previous <= points[0] and points == sorted(points), "counter sequence")
            previous = points[-1]
            parts = []
            for _ in range(3):
                n, = struct.unpack("<I", exact(raw, 4))
                require(0 < n <= 16 * 1024 * 1024, "invalid frame size")
                parts.append(exact(raw, n))
            yield tick, points, parts
        require(not counts.read(1) and not raw.read(1), "trailing frames")


def compare(old, new):
    totals = [[0] * len(COLUMNS) for _ in range(2)]
    streams = [sha256() for _ in range(3)]
    legacy = sha256()
    for a, b in zip(frames(old), frames(new), strict=True):
        tick, _, parts = a
        require(parts == b[2], f"frame {tick} changed commands, layout or effects")
        commands, layout, effects = parts
        require(len(commands) % 40 == 0 and json.loads(layout)["Layout"]["Frame"] == tick, "wrong layout")
        fx = json.loads(effects)
        phase = (tick - 1) % 5
        event = 1 + (tick - 1) // 5 if phase < 2 else 0
        require(fx["Input"]["EventId"] == event and fx["Input"]["DeltaUs"] == 125000 and
                fx["Right"]["Report"]["Tick"] == tick and fx["Right"]["Report"]["Live"] == (12 if phase < 4 else 0)
                and fx["Left"]["Report"]["Live"] == 0, "wrong workload")
        legacy.update(commands)
        for h, payload in zip(streams, parts):
            h.update(struct.pack("<I", len(payload)))
            h.update(payload)
        if tick > WARM:
            for total, (_, values, _) in zip(totals, (a, b)):
                for i in range(len(values) - 1):
                    total[i] += values[i + 1] - values[i]
                total[-1] += values[-1] - values[0]
    require(legacy.hexdigest() == COMMANDS, "original CPU command sequence changed")
    rows = {name: dict(zip(COLUMNS, counts)) for name, counts in zip(("old", "new"), totals)}
    return dict(commands=legacy.hexdigest(), streams=dict(zip(("commands", "layout", "effects"),
                [h.hexdigest() for h in streams])), bytes=rows,
                bytesPerFrame={k: {n: v / SAMPLES for n, v in row.items()} for k, row in rows.items()})


def analyze(root, pins):
    require(pins["old"] == OLD and pins["new"] != OLD, "wrong p05 or same installation")
    old, new = (install(root / label, pins[label]) for label in ("old", "new"))
    changes = pair(old, new)
    for label, (manifest, _) in (("old", old), ("new", new)):
        expected = {key: digest(root / "bin" / key) for key in HOST}
        expected.update({key: manifest["apps"]["plain"][key] for key in MANAGED})
        expected.update({key: old[0]["apps"]["plain"][key] for key in SERVICE})
        require(inventory(root / "apps" / label) == expected, "wrong CPU deployment")
        for side, service in (("A", "NovaFxLegacy.dll"), ("B", "NovaEffects.dll")):
            loaded = json.loads((root / (label + "-" + side) / "output.log").read_bytes())
            require(loaded == ["Nova.Ui.dll", "Nova.Composition.dll", "NovaUiBinding.dll", "NovaGlyphs.dll", service],
                    "wrong local runtime modules")
    sides = {side: compare(root / ("old-" + side), root / ("new-" + side)) for side in "AB"}
    return dict(warmup=WARM, samples=SAMPLES, changes=changes, sides=sides)


def verify(root, pin):
    report = read(root / "summary.json", pin)
    require(inventory(root) == {**report["files"], "summary.json": pin}, "evidence changed")
    require(analyze(root, report["pins"]) == report["result"], "allocation result changed")
    return report


def capture(options):
    old, new, dotnet = [p.resolve(strict=True) for p in (options.old, options.new, options.dotnet)]
    require(old.name == new.name == "prepared.json" and not old.samefile(new), "distinct prepared.json required")
    pins = dict(old=options.old_pin, new=options.new_pin)
    require(pins["old"] == OLD and pins["new"] != OLD, "original p05 and a new build required")
    baseline = install(old.parent, OLD)
    pair(baseline, install(new.parent, pins["new"]))
    doc = baseline[0]
    require(digest(dotnet) == doc["dotnet"], "wrong dotnet")
    root = options.out.resolve()
    require(not os.path.lexists(options.out) and not any(root.is_relative_to(path) for path in
            (HERE.parents[4], old.parent, new.parent, dotnet.parent)), "use a fresh output outside inputs")
    root.mkdir(parents=True)
    for tag, path in (("old", old.parent), ("new", new.parent)):
        for name in ("prepared.json", *REPORTS, "managed/sample", "runtime/plain"):
            dst = root / tag / name
            dst.parent.mkdir(exist_ok=True, parents=True)
            (shutil.copytree if (path / name).is_dir() else shutil.copyfile)(path / name, dst)
        install(root / tag, pins[tag])

    tmp = root / "temp"
    tmp.mkdir()
    host = str(dotnet.parent)
    env = dict(os.environ, PATH=os.pathsep.join((host, os.environ["SystemRoot"] + "/System32")),
               DOTNET_ROOT=host, DOTNET_ROOT_X64=host, DOTNET_CLI_HOME=str(tmp), DOTNET_NOLOGO="1",
               DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_PROCESSOR_COUNT="2",
               TEMP=str(tmp), TMP=str(tmp), NUGET_PACKAGES=str(tmp / "packages"),
               APPDATA=str(tmp / "Roaming"), LOCALAPPDATA=str(tmp / "Local"))

    def call(cwd, *args):
        argv = [str(dotnet), *map(str, args)]
        result = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
        (cwd / "output.log").write_bytes(result.stdout)
        with (root / "commands.jsonl").open("a", encoding="utf-8") as log:
            print(json.dumps(dict(command=argv, cwd=str(cwd), exit=result.returncode)), file=log)
        require(result.returncode == 0, f"see {cwd / 'output.log'}")

    for name in ("Measure.cs", "Measure.csproj", "run.py"):
        shutil.copyfile(HERE / name, root / name)
    (root / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    base = root / "old/runtime/plain"
    call(root, "build", "Measure.csproj", "--disable-build-servers", "-m:1", "-c", "Release", "-o", root / "bin",
         "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
         f"-p:Sample={root / 'old/managed/sample'}", f"-p:Plain={base}", f"-p:RestoreConfigFile={root / 'NuGet.Config'}")
    for tag in ("old", "new"):
        app = root / "apps" / tag
        app.mkdir(parents=True)
        for name in MANAGED | SERVICE | HOST:
            src = base if name in SERVICE else root / "bin" if name in HOST else root / tag / "runtime/plain"
            shutil.copyfile(src / name, app / name)
        for side in "AB":
            cwd = root / f"{tag}-{side}"
            cwd.mkdir()
            call(cwd, app / "Measure.dll", root / tag / "runtime/plain/data", doc["buildId"], doc["contentRevision"], side)
    result = analyze(root, pins)
    report = dict(pins=pins, argv=sys.orig_argv, files=inventory(root), result=result)
    summary = root / "summary.json"
    with summary.open("x", encoding="utf-8") as f:
        json.dump(report, f, sort_keys=True, indent=2)
    return digest(summary)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("old", "new", "dotnet", "out", "verify"):
        parser.add_argument("--" + name, type=Path)
    for name in ("old-pin", "new-pin", "pin"):
        parser.add_argument("--" + name)
    args = parser.parse_args()
    capture_args = (args.old, args.old_pin, args.new, args.new_pin, args.out, args.dotnet)
    if args.verify and args.pin and not any(capture_args):
        verify(args.verify.resolve(strict=True), args.pin)
        print("Verified", args.pin)
    elif not args.verify and not args.pin and all(capture_args):
        print("summary.json", capture(args))
    else:
        parser.error("use --old --old-pin --new --new-pin --out --dotnet, or --verify --pin")


if __name__ == "__main__":
    main()
