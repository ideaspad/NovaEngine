"""Generate detached 09 deliveries for the installed NovaResources consumers.

Run with --sdk <installed SDK zip> --out <fresh directory outside the source tree>.
argv.json contains six strings per case, relative to out/. The original builder
outputs and the full detached SDK verification copies stay outside that tree.
"""
import argparse
import hashlib
import json
import runpy
import shutil
import stat
import struct
import sys
import zipfile
import zlib
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path


LIBRARY = Path(__file__).resolve().parents[1]
BLADE = "c300000000000012"
MAIN = "c300000000000021"
PREVIEW = "c300000000000022"
HALO = "a001002003004005"
COUNT = "f100000000001005"
PROFILES = (("d", "development", "1"), ("s", "shipping", "3"))
TARGETS = ("windows", "web")
CASES = ("v05", "v05zero", "v05B", "65", "65B", "rich", "halo", "empty", "onlyDemand", "five", "multi")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read(path):
    return json.loads(path.read_bytes())


def write(path, value):
    path.write_bytes((json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def hashes(folder):
    return {path.relative_to(folder).as_posix(): sha(path)
            for path in sorted(folder.rglob("*")) if path.is_file()}


def install(archive, sdk):
    """Unpack a trusted local SDK into a private directory without path aliases."""
    with zipfile.ZipFile(archive) as package:
        for item in package.infolist():
            name = item.filename
            pieces = name.rstrip("/").split("/")
            path = sdk.joinpath(*pieces)
            require("\\" not in name and ":" not in name and not stat.S_ISLNK(item.external_attr >> 16)
                    and all(p not in ("", ".", "..") and p == p.rstrip(" .") for p in pieces)
                    and path.resolve().is_relative_to(sdk), f"invalid SDK member {name!r}")
            if item.is_dir():
                path.mkdir(parents=True, exist_ok=True)
            else:
                path.parent.mkdir(parents=True, exist_ok=True)
                with package.open(item) as src, path.open("xb") as dest:
                    shutil.copyfileobj(src, dest)
    require((sdk / "nova.py").is_file(), "missing SDK entry nova.py")


class Builder:
    """Use the installed CLI entry point in one process. Keep all original receipts."""

    def __init__(self, root):
        self.entry = root / "sdk" / "nova.py"
        self.logs = root / "logs"
        self.logs.mkdir()
        self.sequence = []

    def run(self, label, *args, error=None):
        argv = [str(self.entry), *map(str, args)]
        previous, search = sys.argv, list(sys.path)
        output = StringIO()
        try:
            sys.argv = argv
            with redirect_stdout(output):
                try:
                    runpy.run_path(str(self.entry), run_name="__main__")
                except SystemExit as exc:
                    code = exc.code
                else:
                    code = 0
        finally:
            sys.argv = previous
            sys.path[:] = search
            (self.logs / (label + ".json")).write_bytes(output.getvalue().encode("utf-8"))
        self.sequence.append({"label": label, "argv": argv, "exit": code})
        receipt = json.loads(output.getvalue())
        require(receipt["stage"] == args[0] and receipt["ok"] == (error is None)
                and code == (0 if error is None else 2), f"{label} failed {receipt.get('error')}")
        if error is not None:
            require(receipt["error"]["code"] == error, f"{label} unexpected error {receipt['error']}")
            return receipt["error"]
        return receipt["result"]


def change_pixel(project):
    """Change only the first pixel from red to green in the 2 by 2 source PNG."""
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    red = bytes((255, 0, 0, 255))
    green = bytes((0, 255, 0, 255))
    pixels = b"\0" + green + red + b"\0" + 2 * red
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b""))
    (project / "art/blade.png").write_bytes(png)


def texture(project, events, guid, key):
    meta = read(project / "art/blade.png.meta")
    meta.update(guid=guid, key="gear/" + key)
    events.append(dict(allocate=guid, key="game:" + meta["key"], locals=["7"]))
    shutil.copyfile(project / "art/blade.png", project / "art" / (key + ".png"))
    write(project / "art" / (key + ".png.meta"), meta)


