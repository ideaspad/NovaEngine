"""PLRACE CPU comparison of S4 project edits. Use two preview sessions or two installed preview apps."""
import argparse
import gzip
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
from statistics import median
import subprocess
import sys
from time import perf_counter

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SCALE = ROOT / "tests/play/edit/scale"
sys.path.insert(0, str(SCALE))
from cases import Fixture, GAMES, EXTRA, INACTIVE, check, encode, digest, pointer

LEDGER = "assets.ids.json"
DLLS = ("Nova.Language", "Nova.Scene", "Nova.Assets", "Nova.SceneAssets", "Game.Types", "Game.Factory", "SceneClient")


def pin(path):
    return sha256(path.read_bytes()).hexdigest()


def load_sdk(sdk, sdk_pin):
    manifest = sdk / "runtime-sdk.json"
    check(pin(manifest) == sdk_pin, "runtime SDK pin")
    files = json.loads(manifest.read_bytes())["files"]
    check({p.relative_to(sdk).as_posix(): pin(p) for p in sdk.rglob("*") if p.is_file() and p != manifest} == files,
          "runtime SDK content changed")
    auth = sdk / "Authoring"
    project = auth / "ProjectSDK/tools"
    sys.path[:0] = [str(project / name) for name in ("asset_baker", "binding_generator")]
    import nova_baker
    # EditSDK and ProjectSDK share the same base readers. Avoid shadowing either one.
    shared = project / "asset_baker/nova_baker"
    edits = auth / "EditSDK/tools/asset_baker/nova_baker"
    check(all(pin(p) == pin(edits / p.name) for p in shared.glob("*.py") if (edits / p.name).exists()),
          "mismatched project/transaction readers")
    nova_baker.__path__.append(str(edits))
    from nova_baker import incremental, edit_transaction
    check(Path(incremental.__file__) == shared / "incremental.py" and
          Path(edit_transaction.__file__) == edits / "edit_transaction.py", "reader was not installed")
    return pin(auth / "authoring.json")


def project(game, base, install_pin):
    app = (base / "authoring.json").exists()
    sdk = base if app else base / "client"
    manifest = base / ("authoring.json" if app else "session.json")
    meta = json.loads(manifest.read_bytes())
    check((meta["schema"], meta["installPin"], meta["namespace"], meta["profile"]) ==
          ("nova.scene.client.v1", install_pin, game.name, "preview"), "wrong session")
    if app:
        config = json.loads((base / "application.json").read_bytes())
        check(config["profile"] == "preview" and config["project"] == game.name and
              config["authoringPin"] == pin(manifest), "wrong preview binding")
    original = ROOT / "games" / ("Starfall" if game.name == "starfall" else "Starport") / "Application/Project"
    root = base / "project"
    def code(path):
        return {p.relative_to(path).as_posix(): pin(p) for p in path.rglob("*") if p.is_file()}

    check(code(original / "Types") == code(root / "Types") == meta["files"]["code"], "type drift")
    raw = json.loads((root / "nova.project.json").read_bytes())
    decl = raw.pop("declarations")
    check(raw == json.loads((original / "nova.project.json").read_bytes()) and
          pin(root / "types.json") == decl["sha256"] == meta["digest"], "declaration drift")
    defs = {LEDGER, "Assets/" + game.prefab + ".json", "Assets/" + game.scene + ".json"}
    check(all(pin(original / name) == pin(root / name) for name in defs), "requires unedited formal sources")
    check({p.relative_to(root).as_posix() for p in (root / "Assets").rglob("*") if p.is_file()} == defs - {LEDGER},
          "asset membership")
    scene = json.loads((root / "Assets" / (game.scene + ".json")).read_bytes())
    check([o["localId"] for o in scene["children"]] == ["16", "17", "18"], "wrong placement baseline")
    files = {"project/" + name: pin(root / name) for name in defs | {"nova.project.json", "types.json"}}
    libs = {name + ".dll": pin(sdk / (name + ".dll")) for name in DLLS}
    check(all(v == meta["files"]["client"][k] for k, v in libs.items()), "client changed")
    return sdk, dict(files=files, libraries=libs, session=pin(manifest), profile="app" if app else "session",
                     applicationSdk=config["sdkId"] if app else None)


