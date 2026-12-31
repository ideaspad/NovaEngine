"""RFLOAD-03-INSTALL. From the repository root, reserve Windows-CoreCLR and run

python -B tests/refactor/load/install/test_install.py --out <new-external-dir> --dotnet <dotnet-10.exe>
    --types <RFTYPE-03-full/types.json> --legacy <RFLOAD-01-run3/compile/host/Host.dll>

Omitting --legacy skips only the historical binary check and records null.
Reader.csproj shows the three independent builds. Only the reader imports
Nova.Assets.props. NovaPackOnly=true selects delivery for that reader and game.
"""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
PREVIEW = ROOT / "engine/asset/preview"
sys.path[:0] = [str(p) for p in (HERE.parent, HERE.parents[1] / "data", ROOT / "tools/asset_baker",
                                ROOT / "tools/binding_generator")]
try:
    import card_fixture
    import prepare
    from nova_baker import ref_delivery
finally:
    del sys.path[:4]

SOURCES = [PREVIEW / name for name in ("Nova.Assets.props", "SourceStore.cs", "SourceIdentity.cs",
                                      "FieldCatalog.cs", "AssetReader.cs", "AssetGraph.cs", "PackReader.cs")]
SOURCES.extend([ROOT / "engine/bridges/resources/PreviewLoader.cs",
                ROOT / "engine/reflection/managed/Nova.Declarations.cs"])
LEGACY = "8390b118655b8a24bb8bbdb35b943ab3076224423fc85cc49faaa4c543a0171e"