def prefab(project, events, guid, key, nodes):
    record = dict(guid=guid, key="unit/" + key, type="Prefab", nodes=nodes)
    events.append(dict(allocate=guid, key="game:" + record["key"], locals=[node["localId"] for node in nodes]))
    write(project / "prefabs" / (key + ".json"), record)


def explicit_zero(project, events):
    events[0]["locals"] = ["0"]
    path = project / "art/blade.png.meta"
    meta = read(path)
    meta["import"]["slices"][0]["localId"] = "0"
    write(path, meta)
    for name in ("main", "preview"):
        path = project / "prefabs" / (name + ".json")
        obj = read(path)
        obj["nodes"][0]["image"]["localId"] = "0"
        write(path, obj)


def metadata(project, config, module):
    config["modules"].append(module)
    config["metadata"] = {"project": "bindings/project.json", "history": "bindings/history.json"}
    folder = project / "bindings"
    folder.mkdir()
    return folder


def halo(project, config):
    folder = metadata(project, config, "Glow")
    shutil.copyfile(LIBRARY / "metadata/halo.json", folder / "project.json")
    shutil.copyfile(LIBRARY / "metadata/history.json", folder / "history.json")
    path = project / "prefabs/main.json"
    main = read(path)
    fields = {"1": {"key": "gear/blade", "localId": "7"}, "2": 0.25}
    main["nodes"][0]["components"] = [dict(typeGuid=HALO, fields=fields)]
    write(path, main)


def count_type(project, config):
    # A project-specific uint32 field. The real Halo contract stays unchanged.
    folder = metadata(project, config, "Counters")
    provider = dict(name="Counters", public=["RuntimeCore"], platforms=["windows", "web"])
    field = dict(id=5, name="count", type="uint32", unit="items", required=False, default=0,
                 direction="inout", permissions=["create", "prefab", "read", "inspect"])
    method = dict(id=1, name="read", parameters=["Context&", "Token", "Definition&"], phase="active",
                  effect="Read a count from one test item.", failure="Keep the output unchanged.")
    spec = dict(guid=COUNT, name="SampleCount", provider="Counters", ownership="The test project owns each count.",
                thread="Use the project owner thread.", capabilities=[], retired=[], fields=[field], methods=[method])
    write(folder / "project.json", dict(schema=1, version=1, modules=["Counters"],
                                       definitions=[{"name": "RuntimeCore"}, provider], types=[spec]))
    write(folder / "history.json", {"types": []})


def rich(project, config, events):
    """Diamond dependencies, aliases, large IDs, repeated roots and empty fields."""
    alt = "c300000000000011"
    join = "c300000000000002"
    texture(project, events, alt, "alt")
    texture(project, events, "c300000000000090", "spare")
    path = project / "art/blade.png.meta"
    meta = read(path)
    meta["key"] = "gear/sword"
    big, small, maximum = str(2**53 + 1), str(2**53), str(2**64 - 1)
    for local, name, x, y in ((big, "top", 0, 1), (small, "right", 1, 0),
                               ("0", "slice-0", 1, 1), (maximum, "slice-" + maximum, 1, 1)):
        meta["import"]["slices"].append(dict(localId=local, name=name, rect=[x, y, 1, 1]))
        events.append(dict(addLocal=BLADE, localId=local))
    for old, new in (("blade", "blade-old"), ("blade-old", "sword")):
        events.append(dict(rename=BLADE, old="game:gear/" + old, new="game:gear/" + new, redirect=True))
    write(path, meta)

    preview = read(project / "prefabs/preview.json")
    preview["nodes"].append(dict(localId="2", image=dict(guid=alt, localId="7")))
    events.append(dict(addLocal=PREVIEW, localId="2"))
    write(project / "prefabs/preview.json", preview)
    main = read(project / "prefabs/main.json")
    nodes = main["nodes"]
    nodes.append(dict(localId="2", image=dict(guid=BLADE, localId=big)))
    for i in range(3, 13):
        local = ("7", big, small, "0", maximum)[i % 5]
        nodes.append(dict(localId=str(i), image=dict(key="gear/blade-old", localId=local)))
    nodes.append(dict(localId="13"))
    events.extend(dict(addLocal=MAIN, localId=node["localId"]) for node in nodes[1:])
    count_type(project, config)
    for node, fields in zip(nodes, ({"5": 0}, {"5": 16777217}, {"5": 4294967295}, {})):
        node["components"] = [dict(typeGuid=COUNT, fields=fields)]
    write(project / "prefabs/main.json", main)
    for guid, key, refs in ((join, "join", (MAIN, PREVIEW)), ("c300000000000001", "top", (join, MAIN))):
        prefab(project, events, guid, key, [dict(localId=str(i), prefab=dict(guid=ref))
                                            for i, ref in enumerate(refs, 1)])
    config["collections"] = {"both": ["unit/join", "game:gear/blade"],
                             "extra": ["unit/top", "gear/spare", "unit/join"]}
    config["groups"] = {"startup": [{"collection": "both"}, {"collection": "both"}, "unit/join"],
                        "onDemand": [{"collection": "extra"}, "gear/sword"]}


