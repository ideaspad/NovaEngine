"""PLRACE. Cross-check actual scene readers in four content deliveries, without a GPU."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
from runpy import run_path
import shutil
import subprocess
from xml.etree import ElementTree as xml
import zipfile

ROOT = Path(__file__).resolve().parents[4]
GAMES = {"Starfall": "starfall:hangar", "Starport": "starport:port"}
PROFILES = ("preview", "pack")
SCENE = "SceneClient.dll"


def need(value, reason):
    if not value:
        raise ValueError(reason)


def pin(path):
    return sha256(path.read_bytes()).hexdigest()


def data(path):
    return json.loads(path.read_bytes())


def tree(path):
    return {p.relative_to(path).as_posix(): pin(p) for p in sorted(path.rglob("*")) if p.is_file()}


def separate_reader(root, metadata, required=False):
    """Older exports used their session CLI for both profiles. Never guess from a failed launch."""
    session = root / "session"
    need(pin(session / "session.json") == metadata["sessionPin"], "changed session")
    live = data(session / "session.json")
    need(all(live[k] == metadata[k] for k in ("profile", "namespace", "digest")), "wrong scene session")
    files = live["files"]["client"]
    need(tree(session / "client") == files, "changed session client")
    client = metadata["client"]
    need(all(client[name] == value for name, value in files.items() if name.endswith(".dll") and name != SCENE),
         "changed scene dependencies")
    separate = client[SCENE] != files[SCENE]
    if metadata["profile"] == "pack":
        need(separate or not required, "player still contains the authoring CLI")
    else:
        need(not separate, "preview must preserve the authoring client")
    return separate


def library_probe(work, base, dotnet):
    """Compile the existing authoring entry as a test-only consumer of the delivered library."""
    compiler = run_path(str(ROOT / "tools/binding_generator/project_build.py"))
    source = ROOT / "sdk/packaging/authoring/SceneClient"
    template = xml.parse(source / "SceneClient.csproj")
    project = template.getroot()
    sources = project.find("ItemGroup/Compile")
    libraries = project.find("ItemGroup/Reference")
    need(sources is not None and libraries is not None and sources.get("Include") == "ProjectScene.cs;Program.cs"
         and project.findtext("PropertyGroup/OutputType") == "Exe"
         and set(libraries.get("Include").split(";")) == set(compiler["LIBS"]), "unexpected probe template")
    sources.set("Include", "Program.cs;Check.cs")
    libraries.set("Include", libraries.get("Include") + ";SceneClient")
    options = xml.Element("PropertyGroup")
    xml.SubElement(options, "TypeBin").text = "refs"
    xml.SubElement(options, "Profile").text = "pack"
    project.insert(0, options)
    refs = work / "refs"
    refs.mkdir(parents=True)
    for name in (*compiler["LIBS"], "SceneClient"):
        shutil.copyfile(base / (name + ".dll"), refs / (name + ".dll"))
    driver = work / "CheckScene.csproj"
    template.write(driver, encoding="utf-8")
    shutil.copyfile(source / "Program.cs", work / "Program.cs")
    (work / "Check.cs").write_text("""
