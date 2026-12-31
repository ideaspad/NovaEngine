"""RFFX-01-MANAGED. Reserve Windows-CoreCLR and a fresh external output.

Use --native for the relocated native SDK and optionally --sdk for an installed
managed effect SDK. The asset reader is always built from its relocated package.
"""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
REFACTOR = HERE.parents[1]
ROOT = REFACTOR.parents[1]
sys.path[:0] = [str(p) for p in (REFACTOR / "load", REFACTOR / "data", ROOT / "tools/asset_baker",
                                ROOT / "tools/binding_generator")]
try:
    import card_fixture as cards
    from prepare import BINDINGS, _environment, digest
    from nova_baker.ref_delivery import build_delivery
finally:
    del sys.path[:4]


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def inventory(path):
    return {p.relative_to(path).as_posix(): digest(p) for p in sorted(path.rglob("*")) if p.is_file()}


def deliver(out, app, types, build_id, name):
    project, bundle = out / "projects" / name, out / "bundles" / name
    cards.make_project(project, types)
    path = project / cards.FX_PATH
    effect = json.loads(path.read_bytes())
    star = effect["emitters"][0]
    if name == "ordered":
        local = "9007199254740993"
        star["texture"] = {"key": "gear/blade", "localId": "7"}
        star["dependencies"] = [local]
        effect["emitters"].append(dict(localId=local, count=3, lifetimeMs=250, capacity=8, seed=7))
        history = project / cards.HISTORY_PATH
        ledger = json.loads(history.read_bytes())
        ledger["events"].append(dict(addLocal=cards.FX_GUID, localId=local))
        write(history, ledger)
    elif name == "seed":
        star["seed"] = 43
    elif name == "tight":
        star["capacity"] = 5
    if name != "original":
        write(path, effect)
    receipt = build_delivery(project, bundle, target="windows", build_id=build_id, abi=1,
                             types_sha256=cards.TYPES_SHA256)
    # The game receives the startup closure only, with no editor files or receipt.
    directory = app / name
    directory.mkdir()
    for file in ("catalog.json", "startup.pack"):
        shutil.copyfile(bundle / "delivery" / file, directory / file)
    return receipt["contentRevision"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "dotnet", "types", "native", "sdk"):
        parser.add_argument("--" + name, type=Path, required=name != "sdk")
    args = parser.parse_args()
    out = args.out.resolve()
    dotnet, types, native = (p.resolve(strict=True) for p in (args.dotnet, args.types, args.native))
    sdk = args.sdk.resolve(strict=True) if args.sdk else None
    if out.exists() or any(out.is_relative_to(p) for p in (ROOT, native, sdk, dotnet.parent, types.parent) if p):
        parser.error("expected a new isolated output directory")
    bindings = types.with_name("Nova.Types.g.cs")
    if digest(types) != cards.TYPES_SHA256 or digest(bindings) != BINDINGS:
        parser.error("expected RFTYPE-03 full catalog and bindings")
    dll = native / "bin/NovaEffects.dll"
    native_sha = digest(dll)
    out.mkdir(parents=True)
    tmp, src, app = (out / d for d in ("tmp", "src", "game"))
    for folder in (tmp, src, app):
        folder.mkdir()
    env = _environment(dotnet, tmp)
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>")

    def run(label, *args, cwd=out):
        command = list(map(str, args))
        result = subprocess.run(command, cwd=cwd, env=env, timeout=180,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = out / f"{label}.log"
        log.write_bytes(result.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=command, cwd=str(cwd), log=log.name, exit=result.returncode)), file=stream)
        check(result.returncode == 0, f"see {log}")
        return result.stdout.decode("utf-8-sig").strip()

    def install(label, script):
        prefix = out / label
        run(label, sys.executable, "-B", ROOT / script, "--prefix", prefix)
        return prefix.rename(out / f"{label} moved")

    def build(name, project, *flags):
        dest = out / "bin" / name
        run(name, dotnet, "build", src / project, "--disable-build-servers", "-c", "Release", "-m:1",
            "--output", dest, "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", f"-p:RestoreConfigFile={config}",
            f"-p:BaseIntermediateOutputPath={(out / 'obj' / name).as_posix()}/",
            f"-p:AssemblyName={name}", *flags)
        return dest / f"{name}.dll"

    version = run("dotnet", dotnet, "--version")
    check(version.startswith("10."), "expected .NET SDK 10")
    assets = install("assets", "engine/asset/preview/install.py") / "share/NovaAssets"
    effects = (sdk or install("effects", "sdk/presentation/vfx/install.py")) / "share/NovaEffects"
    installed = dict(assets=inventory(assets), effects=inventory(effects), native=native_sha)
    for path in (REFACTOR / "load/install/Reader.csproj", REFACTOR / "types/Health.cs", REFACTOR / "types/Sprite.cs",
                 bindings, HERE / "Consumer.csproj", HERE / "Program.cs"):
        shutil.copyfile(path, src / path.name)
    asset_dir = f"-p:NovaAssetsDir={assets.as_posix()}"
    catalog = build("Game.Types", "Reader.csproj", asset_dir)
    types_ref = f"-p:NovaTypesDll={catalog.as_posix()}"
    reader = build("Nova.Assets", "Reader.csproj", asset_dir, types_ref, "-p:NovaPackOnly=true")
    client = build("Consumer", "Consumer.csproj", types_ref, f"-p:NovaAssetsDll={reader.as_posix()}",
                   f"-p:NovaEffectsDir={effects.as_posix()}")
    for item in (client, reader, catalog, dll, client.with_suffix(".deps.json"), client.with_suffix(".runtimeconfig.json")):
        shutil.copyfile(item, app / item.name)
    build_id = digest(client)
    revisions = {name: deliver(out, app, types, build_id, name) for name in ("original", "seed", "tight", "ordered")}
    deployed = inventory(app)
    check(deployed[dll.name] == native_sha and len(set(revisions.values())) == 4, "delivery mismatch")
    command = (dotnet, app / client.name, build_id, *revisions.values())
    observed = json.loads(run("first", *command, cwd=app))
    check(observed == json.loads(run("repeat", *command, cwd=app)), "cold replay mismatch")
    check(deployed == inventory(app), "runtime changed deployed files")
    check(installed == dict(assets=inventory(assets), effects=inventory(effects), native=digest(dll)),
          "installed SDK changed")
    write(out / "summary.json", dict(task="RFFX-01-MANAGED", dotnet=version, types=digest(types), source=inventory(src),
                                     runner=digest(Path(__file__)), installed=installed, deployed=deployed,
                                     revisions=revisions, observed=observed, commands=digest(out / "commands.jsonl")))
    print("RFFX-01-MANAGED", digest(out / "summary.json"))


if __name__ == "__main__":
    main()
