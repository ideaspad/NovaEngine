"""Rebuild and play a pinned Windows C# sample. Verification is read-only and offline."""
from __future__ import annotations

import argparse
import ctypes
from hashlib import sha256
import os
from pathlib import Path
import shutil
import subprocess
import zipfile

import export
import lesson

base = export.run
require = base.require
project = base.load("reopen/project")
NAMES = ("play", "play-b", "gated", "sequence", "restored")
BIN = "bin/Release/net10.0"
BUILD = ["build", "-c", "Release", "--no-incremental", "-nr:false", "-p:UseSharedCompilation=false"]
DLL = BIN + "/Counter.dll"
CLIENT = {"Counter.dll", "Counter.deps.json", "Counter.runtimeconfig.json"}
TOOL_FILES = ("export.py", "lesson.py", "replay.py", "states.py", "pixels.py",
              "../run.py", "../sdk.py", "../portable/portable.py", "../reopen/project.py")
HERE = Path(__file__).resolve().parent


def tools():
    return {f: base.digest(HERE / f) for f in TOOL_FILES}


def checked_zip(archive, manifest):
    """Only materialize the explicit paths, never names supplied by a ZIP."""
    files = manifest["files"]
    require(base.matching(manifest, task="RFFLOW-01-CS", schema=1, archive="StarlightCode.zip",
                          bytes=archive.stat().st_size, sha256=base.digest(archive)), "incorrect source ZIP")
    require(files.keys() == export.names(), "unexpected source inventory")
    names = sorted(files)
    with zipfile.ZipFile(archive) as package:
        require(package.namelist() == [export.FOLDER + "/" + name for name in names],
                "incomplete, additional or reordered ZIP entries")
        for entry, name in zip(package.infolist(), names, strict=True):
            require(sha256(package.read(entry)).hexdigest() == files[name], "mismatched contents: " + name)


def unpack(root, kit, pin):
    manifest = base.pinned(kit / "summary.json", pin)
    shutil.copyfile(kit / "summary.json", root / "kit.json")
    archive = root / "StarlightCode.zip"
    shutil.copyfile(kit / archive.name, archive)
    checked_zip(archive, manifest)
    source = root / export.FOLDER
    with zipfile.ZipFile(archive) as package:
        for name in sorted(export.names()):
            path = source / name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as target:
                target.write(package.read(export.FOLDER + "/" + name))
    require(base.inventory(source) == manifest["files"], "source changed on extraction")
    return source


def change(pristine):
    initial = {key: (pristine / "project" / key).read_bytes() for key in base.PROJECT}
    return project.variants(initial)["scene"][base.SCENE]


def inputs(folder):
    # The export is pristine. Generated files may exist only under bin and obj.
    return {k: v for k, v in base.inventory(folder).items() if not k.startswith(("bin/", "obj/"))}


def clock():
    def read(func):
        value = ctypes.c_longlong()
        if not func(ctypes.byref(value)):
            raise OSError("QPC unavailable")
        return value.value

    native = ctypes.WinDLL("kernel32")
    hz = read(native.QueryPerformanceFrequency)
    return hz, lambda: read(native.QueryPerformanceCounter) * 1_000_000_000 // hz


def environment(scratch, dotnet):
    # Use a private SDK copy and isolated first-use caches. Preserve Windows
    # installation paths that NuGet needs even with cleared package sources.
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(("DOTNET_", "MSBUILD", "NUGET_", "NOVA_"))}
    for name in ("tmp", "cli", "packages", "http"):
        (scratch / name).mkdir()
    env.update(DOTNET_ROOT=str(dotnet.parent), DOTNET_ROOT_X64=str(dotnet.parent),
               PATH=str(dotnet.parent) + os.pathsep + os.environ["PATH"],
               DOTNET_CLI_HOME=str(scratch / "cli"), NUGET_PACKAGES=str(scratch / "packages"),
               NUGET_HTTP_CACHE_PATH=str(scratch / "http"), TEMP=str(scratch / "tmp"),
               TMP=str(scratch / "tmp"), DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_MULTILEVEL_LOOKUP="0")
    return env


def build_version(dotnet, env, cwd):
    version = subprocess.check_output([str(dotnet), "--version"], env=env, cwd=cwd,
                                      stdin=subprocess.DEVNULL, timeout=60).decode("utf-8-sig").strip()
    require(version.startswith("10."), "a .NET 10 SDK is required")
    return version


