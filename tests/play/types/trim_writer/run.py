"""Run the RFLOAD-03 pack projection with reflection off, before and after ILLink.

Use --dotnet (SDK 10.0.405), --linker (Microsoft.NET.ILLink.Tasks.10.0.16.nupkg),
--types (RFTYPE-03 full types.json next to Nova.Types.g.cs) and a fresh external --out.
"""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tests/refactor/load/pack/reader"))
try:
    import test_reader as reader
finally:
    del sys.path[0]

f = reader.f
LINKER = "134764dcc75bf66ab8e69ac8326eeb580df4ed6ac149a997db5e94bf38c38e45"


def expected(folder, name, complete):
    """Pin the old compact field order independently of both catalog and C# writer."""
    later = complete and name != "only"
    roots = ["game:shop/main", "game:hero/health"] if later else []
    if name == "order":
        roots.reverse()
    manifest = dict(namespace="game", assetRoots=["assets"], identityFiles=["assets.ids.json"],
                    declarations=dict(path="types.json", version=1, sha256=f.TYPES_SHA256),
                    groups=dict(startup=["game:shop/panel"], onDemand=roots))
    events = []
    if name == "redirects":
        events.append(dict(allocate=f.IMAGE_GUID, key="game:classic", locals=["7"]))
        for old, new in [("classic", "interim"), ("interim", "gear/blade")]:
            events.append(dict(rename=f.IMAGE_GUID, old="game:" + old, new="game:" + new, redirect=True))
    else:
        events.append(dict(allocate=f.IMAGE_GUID, key="game:gear/blade", locals=["7"]))
    if later:
        events.append(dict(allocate=f.SCENE_GUID, key="game:shop/main", locals=["16", "17"]))
    events.extend([dict(allocate=f.CARD_GUID, key="game:ui/card", locals=["4"]),
                   dict(allocate=f.SWORD_GUID, key="game:ui/sword", locals=["11", "12", "9"]),
                   dict(allocate=f.UI_GUID, key="game:shop/panel", locals=["16", "17"])])
    key = {} if name == "keyless" else {"key": "game:fx/stars"}
    events.append(dict(allocate=f.FX_GUID, **key, locals=["9007199254740992"]))
    if later:
        events.append(dict(allocate=f.DATA_GUID, key="game:hero/health", locals=[]))
    dest = folder / ("complete" if complete else "startup")
    dest.mkdir()
    for file, data in ((f.PROJECT_PATH, manifest), (f.HISTORY_PATH, dict(events=events))):
        (dest / file).write_bytes(json.dumps(data, separators=(",", ":")).encode())


def fixtures(out, types):
    for name in ("A", "only", "order", "image", "redirects", "keyless"):
        project = out / (name + "-project")
        f.make_project(project, types)

        def edit(file, change):
            path = project / file
            doc = json.loads(path.read_bytes())
            change(doc)
            path.write_bytes(json.dumps(doc, ensure_ascii=False).encode())

        if name == "only":
            edit(f.PROJECT_PATH, lambda m: m["groups"].pop("onDemand"))
        elif name == "order":
            edit(f.PROJECT_PATH, lambda m: m["groups"]["onDemand"].reverse())
        elif name == "image":
            shutil.copyfile(f.PNG.with_name("star.png"), project / f.IMAGE_PATH)
        elif name == "redirects":
            def rename(ledger):
                ledger["events"][0]["key"] = "game:classic"
                ledger["events"].extend([
                    dict(rename=f.IMAGE_GUID, old="game:classic", new="game:interim", redirect=True),
                    dict(rename=f.IMAGE_GUID, old="game:interim", new="game:gear/blade", redirect=True)])
            edit(f.HISTORY_PATH, rename)
        elif name == "keyless":
            def direct_refs(ui):
                for button in ui["children"]:
                    button["effect"] = dict(guid=f.FX_GUID)
            edit(f.UI_PATH, direct_refs)
            edit(f.FX_PATH, lambda fx: fx.pop("key"))
            edit(f.HISTORY_PATH, lambda doc: next(e for e in doc["events"] if e["allocate"] == f.FX_GUID).pop("key"))
        reader.ref_delivery.build_delivery(project, out / name, target="windows", abi=1,
                                           build_id="a" * 64, types_sha256=f.TYPES_SHA256)
        for complete in (False, True):
            expected(out / name, name, complete)


