"""Assemble the relocatable read-only source / presentation example from a matched S3 batch."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import struct
import sys
import zipfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from build import PLAY, ROOT, digest, inventory, require, save, session
from bundle import archive, LABELS, NOTICES, SIZES
from capture import disjoint, pinned
from variants import EXPECTED

sys.path.insert(0, str(PLAY / "session/preview"))
from drive import masks, textures

# Keep the acceptance driver separate from the SDK and the project. Its imports are
# listed explicitly so a new tool cannot silently become part of a received archive.
DRIVER = (
    "tests/play/acceptance/desktop.py", "tests/play/edit/desktop/capture.py",
    "tests/play/edit/desktop/prepare.py", "tests/play/edit/portplay/run.py",
    "tests/play/view/starport/stage.py", "tests/play/view/desktop/build.py",
    "tests/play/view/desktop/window.py", "tools/binding_generator/project_build.py",
    "tools/binding_generator/type_catalog.py",
    *("tools/asset_baker/nova_baker/" + name + ".py" for name in (
        "__init__", "asset_identity", "atlas", "ref_delivery", "registry", "source_index",
        "source_json", "structured_asset", "structured_graph")),
)
DOTNET = "64a0b49be5cce1c90c1d980fc195eb851be503fc6c66a314df5ccfd06308b0cd"


def installed(archive_path, pin, prefix, dest):
    require(digest(archive_path) == pin, "unexpected ZIP " + prefix)
    with zipfile.ZipFile(archive_path) as source:
        entries = source.namelist()
        require(entries and len(set(k.casefold() for k in entries)) == len(entries), "ambiguous archive")
        for info in source.infolist():
            key = info.filename
            require(key == info.orig_filename and key.startswith(prefix + "/") and not set(key.split("/")) & {"", ".", ".."}
                    and "\\" not in key and ":" not in key, "expected files under " + prefix)
            file = dest / key
            file.parent.mkdir(parents=True, exist_ok=True)
            data = source.read(key)
            with file.open("xb") as target:
                target.write(data)
            require(digest(file) == sha256(data).hexdigest(), "wrong copy")
    require(digest(archive_path) == pin, "ZIP changed during install")


def copy_checked(source, dest, files):
    require(inventory(source) == files, "changed " + str(source))
    shutil.copytree(source, dest)
    require(inventory(dest) == files, "copy failed")


def same_textures(folder, first, game):
    """The offline CPU hit mask and the textures consumed by this display must correspond exactly."""
    assets = json.loads((folder / "catalog.json").read_bytes())["assets"]
    for index, image in textures(game).items():
        entry = assets[f"{first+index:016x}"]
        width, height = struct.unpack_from("<HH", image, 4)
        require((width, height) == (entry["width"], entry["height"]) and
                entry["pack"] in ("startup", "onDemand") and len(image) == 8 + width * height * 4,
                "texture layout changed")
        with (folder / (entry["pack"] + ".pack")).open("rb") as file:
            file.seek(entry["offset"])
            payload = file.read(entry["size"])
        require(sha256(payload).hexdigest() == entry["sha256"] and payload.endswith(image[8:]),
                f"{game} selection coverage disagrees with texture {index}")
    return masks(game)


def collect(args, root, build, variants, game, pin):
    kit = args.out / "inputs/candidate3"
    preview = kit / ("preview-" + game)
    tag, libraries = session(kit, game, "preview", build["runtimePin"])
    model = build["games"][game]
    job = model["jobs"]["preview/Select"]
    require(job["sessionPin"] == tag["pin"] and job["buildPin"] == tag["buildPin"] and
            job["game"] == game and all(job["files"][k] == v for k, v in libraries.items()), "wrong preview")
    receipt = pinned(args.variants / "receipts" / game / "changes.json", pin)
    scene = "Assets/" + EXPECTED[game][0].split(":")[1] + ".json"
    diff = sorted(k for k in receipt["before"] if receipt["before"][k] != receipt["after"].get(k))
    require(inventory(preview / "project") == receipt["before"] and
            receipt["before"].keys() == receipt["after"].keys() and
            diff == receipt["changed"] == [scene, "assets.ids.json"], "unexpected project diff")
    variant = variants["games"][game]
    trial = pinned(args.trials / game / "trial.json", args.records[game]["manifest"])
    require(trial["buildPin"] == args.build_pin and variant["edited"] == trial["sessionPin"] and
            variant["content"] == trial["files"]["delivery/catalog.json"] and
            sorted(tuple(v) for v in variant["values"]) == sorted(EXPECTED[game][1]), "different export")
    copy_checked(preview, root / "candidate3" / preview.name, inventory(preview))
    copy_checked(args.work / game / "project", root / "Examples" / game / "project", receipt["after"])
    for subdir, files in (("preview/Select", job["files"]), ("art", model["art"])):
        copy_checked(args.build / game / subdir, root / "host" / game / subdir, files)
    planes = same_textures(root / "host" / game / "art", model["config"]["firstGuid"], game)
    save(root / "host" / game / "masks.json", planes)
    return dict(config=model["config"], art=model["art"], jobs={"preview/Select": job}, canvas=SIZES[game],
                changed=diff, changesPin=pin, delivery=variant["content"], trial=args.records[game]["archive"]["pin"])


def make(args):
    disjoint(ROOT, args.matrix, args.agent, args.build, args.variants, args.work, args.trials, args.out, args.dotnet)
    args.out.mkdir(parents=True, exist_ok=False)
    root = args.out / "Nova-S3-Inspect"
    build = pinned(args.build / "build.json", args.build_pin)
    variants = pinned(args.variants / "variants.json", args.variants_pin)
    args.records = pinned(args.trials / "trials.json", args.trials_pin)
    require(variants["buildPin"] == args.build_pin and variants["runtimePin"] == build["runtimePin"], "wrong batch")
    # Keep build-machine receipts, auxiliary export sessions and rejections outside the example.
    installed(args.matrix, args.matrix_pin, "candidate3", args.out / "inputs")
    sdk = args.out / "inputs/candidate3/RuntimeSDK"
    sdk_manifest = pinned(sdk / "runtime-sdk.json", build["runtimePin"])
    copy_checked(sdk, root / "candidate3/RuntimeSDK", dict(sdk_manifest["files"],
                                                         **{"runtime-sdk.json": build["runtimePin"]}))
    installed(args.agent, args.agent_pin, "NovaAgent", root)
    author = digest(root / "candidate3/RuntimeSDK/Authoring/authoring.json")
    agent = root / "NovaAgent/agent-sdk.json"
    require(json.loads(agent.read_bytes())["authoringPin"] == author and
            digest(root / "candidate3/RuntimeSDK/runtime-sdk.json") == build["runtimePin"], "different SDKs")
    games = {game: collect(args, root, build, variants, game, pin)
             for game, pin in zip(LABELS, args.changes_pins, strict=True)}
    source = args.trials / "Starfall"
    record = pinned(source / "trial.json", args.records["Starfall"]["manifest"])
    runtime = {k[8:]: v for k, v in record["files"].items() if k.startswith("runtime/")}
    require(digest(args.dotnet) == DOTNET and "shared/Microsoft.NETCore.App/10.0.16/coreclr.dll" in runtime,
            "wrong .NET version")
    copy_checked(source / "runtime", root / "runtime", runtime)
    copy_checked(source / "licenses", root / "licenses", NOTICES)
    shutil.copyfile(args.dotnet, root / "runtime/dotnet.exe")
    require(digest(root / "runtime/dotnet.exe") == DOTNET, "private host changed")
    for item in DRIVER:
        target = root / "driver" / item
        target.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(ROOT / item, target)
    shutil.copyfile(HERE / "inspect_scene.py", root / "inspect_scene.py")
    shutil.copyfile(HERE / "EXAMPLE.md", root / "README.md")
    shutil.copyfile(PLAY / "view/reports/scene_card.py", root / "scene_card.py")
    manifest = dict(games=games, buildPin=args.build_pin, runtimePin=build["runtimePin"], authoringPin=author,
                    agentPin=digest(agent), matrixZip=args.matrix_pin, agentZip=args.agent_pin,
                    variantsPin=args.variants_pin, trialsPin=args.trials_pin, files=inventory(root))
    save(root / "sample.json", manifest)
    info = archive(root, args.out / (root.name + ".zip"), root.name)
    return dict(archive=info, manifest=digest(root / "sample.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("matrix", "agent", "build", "variants", "trials", "work", "dotnet", "out"):
        parser.add_argument("--" + name, type=lambda s: Path(s).resolve(), required=True)
        if name not in ("work", "out", "dotnet"):
            parser.add_argument("--" + name + "-pin", required=True)
    parser.add_argument("--changes-pins", nargs=2, required=True, metavar=("STARFALL", "STARPORT"))
    print(json.dumps(make(parser.parse_args())))