def invoke(out, app, dotnet, env, name):
    """Only the sample's normal hidden-input recording mode is invoked."""
    out.mkdir()
    folder = app / BIN
    sources = inputs(app)
    argv = [str(dotnet)]
    if name != "play-b":
        with (out / "build.log").open("xb") as log:
            subprocess.run([*argv, *BUILD], cwd=app, env=env, stdin=subprocess.DEVNULL, stdout=log,
                           stderr=subprocess.STDOUT, timeout=180, check=True)
    require(inputs(app) == sources, "unexpected edits during build")
    compiled = base.inventory(folder)
    check_app(compiled, sources)
    write_times = {k: (folder / k).stat().st_mtime_ns for k in compiled}
    shutil.copytree(folder, out / "app")
    shutil.copytree(app / "project", out / "project")
    for filename in ("Shop.cs", "Play.cs"):
        shutil.copyfile(app / filename, out / filename)
    base.write(out / "inputs.json", dict(sources=sources, binary=compiled, times=write_times,
                                         build=BUILD if name != "play-b" else None))
    argv.extend([DLL, "--play", "--input", "project", "--out", str(out / "evidence")])
    frequency, now = clock()
    started = now()
    with (out / "stdout.log").open("xb") as stdout, (out / "stderr.log").open("xb") as stderr:
        with subprocess.Popen(argv, cwd=app, env=env, stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr) as proc:
            try:
                status = proc.wait(timeout=90)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise
    ended = now()
    require(status == 0, f"{name}: see {out / 'stderr.log'}")
    session = base.decode((out / "evidence/play.json").read_bytes())["session"]
    base.write(out / "process.json", dict(startedNs=started, finishedNs=ended, frequency=frequency,
                                           session=session, pid=proc.pid, exit=status, argv=argv, cwd=str(app)))
    require(inputs(app) == sources and compiled == base.inventory(folder) and
            all((folder / k).stat().st_mtime_ns == v for k, v in write_times.items()),
            "game or inputs changed during play")


def check_app(compiled, sources):
    require(compiled.keys() == CLIENT | export.DLLS, "unexpected compiled file set")
    require(all(compiled[name] == sources["sdk/" + name] for name in export.DLLS),
            "an installed dependency changed")


def check_sessions(inputs_by_name):
    a, b, gated, sequence, restored = (inputs_by_name[n] for n in NAMES)
    for name, row in inputs_by_name.items():
        check_app(row["binary"], row["sources"])
        times = row["times"]
        require(times.keys() == row["binary"].keys() and all(type(t) is int and t > 0 for t in times.values()),
                "missing binary timestamps")
        require(row["build"] == (None if name == "play-b" else BUILD), "unexpected build step")
    require(a["binary"] == b["binary"] == restored["binary"], "restored output differs from original")
    require(a["times"] == b["times"], "recompiled after JSON edit")
    require(len({x["binary"]["Counter.dll"] for x in (a, gated, sequence)}) == 3,
            "rule or sequence did not produce its own executable")


def expected_inputs(pristine, original, name):
    expected = original.copy()
    if name == "play-b":
        expected["project/" + base.SCENE] = sha256(change(pristine)).hexdigest()
    if name in ("gated", "sequence"):
        edited = lesson.render(pristine, name == "sequence")
        require(edited.keys() == {"Shop.cs", "Play.cs"}, "unexpected C# edits")
        expected.update({k: sha256(v).hexdigest() for k, v in edited.items()})
    return expected

