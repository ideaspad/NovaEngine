"""PLEDIT-04. Compare live source edits and source-free Windows CPU particle playback."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TOOLS = ROOT / "tools/binding_generator"
sys.path[:0] = [str(TOOLS), str(ROOT / "tools/asset_baker")]
try:
    from project_build import _environment
    from nova_baker.ref_delivery import build_delivery
    from nova_baker.structured_graph import GraphError
finally:
    del sys.path[:2]

FX = "Assets/stars.json"
GUID = "c300000000000025"
LOCAL = "9007199254740992"


def cases():
    # Every rejection must preserve the last good effect. Follow it immediately
    # with a real repair, trying both bounds for each invalid spelling.
    yield "original", "42", True
    for label, token in (("negative-zero", "-0"), ("negative", "-1"), ("fraction", "0.0"),
                         ("exponent", "0e0"), ("overflow", "4294967296")):
        for suffix, valid in (("zero", "0"), ("max", "4294967295")):
            name = label + "-" + suffix
            yield name, token, False
            yield "fixed-" + name, valid, True


CASES = tuple(cases())


def check(condition, detail):
    if not condition:
        raise AssertionError(detail)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def write(path, obj):
    path.write_bytes((json.dumps(obj, ensure_ascii=False, indent=2) + "\n").encode())


def prepare(source, app, namespace):
    project = shutil.copytree(source, app / "project")
    manifest, ids = project / "nova.project.json", project / "assets.ids.json"
    data, ledger = json.loads(manifest.read_bytes()), json.loads(ids.read_bytes())
    key = namespace + ":fx/stars"
    data["groups"]["startup"].append(key)
    ledger["events"].append(dict(allocate=GUID, key=key, locals=[LOCAL]))
    write(manifest, data)
    write(ids, ledger)
    check(not (project / FX).exists(), "fixture would replace an existing effect")
    inputs = app / "inputs"
    inputs.mkdir()
    emitter = dict(localId=LOCAL, name="星光", count=12, lifetimeMs=500, capacity=48, seed=42)
    value = dict(schemaVersion=1, guid=GUID, key="fx/stars", type="VFX", emitters=[emitter])
    template = (json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode()
    check(template.count(b'"seed": 42') == 1, "expected exactly one seed")
    args = []
    for name, token, valid in CASES:
        path = inputs / name
        path.write_bytes(template.replace(b'"seed": 42', b'"seed": ' + token.encode()))
        args.extend((name, token, digest(path) if valid else "-"))
    return project, inputs, args


def deliver(out, app, project, inputs, build, types, preview):
    """Re-submit exactly the previewed bytes. No pack exists during preview."""
    args, refused = [], []
    for name, token, valid in CASES:
        dest = out / "deliveries" / name
        raw = (inputs / name).read_bytes()
        (project / FX).write_bytes(raw)
        try:
            receipt = build_delivery(project, dest, target="windows", build_id=build, abi=1, types_sha256=types)
        except GraphError as error:
            check(not valid and not dest.exists(), f"unexpected rejection or partial delivery: {name}")
            check(error.path == ("emitters", 0, "seed") and error.file == FX and
                  error.code == "invalid_emitter_parameter" and
                  error.offset == raw.index(b'"seed": ') + len(b'"seed": '), f"wrong diagnostic: {error}")
            refused.append(dict(name=name, token=token, hash=digest(project / FX), Code=error.code,
                                File=error.file, Path="/emitters/0/seed", Offset=error.offset,
                                Generation=len(args) // 3))
            continue
        check(valid, f"bad seed published: {name}")
        origins = json.loads((dest / "sources.json").read_bytes())
        check(origins["files"][GUID]["document"] == dict(path=FX, sha256=digest(inputs / name)),
              "unexpected delivery input")
        directory = shutil.copytree(dest / "delivery", app / name)
        check(set(inventory(directory)) == {"catalog.json", "startup.pack"}, "expected only startup content")
        args.extend((name, token, receipt["contentRevision"]))
    check(refused == preview["rejected"],
          "preview and publisher disagree about invalid bytes or diagnostics")
    return args, refused


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("preview", "pack", "native", "dotnet", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--preview-pin", required=True)
    parser.add_argument("--pack-pin", required=True)
    args = parser.parse_args()
    typed = {p: getattr(args, p).resolve(strict=True) for p in ("preview", "pack")}
    native = args.native.resolve(strict=True) / "bin/NovaEffects.dll"
    dotnet = args.dotnet.resolve(strict=True)
    out = args.out.resolve()
    if out.exists() or any(out.is_relative_to(p) for p in (ROOT, *typed.values(), dotnet.parent, native.parents[1])):
        parser.error("expected a fresh external output directory")
    out.mkdir(parents=True)
    env = _environment(out, dotnet)

    def run(label, *command, cwd=out):
        command = list(map(str, command))
        result = subprocess.run(command, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=180)
        log = out / (label + ".log")
        log.write_bytes(result.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=command, cwd=str(cwd), exit=result.returncode, log=log.name)), file=stream)
        check(result.returncode == 0, f"see {log}")
        return result.stdout.decode("utf-8-sig").strip()

    python = (sys.executable, "-I", "-B", "-S", "-X", "utf8")
    info = {}
    for profile, path in typed.items():
        pin = getattr(args, profile + "_pin")
        info[profile] = json.loads(run("verify-" + profile, *python, TOOLS / "project_types.py", "--verify", path,
                                      "--pin", pin))
        check(info[profile]["profile"] == profile, "wrong profile")
    for key in ("namespace", "digest", "sdkPin", "dotnet"):
        check(info["preview"][key] == info["pack"][key], f"mismatched {key}")
    check(inventory(typed["preview"] / "project") == inventory(typed["pack"] / "project"), "different projects")
    namespace = info["preview"]["namespace"]
    sdk = out / "effects"
    run("install", *python, ROOT / "sdk/presentation/vfx/install.py", "--prefix", sdk)
    src = out / "src"
    src.mkdir()
    for name in ("Effects.csproj", "Program.cs"):
        shutil.copyfile(HERE / name, src / name)
    version = info["preview"]["dotnet"]
    write(out / "global.json", dict(sdk=dict(version=version, rollForward="disable")))
    check(version.startswith("10.") and run("dotnet", dotnet, "--version") == version, "expected matching .NET 10")
    (out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    for profile, path in typed.items():
        app = out / profile
        run("build-" + profile, dotnet, "build", src / "Effects.csproj", "-c", "Release", "--output", app,
            "--disable-build-servers", "-m:1", "--configfile", out / "NuGet.Config", "-p:UseSharedCompilation=false",
            "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false", "-p:NuGetAudit=false",
            "-p:ImportDirectoryPackagesProps=false",
            f"-p:BaseIntermediateOutputPath={(out / 'obj' / profile).as_posix()}/",
            f"-p:TypeBin={(path / 'bin').as_posix()}", f"-p:NovaPackOnly={profile == 'pack'}",
            f"-p:NovaEffectsDir={(sdk / 'share/NovaEffects').as_posix()}")
        shutil.copyfile(native, app / native.name)
        for name in ("Game.Types.dll", "Nova.Assets.dll", "Nova.Language.dll", "Nova.Scene.dll"):
            check(digest(app / name) == digest(path / "bin" / name), f"{profile} changed {name}")
    source, player = out / "preview", out / "pack"
    binaries = inventory(player)
    check(set(binaries) == {"Effects.dll", "Effects.deps.json", "Effects.runtimeconfig.json", "Game.Types.dll",
                            "Nova.Assets.dll", "Nova.Language.dll", "Nova.Scene.dll", native.name}, "unexpected files")
    build = sha256(json.dumps(binaries, sort_keys=True).encode()).hexdigest()
    env["PATH"] = ""
    project, inputs, edits = prepare(typed["preview"] / "project", source, namespace)
    pins = inventory(inputs)
    preview = json.loads(run("source", dotnet, "Effects.dll", namespace, build, *edits, cwd=source))
    check(pins == inventory(inputs), "edited fixture changed during preview")
    check([r["name"] for r in preview["requests"]] == [name for name, _, _ in CASES] and
          all(FX in r["Reads"] and not any(p.endswith(".pack") for p in r["Reads"]) for r in preview["requests"]),
          "source reads")
    packed, refused = deliver(out, player, project, inputs, build, info["pack"]["digest"], preview)
    source.rename(out / "withheld-preview")
    check(not project.exists(), "source was not detached")
    deployed = inventory(player)
    expected = {name + "/" + file for name in packed[::3] for file in ("startup.pack", "catalog.json")}
    check(set(deployed) == expected | set(binaries), "unexpected player content")
    command = (dotnet, "Effects.dll", namespace, build, *packed)
    release = json.loads(run("player", *command, cwd=player))
    check(release == json.loads(run("repeat", *command, cwd=player)), "cold replay mismatch")
    check(inventory(player) == deployed and digest(native) == deployed[native.name], "player modified")
    check(not release["rejected"] and all(set(r["Reads"]) == {"catalog.json", "startup.pack"}
                                         for r in release["requests"]), "pack reads")
    check([(r["name"], r["ContentRevision"]) for r in release["requests"]] == list(zip(packed[::3], packed[2::3])),
          "unexpected delivery revision")
    check(preview["emissions"] == release["emissions"], "player differs from source")
    observed = release["emissions"]
    check([(r["name"], r["token"]) for r in observed] == [(n, t) for n, t, ok in CASES if ok], "missing case")
    hashes = {row["token"]: row["particles"] for row in observed}
    check(len(set(hashes.values())) == 3 and all(hashes[r["token"]] == r["particles"] for r in observed),
          "seed replay")
    write(out / "summary.json", dict(task="PLEDIT-04", dotnet=version, types=info, native=digest(native),
                                     installed=inventory(sdk), deployed=deployed, preview=preview, pack=release,
                                     inputs=pins, build=build, publisherRejected=refused,
                                     commands=digest(out / "commands.jsonl"),
                                     runner=digest(Path(__file__)), source=inventory(src)))
    print("PLEDIT-04", namespace, digest(out / "summary.json"))


if __name__ == "__main__":
    main()