internal static class Check
{
    [System.Runtime.CompilerServices.ModuleInitializer]
    internal static void Verify()
    {
        var reader = typeof(Nova.Authoring.ProjectScene).Assembly;
        if (reader.EntryPoint != null || reader.GetType("Nova.Authoring.Program") != null)
            throw new System.IO.InvalidDataException("player contains a command entry");
    }
}
""", encoding="utf-8")
    (work / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    compiler["_version"](work, dotnet, target=True)
    compiler["_compile"](work, dotnet, driver, "probe_build_failed")
    output = work / "bin/Release/net10.0"
    need(pin(output / SCENE) == pin(base / SCENE), "wrong probe dependency")
    for suffix in (".dll", ".deps.json", ".runtimeconfig.json"):
        name = "CheckScene" + suffix
        shutil.copyfile(output / name, base / name)
    return base / "CheckScene.dll"


def verify(root, source, game, profile):
    metadata = data(root / "content.json")
    need(metadata["profile"] == profile and metadata["namespace"] == game.lower()
         and metadata["startup"] == GAMES[game], "profile or project changed")
    app, client = root / "app", root / "client"
    need(tree(app) == metadata["files"] and tree(client) == metadata["client"], "changed payload")
    need(len(metadata["client"]) == 10 and metadata["factoryPin"] == pin(client / "Game.Factory.dll"),
         "incomplete dependency list")
    tags = data(source / "nova.project.json")["textures"]
    need(tags["firstGuid"] == metadata["firstGuid"], "texture identity")
    art = app / "art"
    if profile == "preview":
        need(metadata["contentPin"] is None and metadata["buildId"] is None
             and metadata["content"] == "project" and not (app / "delivery").exists(), "source only")
        need(metadata["slots"] == [key + ".png" for key in tags["slots"]]
             and tree(art) == tree(source / "Assets/p"), "source texture set")
        need(pin(app / "authoring.json") == metadata["sessionPin"] == pin(root / "session/session.json")
             and pin(app / "project/types.json") == metadata["digest"], "project types")
    else:
        need(metadata["slots"] is None and metadata["buildId"] == metadata["factoryPin"]
             and metadata["contentPin"] == pin(app / "delivery/catalog.json"), "wrong scene pins")
        need(set(p.name for p in app.iterdir()) == {"art", "delivery"}
             and all(p.suffix in (".pack", ".json") for p in app.rglob("*") if p.is_file()), "packaged source")
        package = data(art / "delivery.json")
        need(package["profile"] == "shipping" and pin(art / "delivery.json") == metadata["artPin"]
             and package["compatibility"] == metadata["compatibility"], "direct delivery")
        catalog = data(art / "catalog.json")
        for index, name in enumerate(tags["slots"]):
            key = catalog["assets"][f"{int(tags['firstGuid'], 16) + index:016x}"]["key"]
            need(key == game.lower() + ":art/" + name, "wrong texture order")
    return metadata


def check_values(reply, game, changed):
    expected = [40, 40, 80 if changed else 40] if game == "Starfall" else [378, 378, 420 if changed else 378]
    field = "Speed" if game == "Starfall" else "Width"
    rows = sorted((i for i in reply["items"] if i["member"] == field), key=lambda i: i["placement"])
    need([row["placement"] for row in rows] == [["16"], ["17"], ["18"]]
         and [row["resolved"] for row in rows] == expected, "wrong placement or value")
    if game == "Starfall":
        need([i["dx"] for i in rows] == [value // 2 for value in expected], "wrong flight result")
    return expected


def edit(path, game):
    document = data(path)
    placed = next(i for i in document["children"] if i["localId"] == "18")
    if game == "Starfall":
        placed["overrides"] = [dict(placements=[], node="9", component="11", field="speed", value=80)]
    else:
        next(i for i in placed["overrides"] if i["field"] == "width")["value"] = 420
    path.write_text(json.dumps(document, ensure_ascii=False), encoding="utf-8")


def launch(args, matrix, game, profile, record):
    label = f"{game}-{profile}"
    root, out = matrix[label], args.out / label
    base = out / "游戏 副本"
    shutil.copytree(root / "app", base)
    shutil.copytree(root / "client", base, dirs_exist_ok=True)
    separate = separate_reader(root, record, args.require_player_library)
    if separate:
        entry = library_probe(out / "probe", base, args.dotnet)
    else:
        for name in ("SceneClient.deps.json", "SceneClient.runtimeconfig.json"):
            shutil.copyfile(root / "session/client" / name, base / name)
        entry = base / SCENE
    command = [args.dotnet, entry, "--key", GAMES[game]]
    if profile == "preview":
        command += ["--project", base / "project"]
    else:
        command += ["--delivery", base / "delivery", "--pin", record["contentPin"], "--build-id", record["buildId"]]
    results = []
    original = tree(base)

    def trial(name, error=None, changed=False):
        test = subprocess.run(command, capture_output=True, cwd=out, timeout=60)
        log = out / (name + ".json")
        log.write_bytes(test.stdout)
        reply = data(log)
        need(test.returncode == (2 if error else 0) and reply.get("ok") is (error is None)
             and reply.get("code") == error, f"{label}/{name}: {reply}")
        if not error:
            need(reply["catalog"] == record["digest"] and reply["key"] == GAMES[game]
                 and reply["profile"] == profile, "wrong reader")
            check_values(reply, game, changed)
            if separate and name == "original":
                need(reply == data(root / "read.json"), "library differs from the session read")
        results.append(dict(name=name, pin=pin(log), exit=test.returncode, error=error))

    trial("original")
    other = matrix[f"{game}-{'preview' if profile == 'pack' else 'pack'}"]
    foreign = matrix[f"{next(g for g in GAMES if g != game)}-{profile}"]
    for wrong, dll, code in ((other, "Nova.Assets.dll", "reader_profile_mismatch"),
                             (other, "Nova.SceneAssets.dll", "adapter_profile_mismatch"),
                             (foreign, "Nova.SceneAssets.dll", "adapter_digest_mismatch")):
        original_dll = root / "client" / dll
        shutil.copyfile(wrong / "client" / dll, base / dll)
        trial(code, code)
        shutil.copyfile(original_dll, base / dll)
        trial(code + "-recovered")
    if profile == "preview":
        scene = base / "project/Assets" / (GAMES[game].split(":")[1] + ".json")
        edit(scene, game)
        trial("edit", changed=True)
        shutil.copyfile(root / "app" / scene.relative_to(base), scene)
        trial("restored")
    need(tree(base) == original, "recovery left changed inputs")
    proof = dict(contentPin=pin(root / "content.json"), trials=results)
    if separate:
        proof["player"] = dict(library=pin(base / SCENE), session=pin(root / "session/client" / SCENE),
                               probe=pin(entry), read=pin(root / "read.json"))
    return proof


def released(paths, pins):
    """Tie the reader bytes to a separately pinned build, the installed files and the ZIP."""
    need(pins and len(pins) == len(paths), "one independent build pin required per path")
    matrix, bindings = {}, {}
    sdk = set()
    sources = {}
    for path, token in zip(paths, pins, strict=True):
        need(pin(path / "build.json") == token, f"unexpected build: {path}")
        receipt = data(path / "build.json")
        game, profile = receipt["name"], receipt["profile"]
        label = game + "-" + profile
        need(game in GAMES and profile in PROFILES and label not in matrix
             and receipt["schema"] == "nova.application.build.v1" and receipt["business"] == "A",
             "missing or duplicated A")
        sdk.add(receipt["sdkPin"])
        need(sources.setdefault(game, receipt["sourceRevision"]) == receipt["sourceRevision"],
             "different source revisions")
        content = path / "work/content"
        need(pin(content / "content.json") == receipt["contentPin"], "unbound content")
        payload = data(content / "content.json")
        need(pin(content / "session/session.json") == payload["sessionPin"] == receipt["sessionPin"]
             and payload["presentationPin"] == receipt["presentationPin"]
             and payload["runtimePin"] == receipt["runtimePin"] and payload["windowsPin"] == receipt["windowsPin"],
             "mismatched build or session")
        references = data(content / "session/session.json")["files"]["client"]
        need(tree(content / "session/client") == references, "unbound scene runner")
        archive = path / f"{label}-win-x64.zip"
        need(archive.name == receipt["archive"]["file"] and pin(archive) == receipt["archive"]["pin"],
             "unbound archive")
        need(tree(path / "app") == receipt["files"], "changed application")
        files = payload["client"] | payload["files"]
        with zipfile.ZipFile(archive) as package:
            need(package.namelist() == sorted(game + "/" + name for name in receipt["files"]), "archive entries")
            for name, expected in files.items():
                need(receipt["files"][name] == expected == sha256(package.read(game + "/" + name)).hexdigest(),
                     f"{label}/{name} differs from deployed content")
        bindings[label] = dict(sdk=receipt["sdkPin"], source=receipt["sourceRevision"], build=token,
                               archive=receipt["archive"]["pin"], checkedFiles=len(files))
        matrix[label] = content
    need(len(sdk) == 1 and len(matrix) == 4, "four applications from one SDK required")
    return matrix, bindings


def prove(args):
    inputs = [args.matrix] if args.matrix else args.builds
    need(not args.out.exists() and not any(args.out.is_relative_to(p) for p in [ROOT, *inputs]),
         "choose a fresh external output outside the matrix")
    if args.matrix:
        need(not args.pins, "--pins requires --builds")
        matrix = {name: args.matrix / name for name in (g + "-" + p for g in GAMES for p in PROFILES)}
        bindings = {}
    else:
        matrix, bindings = released(args.builds, args.pins)
    args.out.mkdir(parents=True)
    report = {}
    for game in GAMES:
        seen = []
        for profile in PROFILES:
            name = f"{game}-{profile}"
            item = verify(matrix[name], args.games / game, game, profile)
            seen.append(item)
            report[name] = launch(args, matrix, game, profile, item)
            if bindings:
                report[name]["binding"] = bindings[name]
        for key in ("sourcePin", "runtimePin", "windowsPin", "factoryPin", "digest"):
            need(seen[0][key] == seen[1][key], "split input: " + key)
    path = args.out / "report.json"
    path.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return dict(ok=True, games=len(GAMES), trials=sum(len(r["trials"]) for r in report.values()), pin=pin(path))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for arg in ("dotnet", "out"):
        parser.add_argument("--" + arg, type=lambda x: Path(x).resolve(), required=True)
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--matrix", type=lambda x: Path(x).resolve())
    inputs.add_argument("--builds", type=lambda x: Path(x).resolve(), nargs=4)
    parser.add_argument("--pins", nargs=4)
    parser.add_argument("--require-player-library", action="store_true",
                        help="reject historical player packages containing the authoring entry")
    parser.add_argument("--games", type=Path, default=ROOT / "games")
    print(json.dumps(prove(parser.parse_args())))