def check(ok, reason):
    if not ok:
        raise AssertionError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in root.rglob("*") if p.is_file()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "dotnet", "types", "legacy"):
        parser.add_argument("--" + name, type=Path, required=name != "legacy")
    args = parser.parse_args()
    out, dotnet, types = args.out.resolve(), args.dotnet.resolve(strict=True), args.types.resolve(strict=True)
    if any(out.is_relative_to(p) for p in (ROOT, dotnet.parent, types.parent)):
        parser.error("use a fresh external output")
    legacy = args.legacy.resolve(strict=True) if args.legacy else None
    check(not legacy or digest(legacy) == LEGACY, "expected RFLOAD-01/run3 Host.dll")
    bindings = types.with_name("Nova.Types.g.cs")
    check(digest(types) == prepare.CATALOG and digest(bindings) == prepare.BINDINGS, "incorrect full catalog")
    out.mkdir(parents=True)
    tmp, app = out / "tmp", out / "game"
    tmp.mkdir()
    app.mkdir()
    env = prepare._environment(dotnet, tmp)
    (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    installer = PREVIEW / "install.py"
    clients = [HERE / "Reader.csproj", HERE / "Program.cs", HERE.parents[1] / "types/Health.cs",
               HERE.parents[1] / "types/Sprite.cs"]
    paths = [*SOURCES, installer, *clients, Path(__file__).resolve(), Path(prepare.__file__),
             Path(card_fixture.__file__), Path(ref_delivery.__file__)]
    pins = {p.relative_to(ROOT).as_posix(): digest(p) for p in paths}
    rejected = {}

    def run(label, *args, errors=()):
        command = list(map(str, args))
        result = subprocess.run(command, cwd=out, env=env, timeout=120,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = out / f"{label}.log"
        log.write_bytes(result.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=command, log=log.name, exit=result.returncode, errors=errors)), file=stream)
        text = result.stdout.decode("utf-8-sig", "replace")
        check(bool(result.returncode) == bool(errors) and all(e in text for e in errors), f"see {log}")
        if errors:
            rejected[label] = errors
        return text.strip()

    version = run("sdk", dotnet, "--version")
    check(version.startswith("10."), "use the .NET 10 SDK")
    producer = out / "producer"
    for source in [installer, *SOURCES]:
        target = producer / source.relative_to(ROOT)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    script = producer / installer.relative_to(ROOT)
    (script.parent / "Unlisted.cs").write_text("#error unexpected source")
    prefix = out / "prefix"
    command = (sys.executable, "-B", script, "--prefix", prefix)
    reader = script.parent / "PackReader.cs"
    saved = reader.rename(out / reader.name)
    run("missing-source", *command, errors=("PackReader.cs",))
    check(not prefix.exists(), "incomplete install was published")
    saved.rename(reader)
    run("install", *command)
    run("overwrite", *command, errors=("prefix already exists",))
    moved = prefix.rename(out / "moved SDK")
    producer.rename(out / "retired producer")
    share = moved / "share/NovaAssets"
    expected = {"share/NovaAssets/" + p.name: digest(p) for p in SOURCES}
    check(inventory(moved) == expected, "installed file set or bytes differ")
    for path in [*clients, bindings]:
        shutil.copyfile(path, app / path.name)

    def build(label, assembly, *flags, errors=()):
        dest = out / "bin" / label
        run(label, dotnet, "build", app / "Reader.csproj", "--disable-build-servers", "-c", "Release",
            "-m:1", "--output", dest, "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", f"-p:RestoreConfigFile={out / 'NuGet.Config'}",
            f"-p:BaseIntermediateOutputPath={(out / 'obj' / label).as_posix()}/", f"-p:AssemblyName={assembly}",
            *flags, errors=errors)
        dll = dest / (assembly + ".dll")
        check(dll.is_file() != bool(errors), f"unexpected build output {label}")
        return dll

    sdk = f"-p:NovaAssetsDir={share.as_posix()}"
    declarations = build("types", "Game.Types", sdk)
    refs = f"-p:NovaTypesDll={declarations.as_posix()}"
    pack = "-p:NovaPackOnly=true"
    reader = share / "PackReader.cs"
    saved = reader.rename(out / reader.name)
    source = build("source", "Nova.Assets", sdk, refs)
    build("missing-pack", "Nova.Assets", sdk, refs, pack, errors=("CS2001", "PackReader.cs"))
    saved.rename(reader)
    build("pack-conflict", "Nova.Assets", sdk, refs, pack, "-p:DefineConstants=GAME_BUILD",
          errors=("NovaPackOnly", "NOVA_PACK_ONLY"))
    build("source-conflict", "Nova.Assets", sdk, refs, "-p:NovaPackOnly=false", "-p:DefineConstants=NOVA_PACK_ONLY",
          errors=("NovaPackOnly", "NOVA_PACK_ONLY"))
    package = build("package", "Nova.Assets", sdk, refs, pack)
    moved.rename(out / "retired SDK")
    source_ref = f"-p:NovaAssetsDll={source.as_posix()}"
    pack_ref = f"-p:NovaAssetsDll={package.as_posix()}"
    if legacy:
        build("legacy", "Reader", f"-p:NovaAssetsDll={legacy.as_posix()}", errors=("CS1501", "Prepare"))
    build("no-delivery", "Reader", refs, source_ref, pack, errors=("CS0103", "PackReader"))
    build("no-preview", "Reader", refs, pack_ref, errors=("CS0712", "PreviewLoader"))
    preview = build("preview", "Reader", refs, source_ref)
    shipping = build("shipping", "Reader", refs, pack_ref, pack)
    for game, library in ((preview, source), (shipping, package)):
        files = {p.name: digest(p) for p in game.parent.glob("*.dll")}
        check(files == {p.name: digest(p) for p in (game, library, declarations)}, "incorrect DLL deployment")

    project = out / "project"
    card_fixture.make_project(project, types)
    build_id = digest(shipping)
    receipt = ref_delivery.build_delivery(project, out / "bundle", target="windows", build_id=build_id,
                                          abi=1, types_sha256=digest(types))
    live = json.loads(run("source-read", dotnet, preview, project))
    project.rename(out / "retired project")
    mounted = json.loads(run("package-read", dotnet, shipping, out / "bundle/delivery",
                             receipt["contentRevision"], build_id))
    check(live == mounted == dict(assets=7, panel=1, scene=0.5, maxHp=150, stars=12), "gameplay inputs differ")
    check(all(digest(ROOT / key) == pin for key, pin in pins.items()), "inputs changed during test")
    check(inventory(out / "retired SDK") == expected, "installed files changed")
    report = dict(sdk=version, inputs=pins, catalog=digest(types), bindings=digest(bindings),
                  legacy=digest(legacy) if legacy else None, rejected=rejected, installed=expected,
                  artifacts=inventory(out / "bin"), revision=receipt["contentRevision"], observed=live)
    (out / "summary.json").write_text(json.dumps(report, indent=2, sort_keys=True), encoding="utf-8")
    print("RFLOAD-03-INSTALL", digest(out / "summary.json"))


if __name__ == "__main__":
    main()