def project_variant(project, name):
    config = read(project / "nova.project.json")
    ids = read(project / "assets.ids.json")
    events = ids["events"]
    if name in ("65", "65B", "multi"):
        count = 65 if name == "multi" else 64
        for i in range(1, count + 1):
            key = f"sample-{i:02d}"
            texture(project, events, f"d8{i:014x}", key)
            config["groups"]["onDemand"].append("game:gear/" + key)
        if name == "multi":
            path = project / "art/blade.png.meta"
            meta = read(path)
            meta["import"]["slices"].append(dict(localId="8", name="right", rect=[1, 0, 1, 1]))
            events.append(dict(addLocal=BLADE, localId="8"))
            write(path, meta)
    elif name == "v05zero":
        explicit_zero(project, events)
    elif name == "rich":
        rich(project, config, events)
    elif name == "halo":
        halo(project, config)
    elif name == "empty":
        config["groups"] = {}
    elif name == "onlyDemand":
        config["groups"] = {"onDemand": ["unit/preview", "unit/main"]}
    elif name == "five":
        for i in range(1, 6):
            guid = f"c30000000000003{i}"
            node = dict(localId="1")
            if i == 1:
                node["image"] = dict(guid=BLADE, localId="7")
            else:
                node["prefab"] = dict(guid=f"c30000000000003{i - 1}")
            prefab(project, events, guid, f"level-{i}", [node])
        config["groups"] = {"startup": ["game:unit/level-5"]}
    if name in ("v05B", "65B"):
        change_pixel(project)
    if name != "v05B":
        write(project / "assets.ids.json", ids)
        write(project / "nova.project.json", config)


def check_packages(directory, catalog, name):
    """Check the fixture sizes consumers rely on without producing a second index."""
    sizes = {"empty": (80, 0), "five": (680, 0), "onlyDemand": (80, 368), "rich": (1672, 328),
             "halo": (344, 184), "65": (264, 5304), "65B": (264, 5304), "multi": (288, 5384)}
    expected = sizes.get(name, (264, 184))
    for group, size in zip(("startup", "onDemand"), expected):
        path = directory / (group + ".pack")
        if not size:
            require(group not in catalog["packs"] and not path.exists(), f"unexpected {path}")
            continue
        data = path.read_bytes()
        desc = catalog["packs"][group]
        require(len(data) == desc["size"] == size and sha(path) == desc["sha256"]
                and data[:4] == b"NPK1", f"unexpected {path}")
        for guid in catalog["graph"][group]:
            row = catalog["assets"][guid]
            block = data[row["offset"]:row["offset"] + row["size"]]
            require(block[:4] == b"NBL1" and len(block) == row["size"]
                    and hashlib.sha256(block).hexdigest() == row["sha256"], f"invalid {path} block {guid}")


