"""Instrument only the private reader built from the diagnostic app's own SDK."""
from argparse import ArgumentParser
from pathlib import Path
from runpy import run_path
import json
import os
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE))
try:
    from audit import need, pin, summarize
finally:
    del sys.path[0]

UPDATE = run_path(str(ROOT / "tests/play/flow/driver/update.py"))
READER = "RuntimeSDK/Authoring/ProjectSDK/share/NovaAssets/"
PARTS = "AssetGraph AssetReader FieldCatalog PackReader PreviewLoader SourceIdentity SourceStore".split()
LIBS = ("Nova.Desktop Nova.Language Nova.Scene Game.Factory Game.Types Nova.Ui Nova.Composition "
        "Nova.Effects Nova.SceneAssets SceneClient").split()
SITE = """                var doc = SourceJson.Read(file, files[file]);
                docs.Add(file, doc);
                if (!meta)
                {
                    var reader = new AssetReader(file, catalog);
                    reader.Read(doc);
                    readers.Add(file, reader);
                }"""
BEGIN = "            var (project, roots, types) = Project(files, catalog);"


def instrument(raw):
    text = raw.decode("utf-8").replace("\r\n", "\n")
    need(text.count(SITE) == text.count(BEGIN) == 1, "review reader changes")
    entry = """            var log = (Action<string,string,string>)AppContext.GetData("Nova.Test.Decode")!;
            log("graph", "", "");
"""
    block = """                if (!meta) log("attempt", file, Convert.ToHexStringLower(SHA256.HashData(files[file].Span)));
                try
                {
""" + "\n".join("    " + line for line in SITE.splitlines()) + """
                }
                catch
                {
                    if (!meta) log("failure", file, "");
                    throw;
                }
                if (!meta) log("success", file, "");"""
    return text.replace(BEGIN, entry + BEGIN).replace(SITE, block).encode()


def save(path, raw):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("xb") as stream:
        stream.write(raw)


def checked(path, expected):
    data = path.read_bytes()
    need(pin(data) == expected, "changed " + path.name)
    return data


def transfer(src, dest, expected, live):
    if live:
        save(dest, checked(src, expected))
    return checked(dest, expected)


def stage(folder, game, verified_pin, verified=None, sdk=None):
    live = verified is not None
    row = json.loads(transfer(verified, folder/"verified.json", verified_pin, live))[game]
    root = Path(row["path"])
    diag = json.loads(transfer(root/"diagnostic.json", folder/"diagnostic.json", row["pin"], live))
    data = diag["inputs"]
    UPDATE["verify_inputs"](data)
    need(row["sourceVerified"] and row["officialInventoriesUnchanged"] and data == row["probe"]
         and data["profile"] == "pack" and data["application"] == game.lower()
         and (row["a"], row["b"]) == (diag["original"], diag["update"]), "wrong probe")
    sdk_file = Path(sdk or ".") / "application-sdk.json"
    manifest = json.loads(transfer(sdk_file, folder/"sdk.json", data["sdkPin"], live))
    for part in PARTS:
        name = READER + part + ".cs"
        source = transfer(sdk_file.parent/name, folder/"source"/(part+".cs"), manifest["files"][name], live)
        if part == "AssetGraph":
            patch = instrument(source)
            if live:
                save(folder/"Graph.cs", patch)
            need((folder/"Graph.cs").read_bytes() == patch, "reader mismatch")

    app = root/"app"
    baseline = None
    for version, src in (("A", app/"business"), ("B", root/"candidate")):
        for key, file in UPDATE["FILES"].items():
            transfer(src/file, folder/version/file, data[version][key], live)
        release, pins = UPDATE["_package"](folder/version, data["trustPin"])
        need(data[version] == pins and release["baselineSha256"] == data["baselinePin"]
             and baseline in (None, release["baseline"]), "inconsistent module")
        baseline = release["baseline"]
    files = baseline["files"]
    need(baseline["sdk"] == data["sdkPin"] and baseline["profile"] == "pack"
         and baseline["application"] == game.lower() and files["Nova.Desktop.dll"] == data["hostPin"],
         "different profile or game")
    shared = [name + ".dll" for name in LIBS] + ["application.json", "NovaEffects.dll", "Nova.Desktop.runtimeconfig.json"]
    for name in shared + [k for k in files if k.startswith("delivery/")]:
        need((folder/name).resolve().is_relative_to(folder), "delivery escape")
        transfer(app/name, folder/name, files[name], live)
    cfg = json.loads((folder/"application.json").read_bytes())
    cat = json.loads(checked(folder/"delivery/catalog.json", cfg["contentPin"]))
    assets = list(cat["assets"].values())
    need(cfg["project"] == game.lower() and cfg["profile"] == "pack" and cfg["content"] == "delivery"
         and cfg["buildId"] == cat["buildId"] and sorted(a["type"] for a in assets) == ["Prefab", "Scene"]
         and all(a["pack"] == "startup" for a in assets), "review fixture")
    metadata = ('[assembly: System.Reflection.AssemblyVersion("1.0.0.0")]\n'
                '[assembly: System.Reflection.AssemblyMetadata("Nova.Profile", "pack")]\n'
                f'[assembly: System.Reflection.AssemblyMetadata("Nova.Catalog", "{cat["declarations"]["sha256"]}")]\n')
    if live:
        save(folder/"Reader.cs", metadata.encode())
        save(folder/"Measure.cs", (HERE/"Measure.cs").read_bytes())
    need((folder/"Reader.cs").read_bytes() == metadata.encode()
         and (folder/"Measure.cs").read_bytes() == (HERE/"Measure.cs").read_bytes(), "changed sources")
    return data, [a["document"]["sha256"] for a in assets]


