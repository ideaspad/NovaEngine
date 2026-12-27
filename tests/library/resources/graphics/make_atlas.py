"""Build the 7x5 straight-alpha atlas A/B pair with a relocated 09 content SDK.

Pass --sdk <SDK zip> --out <new directory outside the repository>. As in
../make_inputs.py, argv.json holds six strings per case relative to out/.
Only the detached runtime files under out/ belong in the graphics consumer.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import sys
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import make_inputs as fixture
sys.path.pop(0)


WIDTH = 7
HEIGHT = 5
SLICES = (("7", [1, 1, 3, 2]), ("9007199254740993", [0, 4, 1, 1]),
          ("0", [4, 1, 2, 3]), ("18446744073709551615", [6, 4, 1, 1]))


def pixels(name):
    # Distinct border texels expose an incorrect origin, stride or coordinate clamp.
    rows = [[(19 + 25*x + 3*y, 11 + 7*x + 31*y, 251 - 19*x - 17*y, 255)
             for x in range(WIDTH)] for y in range(HEIGHT)]
    # Slice 7 is 3x2. Slice 0 is 2x3. Retain RGB even at alpha zero.
    rows[1][1:6] = [(243, 41, 13, 255), (27, 83, 149, 128), (145, 221, 33, 64),
                    (71, 133, 97, 255), (251, 47, 203, 32)]
    rows[2][1:6] = [(35, 17, 223, 1), (127, 3, 79, 0), (41, 191, 173, 254),
                    (161, 55, 213, 192), (47, 213, 109, 255)]
    rows[3][4:6] = [(169, 81, 9, 127), (19, 207, 197, 0)]
    if name == "atlasB":
        rows[1][1] = (13, 233, 101, 255)
        rows[2][5] = (215, 93, 47, 255)
    fixture.require(len({p for row in rows for p in row}) == WIDTH * HEIGHT, "ambiguous atlas")
    return bytes(channel for row in rows for pixel in row for channel in pixel)


def png(rgba):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 6, 0, 0, 0)
    stride = WIDTH * 4
    raw = b"".join(b"\0" + rgba[y*stride:(y+1)*stride] for y in range(HEIGHT))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def prepare(project):
    meta = project / "art/blade.png.meta"
    history = project / "assets.ids.json"
    preview = project / "prefabs/preview.json"
    description = fixture.read(meta)
    description["import"]["slices"] = [
        dict(localId=local, name="cell" + local, rect=rect) for local, rect in SLICES]
    ids = fixture.read(history)
    ids["events"].extend(dict(addLocal=fixture.BLADE, localId=local)
                         for local, _ in SLICES if local != "7")
    prefab = fixture.read(preview)
    prefab["nodes"][0]["image"]["localId"] = "0"
    for path, data in ((meta, description), (history, ids), (preview, prefab)):
        path.write_bytes((json.dumps(data, sort_keys=True, indent=2) + "\n").encode("utf-8"))


def check_texture(folder, name):
    catalog = fixture.read(folder / "catalog.json")
    asset = catalog["assets"][fixture.BLADE]
    fixture.require((asset["pack"], asset["width"], asset["height"]) == ("startup", WIDTH, HEIGHT)
                    and {s["localId"]: s["rect"] for s in asset["slices"]} == dict(SLICES),
                    f"unexpected atlas metadata for {name}")
    refs = [(edge["source"], edge["target"], edge["field"], edge["localId"])
            for edge in catalog["graph"]["edges"]]
    fixture.require(sorted(refs) == [(fixture.MAIN, fixture.BLADE, "nodes[0].image", "7"),
                                     (fixture.PREVIEW, fixture.BLADE, "nodes[0].image", "0")],
                    f"wrong prefab bindings for {name}")
    data = (folder / "startup.pack").read_bytes()
    start = asset["offset"]
    block = data[start:start+asset["size"]]
    # NBL1 header, texture dimensions, numeric slice table, then full-width RGBA8.
    rgba = pixels(name)
    table = struct.pack("<4I", WIDTH, HEIGHT, len(SLICES), len(rgba))
    for local, rect in sorted(SLICES, key=lambda row: int(row[0])):
        table += struct.pack("<Q4I", int(local), *rect)
    payload = table + rgba
    fixture.require(block[:4] == b"NBL1" and hashlib.sha256(block).hexdigest() == asset["sha256"]
                    and block[24:] == payload + bytes(-len(payload) % 8), f"wrong atlas payload for {name}")


def export(root, builder, prefix, target, profile, abi, name):
    key = f"{prefix}/{target}/{name}"
    label = key.replace("/", "-")
    publish = root / "build" / key
    args = ("build", root / "projects" / name, "--out", publish,
            "--target", target, "--profile", profile, "--abi", abi)
    result = builder.run(label + "-build", *args)
    stamp = publish / "current.json"
    fixture.require(result == fixture.read(stamp) and result["linked"] is False, f"wrong receipt {key}")
    source = publish / result["directory"]
    detached = root / "verify" / key
    shutil.copytree(source, detached)
    digest = result["delivery"]["sha256"]
    compat = result["compatibility"]
    verified = builder.run(label + "-verify", "verify", detached, "--target", target,
                           "--compatibility", compat, "--sha256", digest)
    fixture.require(verified == fixture.read(detached / "delivery.json")
                    and fixture.sha(detached / "delivery.json") == digest
                    and (verified["target"], verified["profile"], verified["abi"]) == (target, profile, int(abi))
                    and verified["buildId"] == result["buildId"] and verified["compatibility"] == compat
                    and verified["contentRevision"] == result["contentRevision"] == fixture.sha(detached / "catalog.json"),
                    f"wrong delivery {key}")
    check_texture(detached, name)
    output = root / "out" / key
    output.mkdir(parents=True)
    for filename in ("catalog.json", "delivery.json", "startup.pack", "onDemand.pack"):
        shutil.copyfile(detached / filename, output / filename)
        fixture.require(fixture.sha(output / filename) == fixture.sha(source / filename), f"copy failed {key}")
    if key == "d/windows/atlasA":
        # Reject the last texel extending one column beyond the image, then rebuild in place.
        meta = root / "projects" / name / "art/blade.png.meta"
        original = meta.read_bytes()
        broken = fixture.read(meta)
        broken["import"]["slices"][2]["rect"] = [6, 4, 2, 1]
        fixture.write(root / "invalid-slice.json", broken)
        pinned = fixture.sha(stamp)
        try:
            fixture.write(meta, broken)
            issue = builder.run("bad-slice", *args, error="invalid_import")
            fixture.require(issue["field"] == "import.slices[2].rect" and issue["source"] == fixture.BLADE
                            and fixture.sha(stamp) == pinned, f"bad candidate changed {key} or wrong field")
        finally:
            meta.write_bytes(original)
        retry = builder.run("retry-slice", *args)
        fixture.require(retry["delivery"]["sha256"] == digest and retry == fixture.read(stamp),
                        f"failed to restore {key}")
    print(key, flush=True)
    return [key, target, profile, abi, compat, digest], verified


def generate(archive, root):
    fixture.require(not root.is_relative_to(fixture.LIBRARY.parents[1]), "use a new directory outside the repository")
    root.mkdir(parents=True)
    staging = root / "unpacked"
    fixture.install(archive, staging)
    installed = fixture.hashes(staging)
    sdk = root / "sdk"
    staging.rename(sdk)
    builder = fixture.Builder(root)
    argv = {}
    try:
        builder.run("sdk", "check-sdk")
        projects = root / "projects"
        projects.mkdir()
        a = projects / "atlasA"
        builder.run("init", "init", a, "--variant", "content")
        prepare(a)
        shutil.copytree(a, projects / "atlasB")
        for name in ("atlasA", "atlasB"):
            (projects / name / "art/blade.png").write_bytes(png(pixels(name)))
        inputs = fixture.hashes(projects)
        for prefix, profile, abi in fixture.PROFILES:
            for target in fixture.TARGETS:
                pair = []
                for name in ("atlasA", "atlasB"):
                    args, delivery = export(root, builder, prefix, target, profile, abi, name)
                    argv[args[0]] = args
                    pair.append(delivery)
                old, new = pair
                fixture.require(old["buildId"] == new["buildId"] and old["compatibility"] == new["compatibility"]
                                and old["contentRevision"] != new["contentRevision"],
                                f"incompatible atlas switch {prefix}/{target}")
        fixture.require(installed == fixture.hashes(sdk) and inputs == fixture.hashes(projects), "input drift")
    finally:
        fixture.write(root / "commands.json", builder.sequence)
    fixture.write(root / "argv.json", dict(sorted(argv.items())))
    fixture.write(root / "summary.json", dict(
        sdk=fixture.sha(archive), script=fixture.sha(Path(__file__)), helper=fixture.sha(Path(fixture.__file__)),
        python=sys.version, cases=len(argv), commands=fixture.sha(root / "commands.json"),
        argv=fixture.sha(root / "argv.json"), inputs=inputs, receipts=fixture.hashes(builder.logs),
        files=fixture.hashes(root / "out")))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    options = parser.parse_args()
    try:
        generate(options.sdk.resolve(strict=True), options.out.resolve())
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as error:
        parser.error(str(error))