def run(out, types, dotnet, linker):
    dotnet, types, linker = (p.resolve(strict=True) for p in (dotnet, types, linker))
    out = out.resolve()
    reader.check(not any(out.is_relative_to(p) for p in (ROOT, types.parent, dotnet.parent, linker.parent)),
                 "use a fresh external directory")
    binding = types.with_name("Nova.Types.g.cs")
    reader.check(reader.prepare.digest(binding) == reader.prepare.BINDINGS, "wrong generated declarations")
    reader.check(reader.prepare.digest(linker) == LINKER, "wrong ILLink package")
    out.mkdir(parents=True)
    src, tmp = out / "src", out / "tmp"
    src.mkdir()
    tmp.mkdir()
    env = reader.prepare._environment(dotnet, tmp)
    sources = [HERE / "Probe.cs", reader.HERE / "Reader.csproj", binding,
               ROOT / "engine/reflection/managed/Nova.Declarations.cs",
               ROOT / "tests/refactor/types/Health.cs", ROOT / "tests/refactor/types/Sprite.cs",
               *(reader.prepare.PREVIEW / (n + ".cs") for n in
                 ("SourceStore", "PackReader", "SourceIdentity", "AssetReader", "AssetGraph", "FieldCatalog"))]
    inputs = [*sources, types, Path(__file__), Path(reader.__file__), Path(reader.prepare.__file__),
              Path(reader.ref_delivery.__file__), Path(f.__file__), f.PNG, f.PNG.with_name("star.png")]
    pins = {path: reader.prepare.digest(path) for path in inputs}
    fixtures(out, types)
    for source in sources:
        shutil.copyfile(source, src / source.name)
        reader.check(reader.prepare.digest(src / source.name) == pins[source], "source changed during staging")
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")

    def execute(label, *args):
        with (out / (label + ".log")).open("xb") as log:
            subprocess.run([dotnet, *args], cwd=out, env=env, check=True, timeout=120,
                           stdout=log, stderr=subprocess.STDOUT)

    execute("sdk", "--version")
    execute("build", "build", src / "Reader.csproj", "--disable-build-servers", "-c", "Release", "-m:1",
            "-p:UseSharedCompilation=false", f"-p:RestoreConfigFile={config}")
    app, trimmed = src / "bin/Release/net10.0", out / "linked"
    execute("before", app / "Reader.dll")
    with ZipFile(linker) as package:
        for item in package.namelist():
            if item.startswith("tools/net/") and not item.endswith("/"):
                package.extract(item, out)
    execute("link", out / "tools/net/illink.dll", "-d", app,
            "-d", dotnet.parent / "shared/Microsoft.NETCore.App/10.0.16",
            "--action", "skip", "--trim-mode", "skip", "--action", "link", "Reader",
            "--skip-unresolved", "false", "--warnaserror", "--deterministic",
            "-a", app / "Reader.dll", "entrypoint", "-out", trimmed)
    for file in ("Reader.deps.json", "Reader.runtimeconfig.json"):
        shutil.copyfile(app / file, trimmed / file)
    reader.check((trimmed / "Reader.dll").stat().st_size < (app / "Reader.dll").stat().st_size,
                 "ILLink did not shrink the probe assembly")
    execute("after", trimmed / "Reader.dll")
    reader.check(all(reader.prepare.digest(p) == pin for p, pin in pins.items()), "input changed during test")
    summary = dict(dotnet=(out / "sdk.log").read_text("utf-8").strip(), linker=LINKER,
                   inputs={p.name: pin for p, pin in pins.items()})
    for label, directory in (("before", app), ("after", trimmed)):
        result = (out / (label + ".log")).read_text("utf-8").strip()
        reader.check(result.startswith("PASS "), "missing probe result")
        dll = directory / "Reader.dll"
        summary[label] = dict(result=result, size=dll.stat().st_size, sha256=reader.prepare.digest(dll))
        print(label, result)
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", "utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("out", "types", "dotnet", "linker"):
        parser.add_argument("--" + arg, required=True, type=Path)
    run(**vars(parser.parse_args()))
