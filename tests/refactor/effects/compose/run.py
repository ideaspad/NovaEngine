"""Build, relocate, capture and replay the Windows RFFX-02 game.

Use --prepare-only to install before reserving the GPU. Use --prepared DIR
--pin SHA with the SHA-256 of prepared.json for capture. Use --verify DIR
--pin SHA with the SHA-256 of summary.json for read-only replay. The latter
two modes need only this script and pixels.py together. Reserve the D3D12
device and CoreCLR separately before capture.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = next((p for p in HERE.parents if (p / "scripts/agent_claims.py").is_file()), None)
TASK = "RFFX-02"
MODES = ("source", "pack")
NATIVE = {"NovaGlyphs.dll", "NovaCompose.dll", "NovaUiBinding.dll", "NovaEffects.dll"}
MANAGED = {"Consumer.dll", "Consumer.deps.json", "Consumer.runtimeconfig.json", "Nova.Ui.dll",
           "Nova.Assets.dll", "Game.Types.dll", "Nova.Effects.dll", "Nova.Composition.dll"}
PROJECT = {"types.json", "nova.project.json", "assets.ids.json", "art/blade.png", "art/blade.png.meta",
           *("assets/" + key + ".json" for key in ("scene", "panel", "card", "sword", "stars", "health"))}
PACK = {"catalog.json", "startup.pack", "onDemand.pack"}
CONTENT = {"catalog.json", "startup.pack", "delivery.json"}
FRAMES = ("disabled", "failed", "ready", "birth", "sample", "noFx", "noText", "wrong", "restore", "clip", "expired")
TYPES = "78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8"
BINDINGS = "6811948e3e7294e2634c0ac461cf9d78bf6b40cc3a375123f58bf7bb3a9bd45d"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def load(name, folder=HERE):
    spec = importlib.util.spec_from_file_location("compose_" + name, folder / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(directory):
    require(directory.is_dir(), f"missing directory: {directory}")
    files = {}
    for item in sorted(directory.rglob("*")):
        require(not item.is_symlink() and item.resolve().is_relative_to(directory.resolve()), f"linked file: {item}")
        if item.is_file():
            files[item.relative_to(directory).as_posix()] = digest(item)
    return files


def write(path, obj):
    with path.open("x", encoding="utf-8", newline="\n") as file:
        json.dump(obj, file, sort_keys=True, indent=2, ensure_ascii=False, allow_nan=False)
        file.write("\n")
    return digest(path)


def pinned(path, pin):
    data = path.read_bytes()
    require(sha256(data).hexdigest() == pin, f"wrong pin for {path.name}")
    return json.loads(data)


def output(path, *inputs):
    target = path.resolve()
    require(not os.path.lexists(path) and not target.exists() and
            not any(target.is_relative_to(p.resolve()) for p in (ROOT, *inputs) if p),
            "use a new output directory outside the checkout and inputs")
    target.mkdir(parents=True)
    return target


def app_files(mode):
    return MANAGED | NATIVE | {"content/" + key for key in CONTENT} | {
        "data/" + key for key in (PROJECT if mode == "source" else PACK)}


def check_apps(manifest):
    apps = manifest["apps"]
    require(manifest["task"] == TASK and set(apps) == set(MODES), "unexpected prepared project")
    for mode, files in apps.items():
        require(set(files) == app_files(mode), f"unexpected {mode} file set")
    pack = apps["pack"]
    require(pack["Consumer.dll"] == manifest["buildId"], "package executable mismatch")
    require(apps["source"]["data/types.json"] == TYPES, "wrong source declarations")
    require(pack["data/catalog.json"] == manifest["contentRevision"] and
            pack["content/catalog.json"] == manifest["gpu"]["contentRevision"] and
            pack["content/delivery.json"] == manifest["gpu"]["delivery"], "delivery mismatch")
    require({key for key in MANAGED if pack[key] != apps["source"][key]} == {"Consumer.dll", "Nova.Assets.dll"},
            "wrong source/pack reader selection")
    for key in NATIVE | {"content/" + key for key in CONTENT}:
        require(pack[key] == apps["source"][key], f"two different copies of {key}")


def prepare(out, args):
    require(ROOT is not None, "installation needs the project checkout")
    inputs = [HERE / name for name in ("run.py", "native.py", "managed.py", "fixture.py", "pixels.py",
                                       "game/Consumer.csproj", "game/Game.cs", "game/Display.cs")]
    pins = {p: digest(p) for p in inputs}
    types = args.types or load("prepare_cards", HERE.parents[1]).prepare(out / "cards", str(args.dotnet11))
    bindings = types.with_name("Nova.Types.g.cs")
    require(digest(types) == TYPES and digest(bindings) == BINDINGS, "unexpected declarations or bindings")
    native = load("native").build(out / "native", args.vs_root, args.dxc, args.ui_root)
    managed = load("managed").build(out / "managed", args.dotnet, types, args.ui_root)
    fixture = load("fixture").prepare(out / "fixture", types, managed["buildId"])
    require(fixture["buildId"] == managed["buildId"], "fixture loaded the wrong application")
    require(set(native["bin"]) == NATIVE, "unexpected native runtime")
    apps = {}
    for mode, kind in zip(MODES, ("source", "package")):
        app = out / "runtime" / mode
        source = out / "managed/app" / kind
        require(set(managed["files"][kind]) == MANAGED, "unexpected managed runtime")
        shutil.copytree(source, app)
        for name in NATIVE:
            shutil.copyfile(out / "native/bin" / name, app / name)
        require(inventory(app) == managed["files"][kind] | native["bin"], "runtime differs from installation")
        data = "source" if mode == "source" else "bundle/delivery"
        shutil.copytree(out / "fixture" / data, app / "data")
        shutil.copytree(out / "fixture/gpu", app / "content")
        apps[mode] = inventory(app)
    reports = ["native/report.json", "managed/summary.json", "fixture/summary.json"]
    if not args.types:
        reports.append("cards/prepared.json")
    for path, pin in {**pins, types: TYPES, bindings: BINDINGS}.items():
        require(digest(path) == pin, f"input changed during preparation: {path}")
    manifest = dict(task=TASK, buildId=managed["buildId"], contentRevision=fixture["contentRevision"],
                    gpu=fixture["gpu"], dotnet=digest(args.dotnet), apps=apps,
                    inputs={p.relative_to(HERE).as_posix(): value for p, value in pins.items()},
                    reports={name: digest(out / name) for name in reports})
    check_apps(manifest)
    return write(out / "prepared.json", manifest)


def matches(actual, **expected):
    return all(type(actual.get(key)) is type(value) and actual[key] == value for key, value in expected.items())


def check_evidence(mode, doc, manifest):
    require(matches(doc, mode=mode, buildId=manifest["buildId"], contentRevision=manifest["contentRevision"],
                    width=960, height=540, requests=2, grants=1, bursts=1), f"{mode}: wrong application or grants")
    fault = doc["fault"]
    frames = doc["frames"]
    require(tuple(row["name"] for row in frames) == FRAMES, f"{mode}: expected eleven frames in order")
    require(matches(fault, code=1, version=3, status="NotPresented", before=2, after=2, stale="Stale", input="Receive")
            and fault["receipt"] == dict.fromkeys(frames[0]["receipt"], 0), f"{mode}: rejected layout was published")

    first = frames[0]["receipt"]
    identity = {key: first[key] for key in ("device", "epoch", "mount", "vendor", "adapter")}
    require(all(v > 0 for v in identity.values()), f"{mode}: missing device identity")
    completion = 0
    emitter = 9007199254740992
    for index, frame in enumerate(frames):
        name = frame["name"]
        version = (1, 2, 4, 5, 6, 6, 6, 6, 6, 7, 8)[index]
        receipt = frame["receipt"]
        keys = [(q["guid"], q["slice"]) for q in frame["quads"]]
        draws = 1 + sum(a != b for a, b in zip(keys, keys[1:]))
        require(matches(receipt, frame=index + 1, submitted=1, readback=1, presented=1, status=0,
                        records=len(keys), drawCalls=draws, **identity)
                and receipt["completion"] > completion and keys,
                f"{mode}/{name}: bad GPU receipt")
        completion = receipt["completion"]
        require(matches(frame, version=version, submission=version, published=not 5 <= index <= 8,
                        file=f"{name}.rgba", leftLive=0, requests=min(index, 2), grants=int(index >= 2),
                        event=2 if index >= 2 else 0, bursts=int(index >= 3), invoked=(index > 0 if index < 3 else None)),
                f"{mode}/{name}: bad presentation or action")
        live = 12 if 3 <= index <= 9 else 0
        births = 12 if name == "birth" else 0
        tick = (1, 2, 3, 4, 5, 5, 5, 5, 5, 6, 7)[index]
        clock = (1000, 2000, 3000, 4000, 129000, 379000, 504000)[tick - 1]
        require(matches(frame["report"], generation=17, tick=tick, clockUs=clock, live=live, duplicate=tick == 5)
                and len(frame["states"]) == 1 and matches(frame["states"][0], localId=emitter, requested=births,
                                                         accepted=births, dropped=0, live=live)
                and len(frame["particles"]) == live and all(p["localId"] == emitter for p in frame["particles"]),
                f"{mode}/{name}: wrong birth, clock or expiry")
        if 5 <= index <= 8:
            require(frame["particles"] == frames[4]["particles"], f"{mode}/{name}: snapshot changed")
    return dict(device=identity, completion=completion, requests=2, grants=1, bursts=1, expired=True)


def replay(folder, mode, manifest, pixels, record):
    app, raw, cpu = (folder / key for key in ("app", "evidence", "cpu"))
    require(inventory(app) == manifest["apps"][mode], f"{mode}: runtime changed")
    files = inventory(raw)
    require(set(files) == {"evidence.json", *(name + ".rgba" for name in FRAMES)}, f"{mode}: wrong evidence set")
    doc = pinned(raw / "evidence.json", files["evidence.json"])
    facts = check_evidence(mode, doc, manifest)
    report = pixels.verify(raw, output=cpu) if record else pixels.verify(raw)
    result = folder / "pixels.json"
    if record:
        write(result, report)
    else:
        require(json.loads(result.read_bytes()) == report, f"{mode}: pixel report changed")
    computed = inventory(cpu)
    require(set(report["frames"]) == set(FRAMES) and report["wrongOrder"]["first"],
            f"{mode}: missing order counterexample")
    for name in FRAMES:
        row = report["frames"][name]
        require(row["deviceSha256"] == files[name + ".rgba"] and row["cpuSha256"] == computed[name + ".rgba"]
                and row["diffSha256"] == computed[name + ".diff.rgba"], f"{mode}/{name}: wrong image hashes")
    require(files["sample.rgba"] != files["wrong.rgba"] and files["sample.rgba"] == files["restore.rgba"],
            f"{mode}: wrong order invisible or not recovered")
    for label, item in (("wrong-order", report["wrongOrder"]), ("no-fx", report["noFx"]),
                        ("no-text", report["noText"]), ("clip-only", report["clip"]["device"]),
                        ("unclipped", report["clip"]["unclipped"])):
        require(computed[label + ".diff.rgba"] == item["diffSha256"], f"{mode}/{label}: wrong difference image")
    require(computed["unclipped.rgba"] == report["clip"]["unclipped"]["cpuSha256"],
            f"{mode}: wrong unclipped reference")
    logs = {key: digest(folder / key) for key in ("command.json", "stdout.log", "stderr.log", "pixels.json")}
    require(json.loads((folder / "command.json").read_bytes())["exit"] == 0 and
            matches(json.loads((folder / "stdout.log").read_bytes()), mode=mode, frames=11, requests=2,
                    grants=1, bursts=1), f"{mode}: missing successful process result")
    # Separate processes can have different device handles and completion values.
    logical = [{k: v for k, v in frame.items() if k != "receipt"} for frame in doc["frames"]]
    return dict(**facts, evidence=files, cpu=computed, logs=logs, firstDifference=report["wrongOrder"]["first"],
                logical=sha256(json.dumps(logical, sort_keys=True, allow_nan=False).encode()).hexdigest())


def audit(out, pin, record=False):
    manifest = pinned(out / "prepared.json", pin)
    check_apps(manifest)
    require(manifest["inputs"]["pixels.py"] == digest(HERE / "pixels.py"), "pixel verifier changed")
    pixels = load("pixels")
    modes = {mode: replay(out / mode, mode, manifest, pixels, record) for mode in MODES}
    require(modes["source"]["logical"] == modes["pack"]["logical"], "source/pack frame metadata mismatch")
    for name in FRAMES:
        key = name + ".rgba"
        require(modes["source"]["evidence"][key] == modes["pack"]["evidence"][key],
                f"source/pack pixel difference in {name}")
    return modes


def verify(out, pin):
    data = pinned(out / "summary.json", pin)
    require(data["task"] == TASK and data["runs"] == audit(out, data["prepared"]),
            "archived observations differ from replay")


def launch(folder, mode, dotnet, manifest):
    app = folder / "app"
    tmp = folder / "temp"
    tmp.mkdir()
    root = str(dotnet.parent)
    env = dict(os.environ, DOTNET_ROOT=root, DOTNET_ROOT_X64=root, DOTNET_CLI_HOME=str(tmp),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1", APPDATA=str(tmp / "Roaming"),
               LOCALAPPDATA=str(tmp / "Local"), TMP=str(tmp), TEMP=str(tmp), TMPDIR=str(tmp))
    windows = os.environ["SystemRoot"]
    env["PATH"] = os.pathsep.join((root, str(Path(windows) / "System32"), windows))
    command = [str(dotnet), "Consumer.dll", "--mode", mode, "--input", str(app / "data"),
               "--out", str(folder / "evidence"), "--content", str(app / "content"),
               "--build-id", manifest["buildId"], "--revision", manifest["contentRevision"],
               "--compatibility", manifest["gpu"]["compatibility"], "--delivery", manifest["gpu"]["delivery"]]
    code = None
    try:
        with (folder / "stdout.log").open("xb") as stdout, (folder / "stderr.log").open("xb") as stderr:
            code = subprocess.run(command, cwd=app, env=env, stdout=stdout, stderr=stderr, timeout=120).returncode
    finally:
        write(folder / "command.json", dict(cwd=str(app), command=command, exit=code))
    require(code == 0, f"{mode} failed with {code}, see {folder}")


def capture(out, prepared, pin, dotnet):
    manifest = pinned(prepared / "prepared.json", pin)
    check_apps(manifest)
    require(digest(dotnet) == manifest["dotnet"], "wrong dotnet executable")
    require(digest(HERE / "pixels.py") == manifest["inputs"]["pixels.py"], "wrong pixel verifier")
    shutil.copyfile(prepared / "prepared.json", out / "prepared.json")
    for mode in MODES:
        app = out / mode / "app"
        shutil.copytree(prepared / "runtime" / mode, app)
        require(inventory(app) == manifest["apps"][mode], f"changed {mode} deployment")
    for mode in MODES:
        launch(out / mode, mode, dotnet, manifest)
    runs = audit(out, pin, record=True)
    summary = dict(task=TASK, platform=platform.platform(), python=sys.version, runner=digest(Path(__file__)),
                   prepared=pin, runs=runs)
    return write(out / "summary.json", summary)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    stage = parser.add_mutually_exclusive_group()
    stage.add_argument("--prepare-only", action="store_true")
    stage.add_argument("--prepared", type=Path)
    stage.add_argument("--verify", type=Path)
    types = parser.add_mutually_exclusive_group()
    types.add_argument("--types", type=Path)
    types.add_argument("--dotnet11", type=Path, help="regenerate declarations with SDK 11")
    for name in ("out", "dotnet", "vs-root", "dxc", "ui-root"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--pin")
    args = parser.parse_args(argv)
    install = (args.vs_root, args.dxc, args.ui_root, args.types, args.dotnet11)
    if args.verify or args.prepared:
        if not args.pin or any(install):
            parser.error("supply --pin and no installation options for capture or replay")
    elif args.pin or not args.vs_root or not (args.types or args.dotnet11):
        parser.error("installation needs --vs-root and one of --types or --dotnet11, without --pin")
    if args.verify:
        if args.out or args.dotnet:
            parser.error("--verify is read-only and requires no runtime")
        verify(args.verify.resolve(strict=True), args.pin)
        print("Verified", args.pin)
        return
    if not args.dotnet or not args.out:
        parser.error("provide --out and path to .NET 10 SDK executable via --dotnet")
    for key, value in vars(args).items():
        if isinstance(value, Path) and key != "out":
            setattr(args, key, value.resolve(strict=True))
    out = output(args.out, args.prepared, args.dotnet.parent, args.ui_root,
                 args.types and args.types.parent, args.dotnet11 and args.dotnet11.parent, args.vs_root)
    prepared = args.prepared or (out if args.prepare_only else out / "build")
    if not args.prepared:
        pin = prepare(prepared, args)
        print(prepared / "prepared.json", pin, flush=True)
        if args.prepare_only:
            return
    else:
        pin = args.pin
    print(out / "summary.json", capture(out, prepared, pin, args.dotnet))


if __name__ == "__main__":
    main()