def audit(root, kit_pin):
    from pathlib import PureWindowsPath
    import states
    import pixels

    manifest = base.pinned(root / "kit.json", kit_pin)
    checked_zip(root / "StarlightCode.zip", manifest)
    pristine = root / export.FOLDER
    original = base.inventory(pristine)
    require(manifest["files"] == original, "pristine copy no longer matches the zip")
    compiled = {}
    end = 0
    launch = base.decode((root / "launch.json").read_bytes())
    require(launch["sdk"].startswith("10.") and PureWindowsPath(launch["dotnet"]).is_absolute(),
            "unidentified SDK")
    for name in NAMES:
        entry = root / name
        proc = base.decode((entry / "process.json").read_bytes())
        work = "顺序 验证" if name == "sequence" else "游戏 副本"
        cwd = PureWindowsPath(launch["scratch"], work)
        target = PureWindowsPath(launch["record"], name, "evidence")
        require(cwd.is_absolute() and target.is_absolute() and proc["cwd"] == str(cwd) and
                proc["argv"] == [launch["dotnet"], DLL, "--play", "--input", "project", "--out", str(target)],
                f"unexpected command: {name}")
        require(end < proc["startedNs"] < proc["finishedNs"], "process overlap")
        end = proc["finishedNs"]
        inputs_doc = base.decode((entry / "inputs.json").read_bytes())
        expected = expected_inputs(pristine, original, name)
        require(inputs_doc["sources"] == expected, f"source difference: {name}")
        require(base.inventory(entry / "project") ==
                {k: expected["project/" + k] for k in base.PROJECT}, f"asset mismatch: {name}")
        for src in ("Shop.cs", "Play.cs"):
            require(base.digest(entry / src) == expected[src], f"unexpected {src} in {name}")
        require((entry / "build.log").exists() == (name != "play-b"), "unexpected build log")
        require(inputs_doc["binary"] == base.inventory(entry / "app"), "wrong binary snapshot")
        compiled[name] = inputs_doc
    check_sessions(compiled)
    return dict(kitPin=kit_pin, buildPin=manifest["buildPin"], archive=manifest["sha256"],
                counter={name: s["binary"]["Counter.dll"] for name, s in compiled.items()},
                states=states.verify(root), pixels=pixels.verify(root))


def play_runs(root, kit, pin, scratch, dotnet):
    frozen = tools()
    source = unpack(root, kit, pin)
    original = base.inventory(source)
    app = scratch / "游戏 副本"
    ordered = scratch / "顺序 验证"
    shutil.copytree(source, app)
    lesson.make(source, ordered, sequence=True)
    env = environment(scratch, dotnet)
    sdk = build_version(dotnet, env, app)
    base.write(root / "launch.json", dict(sdk=sdk, dotnet=str(dotnet), host=base.digest(dotnet),
                                         scratch=str(scratch), record=str(root)))
    scene = app / "project" / base.SCENE
    for name in NAMES:
        target = ordered if name == "sequence" else app
        if name == "play-b":
            scene.write_bytes(change(source))
        elif name == "gated":
            scene.write_bytes((source / "project" / base.SCENE).read_bytes())
            for key, data in lesson.render(source).items():
                (app / key).write_bytes(data)
        elif name == "restored":
            for key in ("Shop.cs", "Play.cs"):
                shutil.copyfile(source / key, app / key)
        require(inputs(target) == expected_inputs(source, original, name), "wrong working copy")
        invoke(root / name, target, dotnet, env, name)

    require(not any((scratch / "packages").iterdir()), "unexpected external package")
    files = base.inventory(root)
    result = audit(root, pin)
    require(base.inventory(root) == files and tools() == frozen and base.inventory(source) == original,
            "changed during audit")
    return base.write(root / "summary.json", dict(schema=1, task="RFFLOW-01-CS-LIVE",
                                                 tools=frozen, files=files, **result))


def verify(root: Path, pin: str):
    """Verify an archived campaign without running the recorded binaries."""
    record = base.pinned(root / "summary.json", pin)
    files = base.inventory(root)
    require(files == record["files"] | {"summary.json": pin}, "changed recording")
    frozen = tools()
    require(record["tools"] == frozen, "recorded driver changed")
    result = audit(root, record["kitPin"])
    expected = dict(schema=1, task="RFFLOW-01-CS-LIVE", tools=frozen, files=record["files"], **result)
    require(base.encode(record) == base.encode(expected), "mismatched recording result")
    require(files == base.inventory(root) and frozen == tools(), "recording changed during check")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    stages = parser.add_subparsers(dest="stage", required=True)
    capture = stages.add_parser("capture")
    capture.add_argument("--kit", required=True, type=Path)
    capture.add_argument("--dotnet", required=True, type=Path)
    replay = stages.add_parser("verify")
    replay.add_argument("--record", required=True, type=Path)
    for sub in (capture, replay):
        sub.add_argument("--pin", required=True)
        sub.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    if args.stage == "capture":
        require(os.name == "nt", "capture requires a reserved Windows desktop and GPU")
        sdk = args.dotnet.resolve(strict=True)
        kit = args.kit.resolve(strict=True)
        root = base.output(args.out, kit, sdk.parent)
        scratch = base.output(root.with_name(root.name + "-work"), kit, sdk.parent, root)
        print(play_runs(root, kit, args.pin, scratch, sdk))
    else:
        root = args.record.resolve(strict=True)
        output = base.output(args.out, root)
        print(base.write(output / "results.json", dict(recordPin=args.pin, **verify(root, args.pin))))


if __name__ == "__main__":
    main()
