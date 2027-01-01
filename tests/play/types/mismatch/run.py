"""PLTYPE-01. Reproduce E1 with the archived Meadow app, then count Mover constructions."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import runpy
from shutil import copyfile
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[4]
PROBES = ROOT / "reports/architecture-639675f/probes"
PROBE_LF = {
    "typed.py": "d09d2ba866163e8f4baab7a8b203165476bfefcffc9bae2a79a07fce0b23b350",
    "mover/Mover.cs": "2c8f5838b66e5f7e0d14a22e59e921997fbc370e5c64bd9a00f68561d3368d6d",
    "mover/Program.cs": "baaa1452bf1c566990e13d026e45f539403b676292331f34a3f2295bd1e40206",
}
READER = "Nova.Assets.dll"
APP = "MeadowGame.dll"
KIT = {
    READER: "4f1681798b0855ab130a0b9cd93769870bda5342841bdd98383ff95144351454",
    "Nova.Language.dll": "3867a249ff4befd0fe0e691dea0e65e11eeed49fc9d20943892ce169795b6b25",
    "Nova.Scene.dll": "3eaa9409625bab83e6d6d3b711d25675ef17597961b9d6fe3740e266a353e895",
    "Nova.SceneAssets.dll": "fe0a167c6b1d0307e87680d7d787979ea3d8c5d6322c42faac21978bdea19ba7",
}
OLD_CATALOG = "78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8"
CATALOG = "d11cb191dbcd065f59c7fa8d699a919abd5af229fb84564da351066b1a42e46f"
GUID = "d639000000000001"
SPEED = "/children/0/components/0/fields/speed"
MARKER = b"Meadow.Mover.ctor"
STEPS = ("initial", "changed", "invalid", "repaired", "default")


def digest(file):
    return sha256(file.read_bytes()).hexdigest()


def save(path, data):
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def inputs(kit):
    for name, expected in PROBE_LF.items():
        raw = (PROBES / name).read_bytes().replace(b"\r\n", b"\n")
        require(sha256(raw).hexdigest() == expected, f"unexpected historical source {name}")
    for name, expected in KIT.items():
        require(digest(kit / "sdk" / name) == expected, f"unexpected StarlightCode SDK file {name}")
    require(digest(kit / "project/types.json") == OLD_CATALOG, "unexpected StarlightCode catalog")
    return dict(probes={name: digest(PROBES / name) for name in PROBE_LF},
                kit=str(kit), sdk=KIT, shippedCatalog=OLD_CATALOG, runner=digest(Path(__file__)))


def recorder(out):
    env = dict(os.environ, DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_CLI_USE_MSBUILD_SERVER="0", MSBUILDDISABLENODEREUSE="1",
               MSBuildEnableWorkloadResolver="false", NUGET_CERT_REVOCATION_MODE="offline",
               PYTHONDONTWRITEBYTECODE="1", PYTHONUTF8="1")
    for key in ("DOTNET_CLI_HOME", "NUGET_PACKAGES", "NUGET_HTTP_CACHE_PATH", "NUGET_SCRATCH", "TEMP"):
        (out / key).mkdir()
        env[key] = str(out / key)
    env["TMP"] = env["TMPDIR"] = env["TEMP"]
    commands = []

    def run(tag, command, expected=0):
        args = list(map(str, command))
        local = env.copy()
        if Path(args[0]).stem.lower() == "dotnet":
            local["DOTNET_ROOT"] = local["DOTNET_ROOT_X64"] = str(Path(args[0]).parent)
        result = subprocess.run(args, cwd=out, env=local, capture_output=True, timeout=600)
        commands.append(dict(stage=tag, cwd=str(out), args=args, expected=expected, code=result.returncode))
        save(out / "commands.json", commands)
        (out / f"{tag}.log").write_bytes(result.stdout)
        (out / f"{tag}.err").write_bytes(result.stderr)
        require(result.returncode == expected, f"{tag} returned {result.returncode}, see {out}")
        return result.stdout

    return run


def verify_catalog(project):
    declarations = json.loads((project / "nova.project.json").read_bytes())["declarations"]
    require(declarations == dict(version=1, path="types.json", sha256=CATALOG), "wrong declaration reference")
    catalog = project / "types.json"
    require(digest(catalog) == CATALOG, "unexpected Meadow catalog")
    item, = json.loads(catalog.read_bytes())["types"]
    field, = item["fields"]
    require((item["managedType"], item["guid"], field["name"], field["stableId"], field["type"],
             field["minimumText"], field["maximumText"], field["defaultText"], field["permissions"]) ==
            ("Meadow.Mover", GUID, "speed", "1", "float32", "0", "20", "1.5", ["create", "prefab", "read"]),
            "wrong Mover declaration")
    return field


def assemblies(folder):
    return {file.name: digest(file) for file in folder.glob("*.dll")}


def unchanged(shipped, matched):
    require(set(shipped) == set(matched) == set(KIT) | {APP, "Game.Types.dll"}, "wrong assembly set")
    require(all(shipped[name] == value for name, value in KIT.items()), "wrong sample assembly")
    require({name for name in shipped if shipped[name] != matched[name]} == {READER},
            "only Nova.Assets.dll may change")
    return {name: value for name, value in matched.items() if name != READER}


def verify_trace(stage, folder, stdout, stderr, counted):
    header, *events = map(json.loads, stdout.splitlines())
    require((header["state"], header["catalog"], header["version"]) == ("input", CATALOG, 1),
            f"{stage} wrong app catalog")
    for key, name in (("reader", READER), ("types", "Game.Types.dll"), ("adapter", "Nova.SceneAssets.dll")):
        require(Path(header[key]) == folder / name, f"{stage} loaded unexpected {key}")
    rejected = stage in ("shipped", "rollback")
    errors = stderr.splitlines()
    count = (3 if stage == "bounds" else 4) if counted and not rejected else 0
    require(errors == [MARKER] * count, f"{stage} unexpected constructor trace or stderr")
    if rejected:
        require(events == [dict(step="initial", state="rejected", code="catalog_digest_mismatch",
                                file="nova.project.json", path="/declarations/sha256",
                                active=None, speed=None, x=None)], f"{stage} unexpected mismatch")
        return events
    steps, speeds = STEPS, (4, 8, 8, 6, 1.5)
    if stage == "bounds":
        steps, speeds = ("minimum", "maximum", "invalid", "repaired"), (0, 20, 20, 6)
    require(tuple(e["step"] for e in events) == steps, f"{stage} wrong operation order")
    for e, speed in zip(events, speeds, strict=True):
        require((e["speed"], e["x"]) == (speed, speed / 2), f"{stage} wrong movement")
        if e["step"] == "invalid":
            require(e["state"] == "rejected" and e["active"] is True and e["code"] == "field_out_of_range"
                    and (e["file"], e["path"]) == ("assets/meadow.json", SPEED), "missing field diagnostic")
            continue
        origin = (("default", "catalog:" + CATALOG, f"/types/{GUID}/fields/1/defaultText")
                  if e["step"] == "default" else ("field", "assets/meadow.json", SPEED))
        require((e["state"], e["type"], e["field"], e["readerDigest"]) == ("loaded", GUID, "1", CATALOG)
                and (e["layer"], e["file"], e["path"]) == origin, f"{stage} wrong field origin")
    return events


def boundary_inputs(base, initial, repaired):
    directory = base / "bounds"
    directory.mkdir()
    document = json.loads(initial.read_bytes())
    paths = []
    for name, speed in (("minimum", 0), ("maximum", 20), ("invalid", 21)):
        document["children"][0]["components"][0]["fields"]["speed"] = speed
        paths.append(directory / f"{name}.json")
        save(paths[-1], document)
    return [*paths, repaired]


def replay(out, kit, dotnet, extractor, counted):
    out.mkdir()
    run = recorder(out)
    src = PROBES
    if counted:
        # Keep the original run byte-for-byte intact. Add a witness to a second source copy.
        src = out / "input"
        (src / "mover").mkdir(parents=True)
        copyfile(PROBES / "mover/Program.cs", src / "mover/Program.cs")
        raw = (PROBES / "mover/Mover.cs").read_bytes()
        point = b"    [DeclaredField("
        require(raw.count(point) == 1, "ambiguous constructor insertion point")
        ctor = b'    public Mover() => System.Console.Error.WriteLine("' + MARKER + b'");\n'
        (src / "mover/Mover.cs").write_bytes(raw.replace(point, ctor + point))
    binding = runpy.run_path(str(PROBES / "typed.py"))["check_binding"]
    binding(src, ROOT, out, kit, [sys.executable, "-B", "-X", "utf8"], dotnet, extractor, run)
    base = out / "mover"
    app, fixed = base / "bin/MeadowGame", base / "matched"
    project = base / "project"
    field = verify_catalog(project)
    shipped, matched = assemblies(app), assemblies(fixed)
    stable = unchanged(shipped, matched)
    require(json.loads((base / "binaries.json").read_bytes()) == dict(shipped=shipped, matched=matched),
            "historical assembly record disagrees with build")
    observations = {}

    def read(stage):
        stdout = (out / f"{stage}.log").read_bytes()
        stderr = (out / f"{stage}.err").read_bytes()
        if counted:
            observations[stage] = stderr.splitlines().count(MARKER)
        return verify_trace(stage, app if stage == "shipped" else fixed, stdout, stderr, counted)

    before = read("shipped")
    success = read("matched")
    changes = [base / "changes" / (name + ".json") for name in STEPS]
    scene = project / "assets/meadow.json"
    copyfile(changes[0], scene)
    # Reuse the exact same directory and application on both subsequent starts.
    cmd = [dotnet, fixed / APP, project, *changes]
    try:
        copyfile(app / READER, fixed / READER)
        require(assemblies(fixed) == shipped, "rollback changed other DLLs")
        run("rollback", cmd, expected=2)
        require(assemblies(fixed) == shipped and digest(scene) == digest(changes[0]),
                "mismatch modified the app or input")
        require(read("rollback") == before, "rollback diagnostic changed")
    finally:
        copyfile(base / "bin/Nova.Assets" / READER, fixed / READER)
    require(assemblies(fixed) == matched, "failed to restore the matching reader")
    run("restored", cmd)
    require(read("restored") == success, "restoration differs from matched run")
    bounds = boundary_inputs(base, changes[0], changes[3])
    copyfile(bounds[0], scene)
    run("bounds", [dotnet, fixed / APP, project, *bounds])
    limits = read("bounds")
    require(assemblies(fixed) == matched and verify_catalog(project) == field, "recovery changed build inputs")
    deps = json.loads((fixed / "MeadowGame.deps.json").read_bytes())
    return dict(unchanged=stable, reader=matched[READER], field=field, libraries=sorted(deps["libraries"]),
                mover=digest(src / "mover/Mover.cs"), mismatch=before[0], restored=success,
                bounds=limits, constructors=observations)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kit", type=Path, required=True, help="original StarlightCode folder")
    parser.add_argument("--dotnet", type=Path, required=True, help=".NET 10 dotnet executable")
    parser.add_argument("--extractor", type=Path, required=True, help=".NET 11 dotnet executable")
    parser.add_argument("--out", type=Path, required=True, help="new directory outside the checkout and inputs")
    args = parser.parse_args()
    kit, dotnet, extractor = (p.resolve(strict=True) for p in (args.kit, args.dotnet, args.extractor))
    out = args.out.resolve()
    require(not any(out.is_relative_to(p) for p in (ROOT, kit, dotnet.parent, extractor.parent)),
            "choose an external output directory")
    frozen = inputs(kit)
    out.mkdir(parents=True)
    save(out / "inputs.json", frozen)
    run = recorder(out)
    tools = dict(python=sys.version, system=platform.platform())
    for name, executable, major in (("application", dotnet, "10"), ("extractor", extractor, "11")):
        version = run(name, [executable, "--version"]).decode().strip()
        require(version.startswith(major + "."), f"{name} requires SDK {major}")
        runtimes = run(name + "-runtimes", [executable, "--list-runtimes"]).decode().splitlines()
        tools[name] = dict(path=str(executable), sha256=digest(executable), sdk=version, runtimes=runtimes)
    save(out / "versions.json", tools)
    original = replay(out / "original", kit, dotnet, extractor, False)
    counted = replay(out / "counted", kit, dotnet, extractor, True)
    for name in ("field", "libraries", "mismatch", "restored", "bounds", "reader"):
        require(original[name] == counted[name], f"constructor observation affected {name}")
    differences = {name for name, pin in original["unchanged"].items() if counted["unchanged"][name] != pin}
    require(differences == {"Game.Types.dll"}, "constructor witness must only change Game.Types.dll")
    require(inputs(kit) == frozen, "source or SDK changed during replay")
    save(out / "result.json", dict(task="PLTYPE-01", catalog=CATALOG, original=original, counted=counted))
    print(f"PLTYPE-01 passed. See {out / 'result.json'}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        sys.exit(f"PLTYPE-01 failed: {error}")
