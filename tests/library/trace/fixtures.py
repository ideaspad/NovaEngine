"""Produce detached V05 A/M trace fixtures from a relocated 09 SDK.

Run with --sdk <SDK zip> --out <new directory outside the checkout>.
argv.json contains six strings per case, relative to out/. The development
deliveries include the original sources.json for historical frame lookup.
"""
import argparse
import hashlib
import json
import runpy
import shutil
import stat
import sys
import zipfile
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path


BLADE = "c300000000000012"
MAIN = "c300000000000021"
PREVIEW = "c300000000000022"
GUIDS = [BLADE, MAIN, PREVIEW]
ORIGINAL = "art/blade.png"
MOVED = "art/weapons/b.png"
PROFILES = (("d", "development", "1"), ("s", "shipping", "3"))
TARGETS = ("windows", "web")
PACKAGED = {"catalog.json", "delivery.json", "startup.pack", "onDemand.pack"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read(path):
    return json.loads(path.read_bytes())


def write(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def hashes(folder):
    return {file.relative_to(folder).as_posix(): sha(file) for file in sorted(folder.rglob("*")) if file.is_file()}


def relocate(archive, root):
    stage = root / "unpacked"
    with zipfile.ZipFile(archive) as sdk:
        for entry in sdk.infolist():
            name = entry.filename
            pieces = name.rstrip("/").split("/")
            require("\\" not in name and ":" not in name and not stat.S_ISLNK(entry.external_attr >> 16)
                    and all(p not in ("", ".", "..") and p == p.rstrip(" .") for p in pieces),
                    f"invalid SDK member {name!r}")
            path = stage.joinpath(*pieces)
            if entry.is_dir():
                path.mkdir(parents=True, exist_ok=True)
            else:
                path.parent.mkdir(parents=True, exist_ok=True)
                with sdk.open(entry) as source, path.open("xb") as destination:
                    shutil.copyfileobj(source, destination)
    require((stage / "nova.py").is_file(), "SDK entry nova.py missing")
    stage.rename(root / "sdk")


class Builder:
    """Enter the installed CLI, preserving its diagnostics and command arguments."""

    def __init__(self, root):
        self.root = root
        self.logs = root / "logs"
        self.logs.mkdir()
        self.commands = []

    def run(self, label, *args, error=None):
        entry = self.root / "sdk/nova.py"
        command = [str(entry), *map(str, args)]
        output = StringIO()
        previous, search = sys.argv, list(sys.path)
        try:
            sys.argv = command
            with redirect_stdout(output):
                try:
                    runpy.run_path(str(entry), run_name="__main__")
                except SystemExit as exc:
                    code = exc.code
                else:
                    code = 0
        finally:
            sys.argv = previous
            sys.path[:] = search
            (self.logs / (label + ".json")).write_bytes(output.getvalue().encode("utf-8"))
        self.commands.append(dict(label=label, argv=command, exit=code))
        response = json.loads(output.getvalue())
        require(response["stage"] == args[0] and code == (2 if error else 0) and response["ok"] == (error is None),
                f"{label} unexpected result {response.get('error')}")
        if error:
            require(response["error"]["code"] == error, f"{label} unexpected diagnostic {response['error']}")
            return response["error"]
        return response["result"]


def check_map(path, receipt, source, inputs):
    mapping = read(path)
    require(mapping["buildId"] == receipt["buildId"] and mapping["contentRevision"] == receipt["contentRevision"]
            and sha(path) == receipt["sourceMap"]["sha256"], f"wrong map identity {path}")
    assets = mapping["assets"]
    blade = assets[BLADE]
    require(blade["path"] == source and blade["declaredAt"] == source + ".meta"
            and blade["sha256"] == inputs[source] and blade["declarationSha256"] == inputs[source + ".meta"]
            and blade["key"] == "game:gear/blade" and blade["localIds"] == ["7"]
            and blade["slices"] == [dict(field="import.slices[0]", localId="7", rect=[0, 0, 1, 1])],
            f"wrong texture source {path}")
    for guid, name in ((MAIN, "main"), (PREVIEW, "preview")):
        prefab = assets[guid]
        refs = prefab["references"]
        require(prefab["path"] == f"prefabs/{name}.json" and prefab["localIds"] == ["1"] and len(refs) == 1,
                f"wrong prefab source {guid}")
        edge = refs[0]
        original = {"key": "gear/blade"} if guid == MAIN else {"guid": BLADE}
        require(edge["source"] == guid and edge["field"] == "nodes[0].image" and edge["nodeLocalId"] == "1"
                and edge["target"] == BLADE and edge["localId"] == "7" and edge["expectedType"] == "Texture"
                and edge["typeGuid"] == "b500000000000002" and edge["stableFieldId"] == "1"
                and edge["original"] == {**original, "localId": "7"}, f"wrong texture reference {guid}")


def export(builder, key, args, publish, source, inputs):
    label = key.replace("/", "-")
    target, profile, abi = args
    receipt = builder.run(label + "-build", "build", builder.root / "project", "--out", publish,
                          "--target", target, "--profile", profile, "--abi", abi)
    require(receipt == read(publish / "current.json") and receipt["linked"] is False, f"bad receipt {key}")
    detached = builder.root / "out" / key
    shutil.copytree(publish / receipt["directory"], detached)
    dev = profile == "development"
    files = hashes(detached)
    require(set(files) == (PACKAGED | {"sources.json"} if dev else PACKAGED), f"unexpected files {key}")
    pin = receipt["delivery"]["sha256"]
    compatibility = receipt["compatibility"]
    delivery = builder.run(label + "-verify", "verify", detached, "--target", target, "--compatibility",
                           compatibility, "--sha256", pin)
    require(delivery == read(detached / "delivery.json") and files["delivery.json"] == pin
            and (delivery["target"], delivery["profile"], delivery["abi"]) == (target, profile, int(abi))
            and delivery["buildId"] == receipt["buildId"] and delivery["compatibility"] == compatibility
            and delivery["contentRevision"] == receipt["contentRevision"] == files["catalog.json"],
            f"wrong delivery {key}")
    graph = read(detached / "catalog.json")["graph"]
    require(graph["startup"] == [BLADE, MAIN] and graph["onDemand"] == [PREVIEW], f"wrong V05 graph {key}")
    require(("sourceMap" in delivery) == ("sourceMap" in receipt) == dev, f"wrong trace profile {key}")
    if dev:
        require(receipt["sourceMap"] == delivery["sourceMap"], f"wrong source map receipt {key}")
        check_map(detached / "sources.json", receipt, source, inputs)
    return receipt, [key, target, profile, abi, compatibility, pin]


def check_move(builder, group, args, a, m):
    """The content and import keys survive a move. Only the development location changes."""
    target, profile, abi = args
    dev = profile == "development"
    label = group.replace("/", "-")
    pair = builder.root / "out" / group
    first, moved = hashes(pair / "A"), hashes(pair / "M")
    changed = {k for k in first if first[k] != moved[k]}
    require(changed == ({"sources.json", "delivery.json"} if dev else set()), f"unexpected file changes {group}")
    for key in ("buildId", "contentRevision", "compatibility"):
        require(a[key] == m[key], f"{group} changed {key}")
    require(a["imports"]["misses"] == m["imports"]["hits"] == GUIDS and not m["imports"]["misses"]
            and a["imports"]["keys"] == m["imports"]["keys"] and m["changes"]["unchanged"] == GUIDS
            and not m["changes"]["invalidated"] and m["changes"]["mappingChanged"] == dev,
            f"unexpected reimport {group}")
    if dev:
        expected = read(pair / "A/sources.json")
        expected["assets"][BLADE].update(path=MOVED, declaredAt=MOVED + ".meta")
        require(read(pair / "M/sources.json") == expected, f"non-location map change {group}")
        stale = builder.run(label + "-old-pin", "verify", pair / "M", "--sha256", a["delivery"]["sha256"],
                            error="delivery_mismatch")
        require(stale["field"] == "sha256", f"wrong pin diagnostic {group}")

    cold = builder.root / "cold" / group
    result = builder.run(label + "-cold", "build", builder.root / "project", "--out", cold,
                         "--target", target, "--profile", profile, "--abi", abi)
    require(result["imports"]["misses"] == GUIDS and hashes(cold / result["directory"]) == moved,
            f"cold and incremental output differ {group}")


def generate(archive, root):
    require(not any((p / "AGENTS.md").is_file() and (p / "engine").is_dir() for p in (root, *root.parents)),
            "choose a fresh output directory outside the repository")
    root.mkdir(parents=True)
    relocate(archive, root)
    sdk = hashes(root / "sdk")
    builder = Builder(root)
    project = root / "project"
    deliveries = {}
    first = {}
    evidence = {}
    groups = {f"{prefix}/{target}": (target, profile, abi)
              for prefix, profile, abi in PROFILES for target in TARGETS}
    try:
        builder.run("sdk", "check-sdk")
        builder.run("init", "init", project, "--variant", "content")
        original = hashes(project)
        require(original[ORIGINAL] == "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0",
                "expected the original V05 red texture")
        for group, args in groups.items():
            key = group + "/A"
            first[group], deliveries[key] = export(builder, key, args, root / "build" / group, ORIGINAL, original)

        # A watcher can see a partially completed move. No failed import may replace A.
        (project / MOVED).parent.mkdir()
        (project / ORIGINAL).rename(project / MOVED)
        for group, (target, profile, abi) in groups.items():
            publish = root / "build" / group
            prior = hashes(publish)
            label = group.replace("/", "-")
            failure = builder.run(label + "-unpaired", "build", project, "--out", publish, "--target", target,
                                  "--profile", profile, "--abi", abi, error="unpaired_source")
            require(failure["orphan"] == [ORIGINAL + ".meta"] and failure["missing"] == [MOVED],
                    f"wrong partial move diagnostic {group}")
            require(prior == hashes(publish) and read(publish / "current.json") == first[group],
                    f"failed rebuild modified baseline {group}")
            require(builder.run(label + "-retained", "inspect", publish) ==
                    read(root / "out" / group / "A/catalog.json"), f"failed rebuild lost A {group}")
            evidence[group] = dict(before=prior, after=hashes(publish))

        (project / (ORIGINAL + ".meta")).rename(project / (MOVED + ".meta"))
        moved = hashes(project)
        require(moved == {name.replace(ORIGINAL, MOVED): digest for name, digest in original.items()},
                "only the image and its sidecar may move")
        for group, args in groups.items():
            key = group + "/M"
            result, deliveries[key] = export(builder, key, args, root / "build" / group, MOVED, moved)
            check_move(builder, group, args, first[group], result)
            require(hashes(root / "build" / group / first[group]["directory"]) == hashes(root / "out" / group / "A"),
                    f"move modified the historical delivery {group}")
        require(sdk == hashes(root / "sdk") and moved == hashes(project), "SDK or project changed during export")
    finally:
        write(root / "commands.json", builder.commands)
    write(root / "retained.json", evidence)
    write(root / "argv.json", deliveries)
    write(root / "summary.json", dict(sdk=sha(archive), script=sha(Path(__file__)), python=sys.version,
                                      cases=len(deliveries), commands=sha(root / "commands.json"),
                                      argv=sha(root / "argv.json"), inputs={"A": original, "M": moved},
                                      retained=sha(root / "retained.json"), receipts=hashes(builder.logs),
                                      files=hashes(root / "out")))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    try:
        generate(args.sdk.resolve(strict=True), args.out.resolve())
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as exc:
        parser.error(str(exc))
    print("trace_fixtures=ok")


if __name__ == "__main__":
    main()

