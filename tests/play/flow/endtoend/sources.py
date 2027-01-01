"""Export one complete game, then build against the unpacked source in an empty directory."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "sdk/packaging/application/kit"))
from verify import compare, destination, digest, inventory, location, require, verify


def describe(kit, project):
    raw = subprocess.check_output([sys.executable, "-I", "-B", "-S", "-X", "utf8",
                                   kit / "source/project_source.py", "--project", project])
    return json.loads(raw)


def snapshot(kit, project):
    files = inventory(project)
    description = describe(kit, project)
    require(description["name"] == project.name and description["business"] == "A", "wrong game or version")
    inputs = description["files"]
    extra = {"README.md", "Application/README.md"}
    if project.name == "Starfall":
        extra.add("Assets/StarArt.cs")
    require(files.keys() - inputs.keys() == extra, "unlisted input or missing project attachment")
    compare({key: value for key, value in files.items() if key not in extra}, inputs, "business inputs")
    return description, files


def export(sdk, sdk_pin, project, out):
    kit, root = location(sdk), location(project)
    out = destination(out, kit, root, ROOT)
    verify(kit, sdk_pin)
    description, files = snapshot(kit, root)
    out.mkdir(parents=True)
    archive = out / f"{root.name}-source.zip"
    copy = out / "project" / root.name
    names = [root.name + "/" + key for key in sorted(files)]
    with ZipFile(archive, "x") as bundle:
        for key, name in zip(sorted(files), names, strict=True):
            entry = ZipInfo(name)
            entry.create_system = 0
            bundle.writestr(entry, (root / key).read_bytes(), compress_type=ZIP_DEFLATED, compresslevel=9)
    with ZipFile(archive) as bundle:
        require(bundle.namelist() == names, "wrong source tree")
        bundle.extractall(copy.parent)
    compare(inventory(root), files, "original")
    duplicate, unpacked = snapshot(kit, copy)
    compare(unpacked, files, "unpacked")
    require(duplicate == description, "project changed after relocation")
    verify(kit, sdk_pin)
    result = dict(name=root.name, business="A", sdkPin=sdk_pin, sourcePin=description["pin"],
                  archive=archive.name, archivePin=digest(archive), files=files)
    with (out / "source.json").open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(result, stream, indent=2, sort_keys=True)
        stream.write("\n")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--sdk-pin", required=True)
    parser.add_argument("--project", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    result = export(args.sdk, args.sdk_pin, args.project, args.out)
    result["files"] = len(result["files"])
    print(json.dumps(result, sort_keys=True))