def export(root, builder, key, target, profile, abi, name):
    label = key.replace("/", "-")
    publish = root / "build" / key
    result = builder.run(label + "-build", "build", root / "projects" / name, "--out", publish,
                         "--target", target, "--profile", profile, "--abi", abi)
    require(result == read(publish / "current.json") and result["linked"] is False, f"wrong receipt {key}")
    source = publish / result["directory"]
    detached = root / "verify" / key
    shutil.copytree(source, detached)
    digest = result["delivery"]["sha256"]
    compatibility = result["compatibility"]
    verify = ("--target", target, "--compatibility", compatibility, "--sha256", digest)
    delivery = read(detached / "delivery.json")
    require((delivery["target"], delivery["profile"], delivery["abi"]) == (target, profile, int(abi))
            and delivery["buildId"] == result["buildId"] and delivery["compatibility"] == compatibility
            and sha(detached / "delivery.json") == digest, f"wrong delivery {key}")
    require(delivery["contentRevision"] == result["contentRevision"] == sha(detached / "catalog.json"),
            f"wrong content revision {key}")
    require(builder.run(label + "-verify", "verify", detached, *verify) == delivery, f"verification failed {key}")
    catalog = read(detached / "catalog.json")
    check_packages(detached, catalog, name)
    files = ["delivery.json", "catalog.json", "startup.pack"]
    if "onDemand" in delivery["packs"]:
        files.append("onDemand.pack")
    runtime = root / "out" / key
    runtime.mkdir(parents=True)
    for filename in files:
        shutil.copyfile(detached / filename, runtime / filename)
        require(sha(runtime / filename) == sha(source / filename), f"copy failed {key}/{filename}")
    if name == "v05":
        # A separate 09 verification copy may be incomplete, never the runtime fixture.
        repair = root / "repair" / key
        shutil.copytree(detached, repair, ignore=shutil.ignore_patterns("onDemand.pack"))
        require(builder.run(label + "-startup", "verify", repair, *verify, "--startup-only") == delivery,
                f"startup needs on-demand data {key}")
        issue = builder.run(label + "-missing", "verify", repair, *verify, error="pack_missing")
        require(issue["path"] == "onDemand.pack", f"wrong missing pack {key}")
        shutil.copyfile(detached / "onDemand.pack", repair / "onDemand.pack")
        require(builder.run(label + "-restored", "verify", repair, *verify) == delivery, f"retry failed {key}")
    return [key, target, profile, abi, compatibility, digest]


def generate(archive, root):
    require(not root.is_relative_to(LIBRARY.parents[1]), "use a new output directory outside the repository")
    root.mkdir(parents=True)
    sdk = root / "sdk"
    install(archive, sdk)
    before = hashes(sdk)
    builder = Builder(root)
    projects = root / "projects"
    projects.mkdir()
    args = {}
    try:
        builder.run("sdk", "check-sdk")
        builder.run("init", "init", projects / "v05", "--variant", "content")
        for name in CASES[1:]:
            path = projects / name
            shutil.copytree(projects / "v05", path)
            project_variant(path, name)
        inputs = hashes(projects)
        for prefix, profile, abi in PROFILES:
            for target in TARGETS:
                for name in CASES:
                    key = f"{prefix}/{target}/{name}"
                    args[key] = export(root, builder, key, target, profile, abi, name)
                    print(key, flush=True)
                for base in ("v05", "65"):
                    a = root / "out" / prefix / target / base
                    b = a.with_name(base + "B")
                    old = (a / "onDemand.pack").read_bytes()
                    new = (b / "onDemand.pack").read_bytes()
                    require(old[:80] != new[:80] and old[80:] == new[80:], f"expected a new binding for {b}")
        require(before == hashes(sdk) and inputs == hashes(projects), "SDK or project inputs changed during build")
    finally:
        write(root / "commands.json", builder.sequence)
    write(root / "argv.json", args)
    write(root / "summary.json", dict(sdk=sha(archive), script=sha(Path(__file__)), python=sys.version,
                                      cases=len(args), commands=sha(root / "commands.json"), argv=sha(root / "argv.json"),
                                      inputs=inputs, receipts=hashes(builder.logs), files=hashes(root / "out")))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    try:
        generate(args.sdk.resolve(strict=True), args.out.resolve())
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