def build(work, binary, meta, dotnet, game):
    import project_build
    (work / "lib").mkdir(parents=True)
    for name, digest_ in meta["libraries"].items():
        shutil.copyfile(binary / name, work / "lib" / name)
        check(pin(work / "lib" / name) == digest_, "input changed")
    for name in ("Probe.cs", "EditScale.csproj"):
        shutil.copyfile(HERE / name, work / name)
    (work / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    env = project_build._environment(work, dotnet)
    project_build._version(work, dotnet, target=True)
    cmd = [dotnet, "build", "EditScale.csproj", "-c", "Release", "--disable-build-servers", "-m:1",
           "--configfile", work / "NuGet.Config", "-p:Game=" + game.name.upper(), "-p:NuGetAudit=false",
           "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
           "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false"]
    with (work / "build.log").open("xb") as log:
        result = subprocess.run(cmd, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=180)
    check(result.returncode == 0, f"see {work / 'build.log'}")
    folder = work / "bin/Release/net10.0"
    check(all(pin(folder / name) == tag for name, tag in meta["libraries"].items()), "probe binding drift")
    env["PATH"] = ""
    return folder / "EditScale.dll", env


def edit_cases(f, turns):
    game = f.game
    fall = game.name == "starfall"
    base, high = game.original, 80 if fall else 420
    yield "open", base, None
    scene = json.loads((f.root / f.scene).read_bytes())
    if fall:
        # Add the initial override as a separate structural operation.
        scene["children"][2]["overrides"] = [dict(placements=[], node="9", component="11", field="speed", value=base)]
        f.write(f.scene, encode(scene))
        yield "add-override", base, None
    path = ("children", 2, "overrides", 0 if fall else 1, "value")
    for i in range(turns):
        value = high if i % 2 == 0 else base
        f.replace(f.scene, path, value, preserve_time=True)
        yield f"value-{i}", value, None
    f.replace(f.scene, path, -1)
    yield "invalid", value, ("field_out_of_range", f.scene, pointer(path))
    f.replace(f.scene, path, high)
    yield "repair", high, None
    # Move a dependency, do not notify any observer. A stale index must expand.
    old = f.prefab
    f.prefab = "Assets/renamed.json"
    (f.root / old).rename(f.root / f.prefab)
    f.hashes[f.prefab] = f.hashes.pop(old)
    f.sizes[f.prefab] = f.sizes.pop(old)
    yield "renamed", high, None
    link = ("children", 2, "prefab")
    f.replace(f.scene, link + ("key",), "missing")
    yield "bad-edge", high, ("missing_target", f.scene, pointer(link))
    f.replace(f.scene, link + ("key",), game.name + ":" + game.prefab)
    yield "recover-edge", high, None
    if INACTIVE in f.hashes:
        f.replace(INACTIVE, game.field_path, -1 if fall else -10, preserve_time=True)
        yield "missed", high, ("field_out_of_range", INACTIVE, pointer(game.field_path))
        f.replace(INACTIVE, game.field_path, game.edited, preserve_time=True)
        yield "recovered", high, None


def rewrite(f):
    from nova_baker.edit_transaction import snapshot
    name = INACTIVE if INACTIVE in f.hashes else f.prefab
    old = f.root / name
    tmp = f.root.parent / "replacement.json"
    start = perf_counter()
    before = snapshot(f.root)
    middle = perf_counter()
    shutil.copy2(old, tmp)
    os.replace(tmp, old)
    end = perf_counter()
    after = snapshot(f.root)
    elapsed = (perf_counter() - end) + (middle - start)
    check(before.digest != after.digest and before.files == after.files, "same-byte edit was not a new version")
    return dict(before=before.digest, after=after.digest, ms=elapsed * 1000, path=name)


def python_step(session, game, full):
    fault = None
    old = session.graph
    start = perf_counter()
    if full:
        session.clear_index()
    try:
        session.refresh(game.guid)
    except ValueError as exc:
        fault = dict(code=exc.code, file=exc.file, path=pointer(exc.path), offset=exc.offset)
        check(old is not None and old is session.graph, "invalid edit published")
    v = session.graph.resolve(game.guid, ["18"], "9", "11", game.field)
    source = dict(file=v.location.file, path=pointer(v.location.path), layer=v.layer, runtime=v.runtime,
                  typeGuid=v.type_guid, stableId=v.stable_id, chain=list(v.chain))
    current = digest(session.inputs)
    return dict(ms=(perf_counter() - start) * 1000, digest=current, fault=fault, source=source, stats=session.stats)


def counts(f, stats):
    files, decoded = stats["readFiles"], stats["parsedFiles"]
    check(len(files) == stats["readCount"] and len(decoded) == stats["parsedCount"], "reader trace length")
    check(sum(f.sizes[name] for name in files) == stats["bytesRead"], "reader byte accounting")
    check(all(name.startswith("Assets/") and name in f.hashes for name in decoded), "non-definition")
    return dict(mode=stats["mode"], reads=len(files), unique=len(set(files)), parsed=len(decoded),
                unrelatedReads=sum(name.startswith(EXTRA) for name in files),
                unrelatedParsed=sum(name.startswith(EXTRA) for name in decoded),
                inventory=stats["inventoryCount"], ledgerReads=files.count(LEDGER),
                ledgerBytes=f.sizes[LEDGER] * files.count(LEDGER), bytes=stats["bytesRead"])


def state(game, current):
    values = (game.original, game.original, current)
    return [dict(id=str(i), value=v, dx=v / 2 if game.name == "starfall" else 0) for i, v in enumerate(values, 16)]


def validate(f, key, value, bad, baseline, row):
    failed = bad is not None
    old_digest = baseline["digest"] if failed else row["input"]
    require_full = key in ("open", "renamed", "bad-edge", "recover-edge", "missed", "recovered")
    ordinary = key.startswith("value-")
    result = dict(step=key, digest=old_digest, input=row["input"], value=value)
    game = f.game
    for name in ("python", "csharp", "pythonFull", "csharpFull"):
        sample = row[name]
        stats = sample["stats"]
        usage = counts(f, stats)
        check(sample["digest"] == old_digest and sample["source"] == row["csharp"]["source"], f"{key}: source changed")
        fault = sample["fault"]
        error = (fault["code"], fault["file"], fault["path"]) if fault else None
        check(error == bad and fault == row["csharp"]["fault"], f"{key}: diagnostic mismatch {error}")
        if require_full or name.endswith("Full"):
            check(usage["mode"] == "full", f"{key}: insufficient validation")
            if not failed:
                check(set(stats["parsedFiles"]) == {n for n in f.hashes if n.startswith("Assets/")},
                      f"{key}: partial graph on full validation")
        elif ordinary:
            check(usage["mode"] == "incremental" and stats["parsedFiles"] == [f.scene]
                  and usage["unrelatedReads"] == 0, f"{key}: unnecessary work")
            check(f.scene in stats["readFiles"] and usage["inventory"] >= len(f.sizes),
                  f"{key}: missed edit or incomplete inventory")
        elif key == "same-bytes" and INACTIVE in f.hashes:
            check(INACTIVE in stats["readFiles"], "inactive file replacement not checked")
        if name.startswith("csharp"):
            check(sample["state"] == state(game, value), f"{key}: wrong component or first tick")
            check(sample["stale"] == failed, f"{key}: stale token still publishable")
            if failed:
                check(sample["instance"] == baseline["instance"], "failed request replaced the old scene")
        result[name] = dict(ms=sample["ms"], **usage)
    actual = row["csharp"]
    item = actual["source"]
    fallback = key == "open" and game.name == "starfall"
    path = pointer(game.field_path) if fallback else "/children/2/overrides/" + ("0" if game.name == "starfall" else "1") + "/value"
    check(item == dict(file=f.prefab if fallback else f.scene, path=path, layer="field" if fallback else "placement",
                       runtime=value, stableId="1", typeGuid="f" + game.prefix + "000000000001",
                       chain=[game.guid, game.guid[:-1] + "2"]), f"{key}: origin mismatch {item}")
    result.update(instance=row["csharpFull"]["instance"], fault=actual["fault"])
    return result


def measure(work, root, session, game, count, meta, exe, probe, env, turns, trace):
    from nova_baker.incremental import SourceSession
    work.mkdir()
    f = Fixture(root, game, count, session, meta)
    source = SourceSession(root)
    command = [exe, probe, root, game.name + ":" + game.scene, game.guid, game.field]
    report = dict(game=game.name, unrelated=count, rows=[])
    with (work / "probe.log").open("xb") as log:
        start = perf_counter()
        with subprocess.Popen(command, cwd=work, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=log, encoding="utf8") as worker:
            number = 0

            def call(op):
                nonlocal number
                worker.stdin.write(op + "\n")
                worker.stdin.flush()
                line = worker.stdout.readline()
                check(line, f"no reply at {op}, see {work / 'probe.log'}")
                data = json.loads(line)
                number += 1
                check(data["command"] == op and data["number"] == number and data["pid"] == worker.pid, "wrong reply")
                return data["sample"]

            def steps():
                yield from edit_cases(f, turns)
                report["version"] = rewrite(f)
                yield "same-bytes", 80 if game.name == "starfall" else 420, None

            try:
                cold = call("current")
                report.update(pid=worker.pid, processMs=(perf_counter() - start) * 1000, cold=cold)
                check(cold["digest"] == digest(f.hashes) and cold["state"] == state(game, game.original), "cold")
                for key, value, bad in steps():
                    row = dict(step=key, input=digest(f.hashes), game=game.name, unrelated=count)
                    row["csharp"] = call("edit")
                    row["python"] = python_step(source, game, False)
                    costs = {}
                    if key.startswith("value-"):
                        # Compare two no-write requests. Only the checked route sees all inactive changes.
                        current = row["current"] = call("current")
                        check(current["digest"] == row["input"] and current["state"] == state(game, value), "client")
                        for op in ("edit", "scope"):
                            noop = row["noWrite-" + op] = call(op)
                            check(noop["digest"] == row["input"] and noop["state"] == current["state"] and
                                  not noop["stats"]["parsedFiles"] and not noop["fault"], "unexpected no-write read")
                        ledger = row["ledger"] = call("ledger")
                        check(ledger["digest"] == f.hashes[LEDGER] and ledger["bytes"] == 2 * f.sizes[LEDGER], "ledger")
                        costs.update(clientMs=current["ms"], checkedMs=row["noWrite-edit"]["ms"],
                                     scopeMs=row["noWrite-scope"]["ms"], ledgerMs=ledger["ms"])
                    row["pythonFull"] = python_step(source, game, True)
                    row["csharpFull"] = call("full")
                    trace.write(encode(row) + b"\n")
                    last = report["rows"][-1] if report["rows"] else None
                    summary = validate(f, key, value, bad, last, row)
                    report["rows"].append(dict(summary, **costs))
                    if key == "same-bytes":
                        check(last["digest"] == summary["digest"], "same bytes changed content")
                report.update(commands=number)
                worker.stdin.close()
                check(worker.wait(timeout=30) == 0, "probe failed")
            finally:
                if worker.poll() is None:
                    worker.kill()
    ordinary = [s for s in report["rows"] if s["step"].startswith("value-")]
    report["medianMs"] = {name: median(row[name]["ms"] for row in ordinary)
                          for name in ("csharp", "python", "csharpFull", "pythonFull")}
    report["medianMs"].update({name: median(row[name] for row in ordinary)
                               for name in ("clientMs", "checkedMs", "scopeMs", "ledgerMs")})
    (work / "samples.json").write_bytes(encode(report))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("starfall", "starport", "sdk", "dotnet", "out", "sources"):
        parser.add_argument("--" + name, type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--sdk-pin", required=True)
    parser.add_argument("--counts", nargs="+", type=int, default=[0, 4000])
    parser.add_argument("--turns", type=int, default=5)
    args = parser.parse_args()
    check(len(args.counts) == len(set(args.counts)) and all(0 <= n <= 4000 for n in args.counts), "counts")
    check(1 <= args.turns <= 30, "turns")
    for dest in (args.out, args.sources):
        check(not dest.exists(), f"use a fresh directory {dest}")
        for path in (ROOT, args.sdk, args.starfall, args.starport, args.dotnet.parent):
            check(not dest.is_relative_to(path), "overlapping input")
    check(not args.sources.is_relative_to(args.out) and not args.out.is_relative_to(args.sources), "overlapping output")
    prefix = args.sdk / "application-sdk.json"
    if prefix.is_file():
        check(pin(prefix) == args.sdk_pin, "application SDK pin")
        sdk = args.sdk / "RuntimeSDK"
        runtime_pin = json.loads(prefix.read_bytes())["files"]["RuntimeSDK/runtime-sdk.json"]
    else:
        sdk, runtime_pin = args.sdk, args.sdk_pin
    install_pin = load_sdk(sdk, runtime_pin)
    jobs = []
    for game in GAMES:
        src = getattr(args, game.name)
        binary, meta = project(game, src, install_pin)
        if meta["profile"] == "app":
            check(prefix.is_file() and meta["applicationSdk"] == args.sdk_pin, "different application SDK")
        probe, env = build(args.out / game.name / "probe", binary, meta, args.dotnet, game)
        jobs.append((game, src, meta, probe, env))
    check(len({meta["profile"] for _, _, meta, _, _ in jobs}) == 1, "do not mix sessions and applications")
    report = dict(python=sys.version, sdk=args.sdk_pin, runtime=runtime_pin, dotnet=pin(args.dotnet),
                  sources={p.name: pin(p) for p in (HERE / "run.py", HERE / "Probe.cs",
                                                    HERE / "EditScale.csproj", SCALE / "cases.py")}, command=sys.argv,
                  builds={game.name: meta for game, _, meta, _, _ in jobs}, runs=[])
    args.sources.mkdir(parents=True)
    launches = []

    def audit(event, data):
        if event == "subprocess.Popen":
            launches.append(data[1])
        if event in ("os.system", "os.posix_spawn", "os.spawn", "os.exec"):
            raise AssertionError("unexpected tool launch")

    sys.addaudithook(audit)
    raw = args.out / "samples.jsonl.gz"
    with gzip.open(raw, "xb", compresslevel=2) as trace:
        for game, src, meta, probe, env in jobs:
            for count in args.counts:
                base = args.out / game.name / str(count)
                temp = args.sources / (game.name + "-" + str(count))
                run = measure(base, temp, src, game, count, meta, args.dotnet, probe, env, args.turns, trace)
                report["runs"].append(run)
                check(len(launches) == len(report["runs"]), "unexpected process")
                print(json.dumps(dict(game=game.name, count=count, ms=run["medianMs"])), flush=True)
            check(project(game, src, install_pin)[1] == meta, "input changed")
    report.update(launches=launches, tracePin=pin(raw))
    (args.out / "summary.json").write_bytes(encode(report) + b"\n")
    print(json.dumps(dict(pin=pin(args.out / "summary.json"))))


if __name__ == "__main__":
    main()
