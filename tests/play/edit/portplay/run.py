"""PLEDIT-02/04. Real Starport button routing from staged SceneAssets and delivery."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAME = ROOT / "games/Starport/Scripts/Game.cs"
AUTHORING = ROOT / "games/authoring/Starport"
SCENE_CLIENT = ROOT / "sdk/packaging/authoring/SceneClient/ProjectScene.cs"
TYPES = ROOT / "tools/binding_generator/project_types.py"
OPERATE = HERE.parent / "port/operate.py"
PYTHON = (sys.executable, "-I", "-B", "-S", "-X", "utf8")
sys.path[:0] = [str(HERE), str(OPERATE.parent), str(TYPES.parent), str(ROOT / "tools/asset_baker")]

from project_build import _environment
from nova_baker.ref_delivery import build_delivery


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False), encoding="utf-8")


def invoke(work, env, log, *args, data=None, status=0):
    raw = None if data is None else json.dumps(data, allow_nan=False).encode("utf-8")
    with log.open("xb") as stdout, log.with_suffix(".stderr").open("xb") as stderr:
        result = subprocess.run(args, cwd=work, env=env, input=raw, stdout=stdout, stderr=stderr, timeout=180)
    if result.returncode != status:
        raise ValueError(f"Unexpected exit {result.returncode} for {args}. See {log} and .stderr")
    if log.suffix == ".json":
        return json.loads(log.read_bytes())


def stage(folder):
    folder.mkdir()
    source = GAME.read_text(encoding="utf-8")
    # Scope the injection to right-button geometry. Keep Port.Update, UiContext,
    # all input/label/physics code, and the existing draw order in the original.
    edits = (
        ("internal sealed class Port : Game2D", "internal sealed partial class Port : Game2D"),
        ("UiRect right = left with { X = left.X + w / 2 };", "UiRect right = Right(left, w, scale);"),
        ("frame.Draw(11, right.X,", "right = Right(left, w, scale, draw: true);\n        frame.Draw(11, right.X,"),
    )
    for old, new in edits:
        if source.count(old) != 1:
            raise ValueError(f"Review Starport layout injection after Game.cs change at {old!r}")
        source = source.replace(old, new)
    (folder / "Game.cs").write_text(source, encoding="utf-8")
    for file in (HERE / "PortPlay.csproj", HERE / "Buttons.cs", HERE / "Playback.cs"):
        shutil.copyfile(file, folder / file.name)
    (folder / "NuGet.Config").write_bytes(
        b"<configuration><packageSources><clear/></packageSources></configuration>")


def compile_host(dotnet, env, generated, folder, profile, scene_client):
    stage(folder)
    invoke(folder, env, folder / "build.log", dotnet, "build", "PortPlay.csproj", "-c", "Release",
           "--configfile", "NuGet.Config", "--disable-build-servers", "-p:UseSharedCompilation=false",
           "-p:NuGetAudit=false", "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
           "-p:ImportDirectoryPackagesProps=false", f"-p:TypeBin={generated / 'bin'}", f"-p:Profile={profile}",
           f"-p:SceneClient={scene_client}")
    binary = folder / "bin/Release/net10.0"
    for dll in (generated / "bin").glob("*.dll"):
        if digest(binary / dll.name) != digest(dll):
            raise ValueError(f"Wrong {profile} assembly {dll.name}")
    return binary / "PortPlay.dll"


def transact(work, env, generated):
    from operate import BUTTON, CHINESE_GROUND, INHERITED
    from nova_baker import edit_transaction as tx, scene_edits, state_edit

    project = work / "project"
    shutil.copytree(generated / "project", project)

    def edit(label, action, status=0):
        return invoke(work, env, work / (label + ".json"), *PYTHON, OPERATE,
                      "--project", project, "--action", action, status=status)

    reports = {"shared": edit("shared", "inspect")}
    denied = edit("denied", "widen", status=2)
    if denied["ok"] or denied["error"]["code"] != "shared_state":
        raise ValueError("Expected refusal before state split")
    if edit("unchanged", "inspect")["digest"] != reports["shared"]["digest"]:
        raise ValueError("Rejected edit changed the shared project")
    for label in ("shared", "split", "widen", "restore"):
        if label != "shared":
            reports[label] = edit(label, label)
        report = reports[label]
        if (not report["ok"] or report["width"] != (420 if label == "widen" else 378)
                or report["shared"] != (label == "shared") or report["committed"] != (label != "shared")):
            raise ValueError(f"Unexpected {label} edit receipt")
        shutil.copytree(project, work / "snapshots" / label)
    # Counterexample to position-based selection and a fixed 420 px branch.
    routes = reports["restore"]["routes"]
    order = [routes[k] for k in ("1", "2", "0")]
    reorder = scene_edits.plan_reorder(tx.snapshot(project), BUTTON.scene, order)
    moved = tx.commit(reorder, approved=reorder.digest)
    change = state_edit.plan_value(moved, BUTTON, CHINESE_GROUND, expected=INHERITED, raw_value=b"400")
    tx.commit(change, approved=change.digest)
    reports["moved"] = edit("moved", "inspect")
    if reports["moved"]["routes"] != routes or reports["moved"]["width"] != 400:
        raise ValueError("Wrong placement after reorder")
    shutil.copytree(project, work / "snapshots/moved")
    return reports


def source_paths(target, report, pin):
    # Shipping resolves GUID-based document paths. The development receipt
    # maps them back after playback, without exposing source names to the game.
    origins = json.loads((target / "sources.json").read_bytes())
    if origins["contentRevision"] != pin:
        raise ValueError("Stale delivery source map")
    paths = {}
    for guid, file in origins["files"].items():
        doc = file["document"]
        if report["source"]["readSet"][doc["path"]] != doc["sha256"]:
            raise ValueError(f"Wrong source digest for {guid}")
        paths[f"assets/{guid}.json"] = doc["path"]
    return paths


def run(dotnet, out, preview, pack, scene_client=SCENE_CLIENT):
    from cases import scenarios, verify

    if any(out.is_relative_to(root) for root in (ROOT, preview, pack, dotnet.parent)):
        raise ValueError("Use a fresh output outside the project and input roots")
    out.mkdir(parents=True)
    env = _environment(out, dotnet)
    profiles = {"preview": preview, "pack": pack}
    builds, hosts = {}, {}
    sources = {p.relative_to(AUTHORING).as_posix(): digest(p) for p in AUTHORING.rglob("*") if p.is_file()}
    client_hash = digest(SCENE_CLIENT)
    if digest(scene_client) != client_hash:
        raise ValueError("SceneClient differs from the SDK template")
    for profile, generated in profiles.items():
        info = invoke(out, env, out / f"{profile}-build.json", *PYTHON, TYPES, "--verify", generated)
        if not info["ok"] or info["profile"] != profile or info["namespace"] != "starport":
            raise ValueError(f"Expected a Starport {profile} build")
        if json.loads((generated / "build.json").read_bytes())["project"] != sources:
            raise ValueError(f"Rebuild {profile} from games/authoring/Starport")
        builds[profile] = info
    for field in ("sdkPin", "digest"):
        if builds["preview"][field] != builds["pack"][field]:
            raise ValueError(f"Mixed project builds at {field}")
    save(out / "global.json", dict(sdk=dict(version=builds["preview"]["dotnet"], rollForward="disable")))
    for profile, generated in profiles.items():
        hosts[profile] = compile_host(dotnet, env, generated, out / profile, profile, scene_client)
        if digest(scene_client) != client_hash:
            raise ValueError("SceneClient changed during build")
    for name in ("Game.cs", "Buttons.cs", "Playback.cs", "PortPlay.csproj"):
        if digest(out / "preview" / name) != digest(out / "pack" / name):
            raise ValueError(f"Staging changed between profiles at {name}")
    reports = transact(out, env, preview)
    events, checks = scenarios()
    save(out / "events.json", events)
    source = out / "snapshots"
    inputs = {name: {"directory": str(source / name)} for name in reports}
    direct = invoke(hosts["preview"].parent, env, out / "preview.json", dotnet, hosts["preview"],
                    data=dict(sources=inputs, events=events))
    summary = verify(direct, events, checks, reports)
    save(out / "preview-summary.json", summary)

    # No packing during the edit loop. Only hand delivery/ to a separate pack-only process.
    inputs, paths = {}, {}
    player = out / "detached"
    app = player / "app"
    app.mkdir(parents=True)
    for artifact in hosts["pack"].parent.iterdir():
        if artifact.suffix in (".dll", ".json"):
            shutil.copyfile(artifact, app / artifact.name)
    factory = digest(pack / "bin/Game.Factory.dll")
    if digest(app / "Game.Factory.dll") != factory:
        raise ValueError("Detached player has a different factory")
    for name in reports:
        target = out / "bundles" / name
        receipt = build_delivery(source / name, target, target="windows", abi=1, build_id=factory,
                                 types_sha256=builds["pack"]["digest"])
        if receipt["buildId"] != factory:
            raise ValueError(f"Unexpected {name} delivery build ID")
        shutil.copytree(target / "delivery", player / name)
        inputs[name] = dict(directory=str(player / name), pin=receipt["contentRevision"],
                            buildId=receipt["buildId"])
        paths[receipt["contentRevision"]] = source_paths(target, reports[name], receipt["contentRevision"])
    source.rename(out / "saved-snapshots")
    (out / "project").rename(out / "saved-project")
    # The receipt pin identifies the entire build.json. Earlier recordings used
    # it as a factory ID, causing every delivery to fail in the official client.
    wrong = dict(inputs["shared"], buildId=builds["pack"]["pin"])
    refused = invoke(app, env, out / "wrong-build-id.json", dotnet, app / "PortPlay.dll",
                     data=dict(sources={"shared": wrong}, events=events[:1]), status=2)
    if refused.get("code") != "factory_build_mismatch" or refused.get("path") != "/buildId":
        raise ValueError("Expected a host factory ID rejection")
    packed = invoke(app, env, out / "pack.json", dotnet, app / "PortPlay.dll",
                    data=dict(sources=inputs, events=events))
    for frame in packed:
        for value in (frame["drawn"], *frame["entries"].values()):
            value["file"] = paths[frame["candidate"]][value["file"]]
    verify(packed, events, checks, reports, pins={k: v["pin"] for k, v in inputs.items()})
    for i, (a, b) in enumerate(zip(direct, packed, strict=True)):
        for key in a.keys() | b.keys():
            if key not in ("revision", "candidate") and a[key] != b[key]:
                raise ValueError(f"Preview vs delivery mismatch on frame {i + 1} at {key}")
    result = dict(ok=True, cpuOnly=True, game=digest(GAME), staged=digest(out / "preview/Game.cs"),
                  sdk=builds["preview"]["sdkPin"], types=builds["preview"]["digest"],
                  buildId=factory, contentRevisions={name: entry["pin"] for name, entry in inputs.items()},
                  sceneClient=client_hash, authoring=sources, builds={p: builds[p]["pin"] for p in profiles},
                  traces={p: digest(out / (p + ".json")) for p in profiles}, **summary)
    save(out / "result.json", result)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("preview", "pack", "dotnet", "out"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--scene-client", type=lambda p: Path(p).resolve(), default=SCENE_CLIENT,
                        help="Installed ProjectScene.cs matching the SDK template")
    print(json.dumps(run(**vars(parser.parse_args())), ensure_ascii=False))