def execute(folder, dotnet):
    tmp = folder/"tmp"
    tmp.mkdir()
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("DOTNET_", "COMPLUS_", "CORECLR_"))}
    env.update(TEMP=str(tmp), TMP=str(tmp), DOTNET_CLI_HOME=str(tmp), DOTNET_PROCESSOR_COUNT="2",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1")
    def call(tag, *args):
        with (folder/(tag+".log")).open("xb") as out, (folder/(tag+".err")).open("xb") as err:
            subprocess.run([dotnet, *args], cwd=folder, env=env, stdout=out, stderr=err, check=True, timeout=60)

    csc = dotnet.parent/"sdk/10.0.405/Roslyn/bincore/csc.dll"
    refs = sorted((dotnet.parent/"packs/Microsoft.NETCore.App.Ref/10.0.16/ref/net10.0").glob("*.dll"))
    need(csc.is_file() and refs, ".NET 10.0.405 and 10.0.16 references required")
    flags = [csc, "-nologo", "-noconfig", "-nostdlib+", "-optimize+", "-nullable:enable", "-warnaserror+",
             "-deterministic+", "-define:NOVA_PACK_ONLY"] + ["-r:" + str(file) for file in refs]
    call("reader", *flags, "-target:library", "-out:Nova.Assets.dll", "-r:Game.Types.dll",
         "Reader.cs", "Graph.cs", *["source/"+n+".cs" for n in PARTS if n != "AssetGraph"])
    call("driver", *flags, "-target:exe", "-out:Measure.dll", "Measure.cs",
         *["-r:"+name+".dll" for name in LIBS + ["Nova.Assets"]])
    for version in ("A", "B"):
        save_root = folder/("save-"+version)
        save_root.mkdir()
        call(version, "exec", "--runtimeconfig", "Nova.Desktop.runtimeconfig.json", "Measure.dll",
             version+"/Game.Business.dll", save_root)
    return dict(dotnet=pin(dotnet.read_bytes()), compiler=pin(csc.read_bytes()))


def report(folder, game, verified_pin, compiler):
    data, hashes = stage(folder, game, verified_pin)
    reader = pin((folder/"Nova.Assets.dll").read_bytes())
    cases = {}
    for version in ("A", "B"):
        raw = json.loads((folder/(version+".log")).read_bytes())
        need(raw["error"] is None and raw["project"] == game.lower() and raw["module"] == data[version]["modulePin"]
             and raw["reader"] == reader and raw["frequency"] > 0 and raw["pid"] > 0, "unexpected execution")
        cases[version] = summarize(raw["events"], raw["project"], hashes)
    files = {}
    for path in sorted(folder.rglob("*")):
        need(path.resolve() == path, "redirected evidence")
        if path.is_file() and path != folder/"report.json":
            files[path.relative_to(folder).as_posix()] = pin(path.read_bytes())
    tools = {name: pin((HERE/name).read_bytes()) for name in ("Measure.cs", "audit.py", "run.py")}
    return dict(scope="controlled CPU diagnostic pack", game=game, verified=verified_pin, compiler=compiler,
                tools=tools, files=files, cases=cases)


def main():
    parser = ArgumentParser(allow_abbrev=False)
    parser.add_argument("out", type=Path)
    parser.add_argument("--game", choices=["Starfall", "Starport"])
    parser.add_argument("--verified", type=Path)
    parser.add_argument("--pin")
    parser.add_argument("--sdk", type=Path)
    parser.add_argument("--dotnet", type=Path)
    parser.add_argument("--check")
    args = parser.parse_args()
    folder = args.out.resolve()
    dest = folder/"report.json"
    if args.check:
        saved = json.loads(checked(dest, args.check))
        proof = report(folder, saved["game"], saved["verified"], saved["compiler"])
        need(proof == saved, "changed diagnostic evidence")
    else:
        need(all([args.game, args.verified, args.pin, args.sdk, args.dotnet]), "missing build inputs")
        record = json.loads(checked(args.verified, args.pin))[args.game]
        need(not folder.exists() and not any(folder.is_relative_to(p.resolve()) for p in
             (ROOT, args.verified.parent, Path(record["path"]), args.sdk, args.dotnet.parent)), "new external directory required")
        folder.mkdir(parents=True)
        stage(folder, args.game, args.pin, args.verified, args.sdk)
        compiler = execute(folder, args.dotnet.resolve(strict=True))
        proof = report(folder, args.game, args.pin, compiler)
        save(dest, json.dumps(proof, sort_keys=True, indent=2).encode())
    print(json.dumps(dict(pin=pin(dest.read_bytes()), game=proof["game"], cases=proof["cases"])))


if __name__ == "__main__":
    main()
