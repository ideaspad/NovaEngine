"""Read back a pinned V05 desktop deployment. No SDK, extraction or application execution."""
import argparse
from hashlib import file_digest, sha256
import json
from pathlib import Path
import re
import stat
import sys
import zipfile
import zlib


PLATFORMS = {"web": ("webgl2", "index.html"), "windows": ("d3d12", "NovaGame.exe")}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value) is not None


def distinct(pairs):
    obj = {}
    for key, value in pairs:
        require(key not in obj, f"duplicate JSON key {key!r}")
        obj[key] = value
    return obj


def canonical(value):
    return json.dumps(value, sort_keys=True, allow_nan=False, separators=(",", ":")).encode()


def regular(path, directory=False):
    mode = path.lstat()
    require((stat.S_ISDIR if directory else stat.S_ISREG)(mode.st_mode)
            and not (getattr(mode, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT),
            f"unexpected file type: {path}")


def receipt(data, row, project):
    app = json.loads(data, object_pairs_hook=distinct)
    require(app["schema"] == "nova.platform.app.v1" and app["linked"] is True, "expected a linked application")
    inputs = app["inputs"]
    require(app["buildId"] == row["buildId"] == sha256(canonical(inputs)).hexdigest(), "wrong build identity")
    for key in ("target", "profile", "language", "content"):
        require(canonical(row[key]) == canonical(app[key]) == canonical(inputs[key]), f"changed {key}")
    backend, entry = PLATFORMS[row["target"]]
    require((app["backend"], app["entry"]) == (backend, entry) and entry in row["files"], "wrong target entry")
    require(app["files"] == row["files"], "receipt and matrix file lists differ")
    require(inputs["project"] == project and inputs["kit"] == row["kit"]
            and canonical(inputs["tools"]) == canonical(row["tools"]), "changed project, kit or tools")
    require({key.removeprefix("project/"): pin for key, pin in inputs["sources"].items()
             if key.startswith("project/")} == project, "changed project source list")
    require(digest(app["sdkBuildId"]) and app["sdkBuildId"] == app["languageBuildId"]
            == inputs["languageBuildId"], "wrong language SDK")


def members(package, row, project):
    expected = {"receipt.json": row["receipt"]}
    for name, pin in row["files"].items():
        require(not re.search(r"[\\:\x00]", name) and not {"", ".", ".."}.intersection(name.split("/")),
                f"invalid application path {name!r}")
        expected["app/" + name] = pin
    require(len({name.casefold() for name in expected}) == len(expected), "ambiguous application path")
    require(package.namelist() == sorted(expected), "unexpected ZIP members or ordering")
    data = b""
    for info in package.infolist():
        require(info.orig_filename == info.filename and info.create_system == 3
                and stat.S_ISREG(info.external_attr >> 16),
                f"not a regular ZIP member: {info.filename}")
        with package.open(info) as stream:
            if info.filename == "receipt.json":
                data = stream.read()
                actual = sha256(data).hexdigest()
            else:
                actual = file_digest(stream, "sha256").hexdigest()
        require(actual == expected[info.filename], f"changed member {info.filename}")
    receipt(data, row, project)


def archive(folder, key, meta, row, project):
    name = key.replace("/", "-") + ".zip"
    require(meta["file"] == name and type(meta["size"]) is int, f"invalid archive descriptor for {key}")
    path = folder / name
    regular(path)
    with path.open("rb") as source:
        require(source.seek(0, 2) == meta["size"], f"wrong size: {name}")
        source.seek(0)
        require(file_digest(source, "sha256").hexdigest() == meta["sha256"], f"wrong digest: {name}")
        source.seek(0)
        with zipfile.ZipFile(source) as package:
            members(package, row, project)


def readback(report, folder, targets):
    require(report["schema"] == "nova.platform.matrix.v1" and report["execution"] == "not_run",
            "expected a desktop build matrix")
    project = report["project"]
    require({"Game.cs", "project.cpp", "project.h", "native.cpp"} <= project.keys()
            and len({k.casefold() for k in project}) == len(project)
            and all(digest(pin) and name.endswith((".cs", ".cpp", ".h", ".hpp"))
                    and all(re.fullmatch(r"[\w.+ -]+", part) and not part.endswith((" ", "."))
                            for part in name.split("/")) for name, pin in project.items()), "invalid project")
    keys = {f"{t}/{p}/{lang}" for t in targets for p in ("development", "shipping")
            for lang in ("native", "managed")}
    builds, archives = report["builds"], report["archives"]
    require(builds.keys() == archives.keys() == keys, "missing or unexpected variants")
    regular(folder, directory=True)
    require({p.name for p in folder.iterdir()} == {k.replace("/", "-") + ".zip" for k in keys},
            "missing or extra archives")
    kits, contents, tools = {}, {}, {}
    assets = next(iter(builds.values()))["assets"]
    require(assets["p"] and assets["p"].keys() == assets["q"].keys() and assets["p"] != assets["q"],
            "expected two V05 asset states")
    for key in sorted(keys):
        row = builds[key]
        target, profile, language = key.split("/")
        require((row["target"], row["profile"], row["language"]) == (target, profile, language),
                f"wrong variant: {key}")
        require(digest(row["kit"]) and row["kit"] == kits.setdefault(target, row["kit"]),
                f"different kits: {key}")
        require(row["assets"] == assets and row["content"] == contents.setdefault((target, profile), row["content"])
                and row["tools"] == tools.setdefault((target, language), row["tools"]), f"mixed inputs: {key}")
        archive(folder, key, archives[key], row, project)
    return dict(archives=len(keys), files=sum(len(row["files"]) for row in builds.values()),
                bytes=sum(meta["size"] for meta in archives.values()))


def check(matrix, pin, packages=None, targets=("web", "windows")):
    """Check only the archived deployment against an independently supplied matrix digest."""
    require(digest(pin), "expected lowercase SHA-256")
    require(targets and len(set(targets)) == len(targets) and set(targets) <= PLATFORMS.keys(),
            "expected distinct desktop targets")
    try:
        regular(matrix)
        raw = matrix.read_bytes()
        require(sha256(raw).hexdigest() == pin, "matrix digest mismatch")
        report = json.loads(raw, object_pairs_hook=distinct)
        totals = readback(report, packages if packages is not None else matrix.parent / "packages", targets)
    except (OSError, KeyError, TypeError, AttributeError, RuntimeError, zipfile.BadZipFile, zlib.error, EOFError) as error:
        raise ValueError(f"invalid desktop deployment: {error}") from error
    return dict(matrix=pin, targets=sorted(targets), execution="not_run", **totals)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--matrix", type=Path, required=True)
    parser.add_argument("--pin", required=True, help="independently recorded matrix SHA-256")
    parser.add_argument("--packages", type=Path, help="archive directory (default: packages next to matrix)")
    parser.add_argument("--target", choices=PLATFORMS, action="append", help="expected target, default both")
    args = parser.parse_args()
    try:
        result = check(args.matrix, args.pin, args.packages, args.target or tuple(PLATFORMS))
    except ValueError as error:
        print(error, file=sys.stderr)
        return 1
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
