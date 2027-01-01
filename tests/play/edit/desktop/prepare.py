"""Build two independent Win32 test consumers from pinned installations. No windows are opened."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
CLIENT = ROOT / "sdk/packaging/authoring/SceneClient/ProjectScene.cs"
sys.path.insert(0, str(HERE.parent / "portplay"))
from run import stage as stage_port
from project_build import _environment, _version
PYTHON = (sys.executable, "-I", "-B", "-S", "-X", "utf8")
ORIGINALS = {
    "Starfall": "c89203194ff69129dd951f0f87af1715916d99ea6ecb02fdcbc93d7fb7b59df1",
    "Starport": "b0a6baed0edd934b67264624b2aa0fb6172d271d032a0a54ed9552d3e7e2782c",
}


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def save(path, obj):
    with path.open("x", encoding="utf-8", newline="\n") as file:
        json.dump(obj, file, sort_keys=True, ensure_ascii=False, allow_nan=False, indent=2)
        file.write("\n")


def inventory(path):
    return {p.relative_to(path).as_posix(): digest(p) for p in sorted(path.rglob("*")) if p.is_file()}


def collect_art(source, dest, game):
    receipt = source / "receipt.json"
    require(digest(receipt) == ORIGINALS[game], f"wrong original {game}")
    pins = json.loads(receipt.read_bytes())["files"]
    art = {name[2:]: pin for name, pin in pins.items() if name.startswith("p/")}
    require(art and inventory(source / "app/p") == art, "original texture set")
    shutil.copytree(source / "app/p", dest)
    require(art == inventory(dest), "art changed during copy")
    data = json.loads((dest / "delivery.json").read_bytes())
    manifest = json.loads((ROOT / "games" / game / "nova.project.json").read_bytes())
    textures = manifest["textures"]
    first = int(textures["firstGuid"], 16)
    entries = json.loads((dest / "catalog.json").read_bytes())["assets"]
    for index, slot in enumerate(textures["slots"]):
        expected = manifest["namespace"] + ":art/" + slot
        require(entries[f"{first+index:016x}"]["key"] == expected, expected)
    return dict(artPin=art["delivery.json"], compatibility=data["compatibility"], firstGuid=first)


def compile_view(work, args, info, typed, client):
    src = work / "src"
    src.mkdir()
    game, profile = args.game, info["profile"]
    group = HERE / ("flight" if game == "Starfall" else "port")
    files = [HERE / "Program.cs", HERE / "Live.csproj", client, *sorted(group.glob("*.cs")),
             *sorted((HERE / "host").glob("*.cs"))]
    if game == "Starport":
        stage_port(work / "staged")
        files.extend(work / "staged" / name for name in ("Game.cs", "Buttons.cs"))
    for f in files:
        shutil.copyfile(f, src / f.name)
    exe = args.dotnet.resolve(strict=True)
    _version(work, exe, target=True)
    config = work / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    target = args.out / profile
    cmd = [exe, "build", src / "Live.csproj", "-c", "Release", "--output", target, "-m:1",
           "--configfile", config, "--disable-build-servers", "-p:UseSharedCompilation=false",
           "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
           "-p:ImportDirectoryPackagesProps=false", "-p:DebugSymbols=false", "-p:DebugType=none",
           "-p:TypeBin=" + str(typed / "bin"), "-p:Game=" + game, "-p:Profile=" + profile]
    inputs = inventory(src)
    with (args.out / (profile + ".log")).open("xb") as log:
        subprocess.run(cmd, cwd=work, env=_environment(work, exe), stdout=log, stderr=subprocess.STDOUT,
                       check=True, timeout=240)
    shutil.copyfile(args.native, target / "LiveDirect.dll")
    require(digest(target / "LiveDirect.dll") == args.native_pin, "wrong native library")
    for filename, pin in inventory(typed / "bin").items():
        require(digest(target / filename) == pin, "wrong library " + filename)
    return dict(assemblyPin=info["pin"], digest=info["digest"], sources=inputs, files=inventory(target))


def build(args):
    require(not args.out.exists() and not args.out.is_relative_to(ROOT), "use a new external output")
    require(digest(args.builds / "results.json") == args.builds_pin, "unexpected build receipt list")
    metadata = json.loads((args.builds / "results.json").read_bytes())
    require(digest(args.native) == args.native_pin, "verify the native build first")
    client = args.scene_client or CLIENT
    require(digest(client) == digest(CLIENT), "wrong scene adapter")
    tool = args.sdk / "tools/binding_generator/project_types.py"
    args.out.mkdir(parents=True)
    art = collect_art(args.original, args.out / "art", args.game)
    result = dict(game=args.game, sdkPin=args.sdk_pin, original=ORIGINALS[args.game], config=art,
                  native=args.native_pin, art=inventory(args.out / "art"))
    for profile in ("preview", "pack"):
        name = profile + "-" + args.game
        info = metadata[name]
        typed = args.builds / name
        require(info["sdkPin"] == args.sdk_pin and digest(args.sdk / "project-sdk.json") == args.sdk_pin,
                "unexpected project SDK")
        def check():
            actual = json.loads(subprocess.check_output([*PYTHON, tool, "--verify", typed, "--pin", info["pin"]]))
            for field in ("pin", "profile", "sdkPin", "digest", "namespace"):
                require(actual[field] == info[field], "invalid " + field)
            require(actual["profile"] == profile and actual["namespace"] == args.game.lower(), "wrong artifact")
        check()
        with tempfile.TemporaryDirectory(dir=args.out) as tmp:
            result[profile] = compile_view(Path(tmp), args, info, typed, client)
        check()
    require(result["preview"]["sources"] == result["pack"]["sources"], "mixed sources")
    save(args.out / "build.json", result)
    return {"ok": True, "pin": digest(args.out / "build.json"), "game": args.game}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("original", "native", "builds", "sdk", "dotnet", "out"):
        parser.add_argument("--" + name, required=True, type=lambda raw: Path(raw).absolute())
    for name in ("native-pin", "builds-pin", "sdk-pin"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--game", choices=ORIGINALS, required=True)
    parser.add_argument("--scene-client", type=Path)
    print(json.dumps(build(parser.parse_args())))
