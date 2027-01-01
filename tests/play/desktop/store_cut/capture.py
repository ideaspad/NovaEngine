"""Build just the cut-point process. Never replace the installed host or its business files."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from runpy import run_path
import shutil
import subprocess
from time import perf_counter_ns

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
UPDATE = run_path(str(ROOT / "tools/cli/verify/round/update.py"))
archive, application = UPDATE["archive"], UPDATE["application"]
require, read, parse, digest = archive.require, archive.read, archive.parse, archive.digest
BOOT = ROOT / "hosts/windows/application/boot"
SOURCES = ("BusinessStore.cs", "BusinessFormat.cs")
CUTS = tuple(step + "-" + side for step in ("ready", "attempt", "confirm") for side in ("before", "after"))
PROFILES = ("preview", "pack")
GAMES = ("Starfall", "Starport")


def instrument(raw):
    point = b"        File.Move(temp, Journal, overwrite: true);"
    require(raw.count(point) == 1, "ambiguous or missing journal commit")
    newline = b"\r\n" if b"\r\n" in raw else b"\n"

    def hook(side):
        return (b'        Probe.Barrier(step, "' + side + b'", next.Generation, '
                b'next.Ready?.Id ?? next.Current?.Id ?? Guid.Empty, next.Attempt);')

    return raw.replace(point, newline.join((hook(b"before"), point, hook(b"after"))))


def build(out, dotnet):
    work = out / "work"
    work.mkdir()
    for name in ("Probe.cs", "Probe.csproj"):
        shutil.copyfile(HERE / name, work / name)
    shutil.copyfile(BOOT / "BusinessFormat.cs", work / "BusinessFormat.cs")
    (work / "BusinessStore.cs").write_bytes(instrument(read(BOOT / "BusinessStore.cs")))
    compiler = application.Compiler(work, dotnet)
    target = compiler.compile("cut", work / "Probe.csproj")
    return [dotnet, target / "StoreCut.dll"], compiler.env


def pairs(public, expected, builds):
    """Check the signed A, signed B, and both store inputs from the original host build."""
    config = parse(read(public, expected))
    receipt = parse(read(Path(config["receipt"]), config["receiptPin"]))
    UPDATE["seal"]._matrix(receipt)
    require(config["sdkPin"] == receipt["sdkPin"] and config["trustPin"] == receipt["trustPin"]
            and config["sealUtc"] == receipt["sealedUtc"], "changed SDK or receipt")
    matrix = parse(read(public.parent / "matrix.json", config["matrixPin"]))
    require(matrix.keys() == set(GAMES) and all(m.keys() == set(PROFILES) for m in matrix.values()),
            "expected exactly four applications")
    result = {}
    for row in receipt["entries"]:
        pkg = row["package"]
        game, profile = pkg["name"], pkg["profile"]
        label = game + "-" + profile
        slot = matrix[game][profile]
        app = archive.plain(Path(slot["app"]))
        candidate = archive.plain(Path(slot["candidate"]))
        require(app.is_absolute() and candidate.is_absolute() and not candidate.is_relative_to(app),
                "expected independent absolute locations")
        folder = builds / label
        built = parse(read(folder / "build.json", row["build"]["pin"]))
        for name in SOURCES:
            require(read(folder / "work/host/boot" / name) == read(BOOT / name), "different store source")
        files = archive.inventory(app)
        require(files == built["files"] and slot["aManifestPin"] == pkg["manifestPin"] == files[archive.MANIFEST]
                and pkg["hostPin"] == files[archive.HOST] and pkg["modulePin"] == files[archive.MODULE],
                "installation not sealed")
        meta = {k: read(app / k, files[k]) for k in (archive.MANIFEST, archive.SIGNATURE)}
        a = archive._signed(files, meta, config["sdkPin"], config["trustPin"], profile)
        require(a["baseline"]["application"] == game.lower() and a["baseline"]["trust"] == config["trust"]
                and a["baselineSha256"] == pkg["baselinePin"], "wrong install identity")
        module = digest(archive.plain(candidate / "Game.Business.dll"))
        b = UPDATE["validate_candidate"](candidate, a, config["trustPin"], "B", module)
        require(b["manifest.json"] == slot["manifestPin"] and module != pkg["modulePin"], "unexpected B")
        evidence = dict(host=pkg["hostPin"], baseline=pkg["baselinePin"], original=pkg["manifestPin"],
                        module=pkg["modulePin"], files=b, build=row["build"]["pin"])
        result[label] = (app, candidate, config["trust"], evidence)
    require(len(result) == 4, "missing input pair")
    return result


def checkpoint(store, dest, *, locked=False):
    dest.mkdir()
    for item in store.iterdir():
        if item.name == "selection.json" or item.suffix == ".next" or (not locked and item.name == "writer.lock"):
            shutil.copyfile(archive.plain(item), dest / item.name)


def execute(command, env, folder, store, label):
    """Only terminate the child we just started, and only count a cut at its exact acknowledgement."""
    cutting = label in CUTS
    start = perf_counter_ns()
    with (folder / (label + ".err")).open("xb") as errors, subprocess.Popen(
            command, env=env, cwd=folder, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=errors,
            creationflags=subprocess.CREATE_NO_WINDOW) as process:
        with ThreadPoolExecutor(max_workers=1) as pool:
            try:
                raw = pool.submit(process.stdout.readline).result(timeout=45)
                (folder / (label + ".json")).write_bytes(raw)
                event = parse(raw)
                require(event["pid"] == process.pid, "wrong process")
                if cutting:
                    require(event["cut"] == label and process.poll() is None, "missed cut")
                    checkpoint(store, folder / "paused", locked=True)
                    require(process.poll() is None, "child left the barrier")
                    process.kill()
                code = process.wait(timeout=15)
                require(code == (1 if cutting else 0) and not process.stdout.read(), "unexpected process exit")
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=15)
    checkpoint(store, folder / ("killed" if cutting else label))
    return dict(pid=process.pid, start=start, end=perf_counter_ns(), exit=code)


def run_case(pair, label, out, command, env):
    app, candidate, trust, evidence = pair
    out.mkdir(parents=True)
    save = out / "save"
    store = save / "business" / evidence["baseline"]
    args = [app, save, trust, evidence["host"], evidence["original"], evidence["files"]["manifest.json"]]
    events = [execute([*command, label, *args, candidate], env, out, store, label)]
    for step in ("first", "second"):
        # Cold readers receive no candidate path. They must recover from local disk alone.
        events.append(execute([*command, "read", *args], env, out, store, step))
    application.save(out / "processes.json", events)
