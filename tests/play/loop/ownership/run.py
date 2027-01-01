"""PLLOOP-02. Check two loads of Starfall against the same Scene DLL in preview and shipping."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(ROOT / path) for path in ("tools/binding_generator", "tools/asset_baker",
                                            "tests/play/types/consumer", "tests/play/edit/hangar")]
from checks import address, require
from nova_baker.placement_edit import LiveSelection, validate_live
from nova_baker.placement_patch import PatchError
from probe import LIBRARIES, _environment


ROUND = "39b5eadca352be291713ff0ad7475a41b5f1893fb3f295730858c238ae96d511"
PINS = dict(preview="57e19e69728b4c23b9c11d893a143647a384ca09189b41590a256f8f47bdc3da",
            pack="d638ab113c454b7a9188126d3b7170d68bc3ff9107ec7ffc890e323401213edf")
IMAGE = ROOT / "games/Starfall/Assets/p/drone.png"
CLIENT = ROOT / "sdk/packaging/authoring/SceneClient/ProjectScene.cs"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def write(path, value):
    path.write_bytes((json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode())


def read(path):
    return json.loads(path.read_bytes())


def build(dotnet, folder, project, type_bin, *options):
    folder.mkdir()
    env = _environment(dotnet, folder)
    config = folder / "NuGet.Config"
    config.write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    command = [dotnet, "build", HERE / project, "-c", "Release", "--disable-build-servers",
               "--artifacts-path", folder / "build", "--output", folder / "app", "--configfile", config,
               "-p:UseSharedCompilation=false", "-m:1", "-p:TypeBin=" + str(type_bin), *options]
    write(folder / "command.json", list(map(str, command)))
    result = subprocess.run(command, cwd=folder, env=env, capture_output=True, timeout=180)
    (folder / "build.log").write_bytes(result.stdout + result.stderr)
    require(result.returncode == 0, f"build failed, see {folder / 'build.log'}")
    return env


def preview_cases(folder, source):
    # Keep the actual signed-off round immutable. Only these private copies
    # are changed by the empty-scene and verification-failure controls.
    empty, stale = folder / "empty", folder / "stale"
    for target in (empty, stale):
        shutil.copytree(source, target)
    scene = read(empty / "Assets/hangar.json")
    ledger = read(empty / "assets.ids.json")
    for node in scene["children"]:
        ledger["events"].append(dict(retireLocal=scene["guid"], localId=node["localId"]))
    scene["children"] = []
    write(empty / "Assets/hangar.json", scene)
    write(empty / "assets.ids.json", ledger)
    return [empty, stale]


def verify_pair(pair, expected, revision):
    require(pair["revision"] == expected[revision] and pair["order"] == expected["order"], "wrong revision")
    require(pair["primaryDx"] == pair["extraDx"] == [20, 20, 40] and pair["temporaryDx"] == [40, 30],
            "world motion")
    instances = pair["instances"]
    require(len(instances) == len({row["id"] for row in instances}) == 6, "incomplete live inventory")
    loads = {row["load"] for row in instances}
    require(len(loads) == 2, "expected two loads in one World")
    for load in loads:
        rows = [row for row in instances if row["load"] == load]
        require([row["address"] for row in rows] == [address(i) for i in expected["order"]], "placement identity")
        require([row["runtime"] for row in rows] == expected["speed"], "speed order")
    selected = [r for r in instances if r["address"] == address("18")]
    require(len(selected) == 2 and all([v["value"] for v in row["layers"]] == [15, 40, 80]
                                      for row in selected), "lost source layers")
    ids = tuple(row["id"] for row in selected)
    validate_live(LiveSelection(ids[0], ids, "source", complete=pair["instancesComplete"]))
    try:
        validate_live(LiveSelection(ids[0], ids, "instance", complete=pair["instancesComplete"]))
    except PatchError as exc:
        require(exc.code == "shared_instance", "wrong single-instance refusal")
    else:
        raise ValueError("permanent single-instance edit authorized on shared source")
    pair["affected"] = ids
    pair["singleInstanceWrite"] = "shared_instance"


def run_profile(args, profile, source, scene_bin, client, expected):
    folder = args.out / profile
    installed = client is None
    manifest = source / ("session.json" if installed else "build.json")
    require(digest(manifest) == args.pins[profile], f"unexpected {profile} build")
    metadata = read(manifest)
    require(metadata["namespace"] == "starfall" and metadata["profile"] == profile, "wrong type build")
    type_bin = source / ("client" if installed else "bin")
    if installed:
        files = metadata["files"]["client"]
        require(files["Nova.Scene.dll"] == digest(scene_bin / "Nova.Scene.dll"), "mixed runtime builds")
    else:
        files = {name + ".dll": metadata["files"]["bin/" + name + ".dll"] for name in LIBRARIES}
        files["Nova.Scene.dll"] = digest(scene_bin / "Nova.Scene.dll")
    env = build(args.dotnet, folder, "Ownership.csproj", type_bin, "-p:Profile=" + profile,
                "-p:SceneBin=" + str(scene_bin), "-p:SceneClient=" + (str(client) if client else ""))
    app = folder / "app"
    for lib in (*LIBRARIES, "SceneClient") if installed else LIBRARIES:
        name = lib + ".dll"
        require(digest(app / name) == files[name], "wrong library " + lib)
    root = args.round / ("sources" if profile == "preview" else "player")
    command = [args.dotnet, app / "Ownership.dll", root / "speed-80", root / "sorted-80", IMAGE]
    if profile == "preview":
        command.extend(preview_cases(folder, root / "speed-80"))
    write(folder / "run.json", list(map(str, command)))
    result = subprocess.run(command, cwd=folder, env=env, capture_output=True, timeout=60)
    (folder / "stdout.json").write_bytes(result.stdout)
    (folder / "stderr.log").write_bytes(result.stderr)
    require(result.returncode == 0, f"ownership failed, see {folder / 'stderr.log'}")
    report = json.loads(result.stdout)
    report["libraries"] = {name: pin for name, pin in files.items() if name.endswith(".dll")}
    report["installPin"] = metadata.get("installPin", metadata.get("sdkPin"))
    require(report["ok"] and report["transferred"] and report["failureRecovery"] and report["argumentIsolation"],
            "incomplete runtime checks")
    for name, stage in (("original", "speed-80"), ("sorted", "sorted-80")):
        verify_pair(report[name], expected[stage], "sourceRevision" if profile == "preview" else "contentRevision")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "round", "dotnet", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--pack", type=Path, help="Defaults to pack-Starfall next to the preview build.")
    parser.add_argument("--scene-bin", type=Path, help="Optional directory with the S3 Nova.Scene.dll.")
    parser.add_argument("--round-pin", default=ROUND)
    parser.add_argument("--preview-pin", default=PINS["preview"])
    parser.add_argument("--pack-pin", default=PINS["pack"])
    args = parser.parse_args()
    args.pins = dict(preview=args.preview_pin, pack=args.pack_pin)
    args.dotnet = args.dotnet.resolve(strict=True)
    args.round = args.round.resolve(strict=True)
    args.build = args.build.resolve(strict=True)
    args.pack = (args.pack or args.build.parent / "pack-Starfall").resolve(strict=True)
    args.out = args.out.resolve()
    require(not any(args.out.is_relative_to(base) for base in (ROOT, args.build, args.pack, args.round)),
            "use a fresh directory outside the repository and inputs")
    require(digest(args.round / "result.json") == args.round_pin, "unexpected Hangar evidence")
    evidence = read(args.round / "result.json")
    require(evidence["ok"] is True, "unsuccessful Hangar round")
    expected = evidence["cases"]
    args.out.mkdir(parents=True)
    sources = [*sorted(HERE.glob("*.cs*")), HERE / "run.py", IMAGE]
    installed = (args.build / "session.json").is_file()
    require((args.pack / "session.json").is_file() == installed, "use matching build formats")
    client = None if installed else CLIENT
    if installed:
        require(not args.scene_bin, "installed sessions already include their Scene DLL")
        scene_bin = args.build / "client"
    elif args.scene_bin:
        scene_bin = args.scene_bin.resolve(strict=True)
        packaged = scene_bin.parent / "SceneClient/ProjectScene.cs"
        if packaged.is_file():
            require(digest(packaged) == digest(CLIENT), "packaged client differs from current source")
            client = packaged
    else:
        sources.extend(ROOT / "sdk/scene" / name for name in ("Nova.Scene.cs", "Nova.Transform.cs", "Nova.Scene.props"))
        scene_bin = args.out / "scene/app"
    if client:
        sources.append(CLIENT)
    inputs = {path.relative_to(ROOT).as_posix(): digest(path) for path in sources}
    if not args.scene_bin and not installed:
        build(args.dotnet, args.out / "scene", "Scene.csproj", args.build / "bin")
    result = dict(round=args.round_pin, builds=args.pins, inputs=inputs, scene=digest(scene_bin / "Nova.Scene.dll"),
                  client=digest(client) if client else None, packagedClient=client != CLIENT, installed=installed)
    for profile, source in (("preview", args.build), ("pack", args.pack)):
        result[profile] = run_profile(args, profile, source, scene_bin, client, expected)
    require(result["preview"]["installPin"] == result["pack"]["installPin"], "profiles use different SDKs")
    require(all(digest(ROOT / path) == value for path, value in inputs.items()), "source changed during run")
    require((not client or digest(client) == result["client"]) and digest(scene_bin / "Nova.Scene.dll") == result["scene"],
            "installed inputs changed during run")
    result["ok"] = True
    write(args.out / "result.json", result)
    print(json.dumps(dict(ok=True, scene=result["scene"], result=digest(args.out / "result.json"))))


if __name__ == "__main__":
    main()
