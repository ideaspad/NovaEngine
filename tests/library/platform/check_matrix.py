"""Audit a complete set of V05 application builds without executing them."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/project_builder"))
from nova_builder import platform as builder


def require(condition, message):
    if not condition:
        raise ValueError(message)


def kit_input(folder, pin):
    kit = builder._read(folder / "kit.json", pin)
    target = kit["target"]
    require(kit["schema"] == "nova.platform.kit.v1" and target in ("web", "windows"), "invalid kit")
    builder._match(builder._files(folder, exclude="kit.json"), kit["files"], folder)
    sdk = {k[4:]: v for k, v in kit["files"].items() if k.startswith("sdk/")}
    require(builder._language(folder / "sdk", target, sdk) == kit["languageBuildId"],
            "wrong kit language identity")
    manifest = "language/share/NovaLanguage/manifest.json"
    language = builder._read(folder / "sdk" / manifest, sdk[manifest])
    sample = "ship/lib/nova_halo.lib" if target == "windows" else "ship/lib/libnova_halo.a"
    require(builder._has_halo(language) == (sample in sdk), "wrong kit Halo archive profile")
    for key, origin in builder._templates(target):
        require(kit["files"][key] == builder._sha(origin), f"rebuild {target} after change to {origin}")
    return target, kit


def assets(folder):
    """V05 has the same cooked asset blocks on both targets, with different pack headers."""
    catalog = json.loads((folder / "catalog.json").read_bytes())
    result = {}
    for group in ("startup", "onDemand"):
        data = (folder / (group + ".pack")).read_bytes()
        for guid in catalog["graph"][group]:
            item = catalog["assets"][guid]
            start, length = item["offset"], item["size"]
            require(item["pack"] == group and guid not in result and type(start) is int and type(length) is int
                    and start >= 0 and length > 0 and start + length <= len(data), f"invalid block for {guid}")
            block = data[start:start + length]
            require(block.startswith(b"NBL1") and sha256(block).hexdigest() == item["sha256"],
                    f"wrong cooked block for {guid}")
            result[guid] = (item["key"], item["typeGuid"], item["sha256"])
    require(result and result.keys() == catalog["assets"].keys(), "incomplete asset closure")
    return result


def check_libraries(target, profile, language, libraries, installed, *, halo=True):
    """Require one profile for Graphics, Resources and WorldResources."""
    graphics = "graphics/dev" if profile == "development" else "graphics/ship"
    resources = "resources" if profile == "development" else "resources/ship"
    roles = [
        ("runtime", "runtime"), ("language", "language"),
        ("world", "world"), (resources, "resources"), (resources, "world_resources"),
        (graphics, "graphics"),
    ]
    if halo:
        roles.append(("ship", "halo"))
    if target == "windows" and language == "managed":
        roles.append(("coreclr", "coreclr"))
    pattern = "nova_{}.lib" if target == "windows" else "libnova_{}.a"
    names = {directory + "/lib/" + pattern.format(role) for directory, role in roles}
    require(libraries.keys() == names, "wrong archive set")
    if profile == "shipping":
        core = pattern.format("resources")
        original = installed.get("sdk/resources/lib/" + core)
        require(original and original != libraries["resources/ship/lib/" + core],
                "missing development resources or identical shipping archive")
    require(all("sdk/" + name in installed and installed["sdk/" + name] == digest
                for name, digest in libraries.items()),
            "library differs from installed SDK")


def inspect(folder, pin, kits, project):
    builder.verify(package=folder, pin=pin)
    receipt = builder._read(folder / "receipt.json", pin)
    target, profile, language = (receipt[k] for k in ("target", "profile", "language"))
    require(target in kits, f"no input kit for {target}")
    kit_pin, kit = kits[target]
    inputs = receipt["inputs"]
    require(inputs["kit"] == kit_pin and inputs["sdkSha256"] == kit["sdkSha256"]
            and inputs["languageBuildId"] == kit["languageBuildId"], "kit identity mismatch")
    expected = {k[4:]: v for k, v in kit["files"].items() if k.startswith("src/")}
    header = builder._header(receipt["content"], inputs["abi"])
    expected["generated/packages.hpp"] = sha256(header.encode("ascii")).hexdigest()
    expected.update({"project/" + key: value for key, value in project.items()})
    require(inputs["sources"] == expected and inputs["project"] == project, f"wrong project or sources at {folder}")
    builder._match(builder._files(folder / "src"), expected, folder / "src")
    work = (folder / "work").resolve(strict=True)
    link_map = (work / receipt["map"]).resolve(strict=True)
    require(link_map.is_relative_to(work) and builder._sha(link_map) == receipt["mapSha256"], "wrong link map")
    sample = "sdk/ship/lib/nova_halo.lib" if target == "windows" else "sdk/ship/lib/libnova_halo.a"
    check_libraries(target, profile, language, receipt["archives"], kit["files"], halo=sample in kit["files"])
    content = receipt["content"]
    blocks = {k: assets(folder / "app" / k) for k in ("p", "q")}
    require(blocks["p"].keys() == blocks["q"].keys() and blocks["p"] != blocks["q"], "no V05 replacement")
    return dict(target=target, profile=profile, language=language, receipt=pin, buildId=receipt["buildId"],
                kit=kit_pin, tools=inputs["tools"], content=content, assets=blocks, files=receipt["files"])


def group(rows, targets):
    required = {(t, p, l) for t in targets for p in ("development", "shipping") for l in ("native", "managed")}
    indexed, contents, tools = {}, {}, {}
    for row in rows:
        t, p, language = (row[k] for k in ("target", "profile", "language"))
        key = t, p, language
        require(key in required and key not in indexed, f"duplicate or unexpected variant {key}")
        require(row["assets"] == rows[0]["assets"], f"cooked V05 assets differ for {key}")
        require(row["content"] == contents.setdefault((t, p), row["content"]), f"different content for {key}")
        require(row["tools"] == tools.setdefault((t, language), row["tools"]), f"different tools for {key}")
        indexed[key] = row
    require(indexed.keys() == required and required, f"missing application builds {sorted(required - indexed.keys())}")
    for field in ("receipt", "buildId"):
        require(len({r[field] for r in rows}) == len(rows), f"reused {field}")
    return {"/".join(key): indexed[key] for key in sorted(indexed)}


def audit(kits, packages, project):
    installed = {}
    for folder, pin in kits:
        target, metadata = kit_input(Path(folder), pin)
        require(target not in installed, f"multiple kits for {target}")
        installed[target] = pin, metadata
    sources = builder._files(project)
    rows = [inspect(Path(folder), pin, installed, sources) for folder, pin in packages]
    return {"schema": "nova.platform.matrix.v1", "project": sources,
            "builds": group(rows, installed), "execution": "not_run"}


def archive(report, packages, output):
    """Copy only the execution tree and its separate receipt. Read every entry back."""
    sources = {pin: Path(folder) for folder, pin in packages}
    pending = output.with_name(output.name + ".pending")
    require(not output.exists(), "archive destination already exists")
    pending.mkdir()
    index = {}
    for key, row in report["builds"].items():
        source = sources[row["receipt"]]
        name = key.replace("/", "-") + ".zip"
        file = pending / name
        entries = {"receipt.json": row["receipt"]}
        entries.update({"app/" + path: digest for path, digest in row["files"].items()})
        builder._match(builder._files(source / "app"), row["files"], source / "app")
        with zipfile.ZipFile(file, "x") as package:
            for path in sorted(entries):
                # Fixed metadata keeps local build paths and timestamps out of the archive.
                info = zipfile.ZipInfo(path)
                info.create_system = 3
                info.external_attr = (0o100755 if path.endswith(".exe") else 0o100644) << 16
                package.writestr(info, (source / path).read_bytes(), compress_type=zipfile.ZIP_DEFLATED)
        with zipfile.ZipFile(file) as package:
            require(package.namelist() == sorted(entries), f"unexpected archive content in {file}")
            for path, expected in entries.items():
                require(sha256(package.read(path)).hexdigest() == expected, f"changed archive entry {path}")
        index[key] = dict(file=name, sha256=builder._sha(file), size=file.stat().st_size)
    pending.rename(output)
    return index


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kit", action="append", nargs=2, required=True, metavar=("FOLDER", "KIT_PIN"))
    parser.add_argument("--app", action="append", nargs=2, required=True, metavar=("PACKAGE", "RECEIPT_PIN"))
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--archive", type=Path, help="write verified deployment ZIPs to a new directory")
    args = parser.parse_args()
    roots = [args.project, *(Path(folder) for folder, _ in args.kit + args.app)]
    for path in (args.out, args.archive):
        if path is not None:
            require(not path.exists() and path.parent.is_dir(), f"expected a new output in an existing directory: {path}")
            require(all(not path.resolve().is_relative_to(root.resolve()) for root in roots), "output inside inputs")
    if args.archive is not None:
        require(args.archive.resolve() != args.out.resolve(), "overlapping output names")
    report = audit(args.kit, args.app, args.project)
    if args.archive is not None:
        report["archives"] = archive(report, args.app, args.archive)
    with args.out.open("xb") as stream:
        stream.write(builder._canonical(report) + b"\n")
    print(json.dumps({"sha256": builder._sha(args.out), "builds": len(report["builds"]), "execution": "not_run"}))
