"""Build one structured project's declarations and matching readers, or verify a prior build."""
from __future__ import annotations

import argparse
from decimal import InvalidOperation
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SCHEMA = "nova.project.types.v1"
MANIFEST = "nova.project.json"
SOURCE_TREE = (ROOT / "engine/asset/preview/install.py").is_file()

if __name__ == "__main__":
    sys.dont_write_bytecode = True
    sys.path[:0] = [str(HERE), str(HERE.parent / "asset_baker")]
try:
    import project_build as compiler
    import library_metadata as lib
    from project_build import Failure
except (ImportError, OSError, SyntaxError) as error:
    if __name__ != "__main__":
        raise
    print(json.dumps(dict(ok=False, error=dict(code="invalid_tool", reason=str(error)))))
    raise SystemExit(2) from error


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Failure("invalid_arguments", message)


class Once(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if hasattr(namespace, self.dest):
            parser.error(f"Specify {option_string} only once")
        setattr(namespace, self.dest, values)


def _parse(argv):
    parser = Parser(description=__doc__, allow_abbrev=False, argument_default=argparse.SUPPRESS)
    for name in ("project", "sdk", "dotnet", "out", "extractor", "verify"):
        parser.add_argument("--" + name, type=Path, action=Once)
    parser.add_argument("--profile", choices=("preview", "pack"), action=Once)
    parser.add_argument("--pin", help="Expected SHA-256 of build.json for --verify", action=Once)
    parser.add_argument("--sdk-pin", help="Expected installation SHA-256 for --sdk", action=Once)
    args = vars(parser.parse_args(argv))
    if "verify" in args:
        if args.keys() - {"verify", "pin"}:
            parser.error("Use --verify <build> [--pin <SHA-256>] alone")
    elif "pin" in args or not {"project", "sdk", "dotnet", "out", "profile"} <= args.keys():
        parser.error("Expected --project --sdk --dotnet --out --profile [--extractor] [--sdk-pin]")
    return args


def _hash(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def _inventory(root):
    """Inspect actual directory entries. Never resolve file names supplied by a receipt."""
    files = {}
    pending = [root]
    while pending:
        directory = pending.pop()
        names = set()
        for path in sorted(directory.iterdir()):
            info = path.lstat()
            key = path.name.casefold()
            if (key in names or stat.S_ISLNK(info.st_mode)
                    or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
                raise Failure("invalid_path", path)
            names.add(key)
            if stat.S_ISDIR(info.st_mode):
                pending.append(path)
            elif stat.S_ISREG(info.st_mode):
                files[path.relative_to(root).as_posix()] = _hash(path)
            else:
                raise Failure("invalid_path", path)
    return files


def _match(actual, expected, code):
    if not isinstance(expected, dict):
        raise Failure(code, "Missing file inventory")
    for name in sorted(actual.keys() | expected.keys()):
        if name not in actual or actual[name] != expected.get(name):
            raise Failure(code, name)


def _sdk(sdk, pin):
    from project_sdk import verify
    try:
        # A source checkout can also consume exactly the two framework DLLs.
        # Never repair a partial installation with sources from the checkout.
        libraries = {n + ".dll" for n in compiler.SDK_LIBS}
        if SOURCE_TREE and pin is None and {f.name for f in sdk.iterdir()} == libraries:
            files = _inventory(sdk)
            if files.keys() == libraries:
                return lib.checksum(lib.canonical(files)), False
        info = verify(sdk, pin)
        if not SOURCE_TREE and sdk != ROOT:
            verify(ROOT, info["installPin"])
        return info["installPin"], True
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise Failure("invalid_sdk", error) from error


def _history(project):
    """When rebuilding a generated project, use its pinned field and retirement history."""
    from nova_baker.source_json import parse
    from type_catalog import Catalog
    manifest = parse((project / MANIFEST).read_bytes()).value
    previous = project / "types.json"
    if "declarations" not in manifest and not previous.exists():
        return (), 1
    pin = manifest.get("declarations")
    if (not isinstance(pin, dict) or pin.keys() != {"path", "version", "sha256"}
            or pin["path"] != previous.name or not previous.is_file()):
        raise Failure("invalid_declarations", "Expected matching declarations and types.json")
    Catalog.from_bytes(previous.read_bytes(), digest=pin["sha256"], version=pin["version"])
    return (previous,), pin["version"]


def _manifest(project, declaration):
    from nova_baker.source_json import parse
    path = project / MANIFEST
    doc = parse(path.read_bytes())
    raw = lib.canonical(declaration).strip().encode("utf-8")
    if "declarations" in doc.value:
        data = doc.replace(("declarations",), raw).raw
    elif doc.value:
        end = doc.spans[(next(reversed(doc.value)),)][1]
        data = doc.raw[:end] + b',\n  "declarations": ' + raw + doc.raw[end:]
    else:
        raise Failure("invalid_project", MANIFEST)
    path.write_bytes(data)


def _single_components(catalog, rules):
    names = {item["managedType"]: item["name"] for item in catalog["types"]}
    if (not isinstance(rules, dict) or rules.keys() != names.keys()
            or any(type(value) is not bool for value in rules.values())):
        raise Failure("invalid_component_rules", "Expected one multiplicity rule for every declared type")
    return {names[symbol]: symbol for symbol, multiple in rules.items() if not multiple}


def _check_components(graph, singles):
    # Each definition node creates a distinct object on every placement. Never merge
    # local IDs from different assets, or component lists from parent/child nodes.
    for guid, asset in graph.assets.items():
        seen = set()
        for entry in asset.entries.values():
            if entry.kind != "component":
                continue
            path = entry.path + ("type",)
            symbol = singles.get(asset.at(path))
            if symbol is None:
                continue
            key = (entry.parent, symbol)
            if key in seen:
                file = graph.identities.paths[guid]
                pointer = "/" + "/".join(map(str, path))
                raise Failure("duplicate_component_type", f"{file}{pointer}: duplicate {symbol} on node {entry.parent}",
                              file=file, path=pointer, offset=asset.document.spans[path][0])
            seen.add(key)


def _validate(project, digest, singles=None):
    # Exercise the same strict input, type resolution and group checks as delivery,
    # without baking any content during an ordinary declaration build.
    from nova_baker import ref_delivery
    manifest, files = ref_delivery._capture(project)
    if manifest["declarations"]["path"] != "types.json":
        raise Failure("invalid_declarations", MANIFEST)
    graph, _ = ref_delivery._validate(manifest, files, digest)
    if singles:
        _check_components(graph, singles)
    ref_delivery._groups(manifest, graph)
    return manifest["namespace"]


def _generate(work, managed, sources, rules):
    from declared_types import export
    from factory_bindings import generate
    candidate = work / "candidate"
    gen = candidate / "generated"
    history, version = _history(candidate / "project")
    try:
        digest = export(gen, managed=[managed], history=history, version=version)
        raw = (gen / "types.json").read_bytes()
        catalog = json.loads(raw)
    except (ValueError, InvalidOperation) as error:
        reason = str(error).replace(str(managed), ", ".join(sources))
        raise Failure("catalog_failed", reason) from error
    try:
        code = generate(catalog, digest)
        if not code:
            raise ValueError("Missing ProjectFactory.g.cs")
        (gen / "ProjectFactory.g.cs").write_bytes(code.encode("utf-8"))
    except ValueError as error:
        raise Failure("factory_failed", error) from error
    (candidate / "types.json").write_bytes(raw)
    (candidate / "project/types.json").write_bytes(raw)
    _manifest(candidate / "project", dict(version=catalog["version"], path="types.json", sha256=digest))
    return digest, _single_components(catalog, lib.read(rules))


def verify(root, pin=None):
    """Check a sealed snapshot. Supply the original receipt pin to establish its identity."""
    root = root.resolve(strict=True)
    files = _inventory(root)
    receipt = root / "build.json"
    actual = files.pop("build.json", None)
    if not actual or (pin is not None and pin != actual):
        raise Failure("receipt_mismatch", receipt)
    raw = receipt.read_bytes()
    if sha256(raw).hexdigest() != actual:
        raise Failure("receipt_mismatch", receipt)
    info = json.loads(raw.decode("utf-8"), object_pairs_hook=lib.unique_object, parse_constant=lib.reject_constant)
    keys = {"schema", "dotnet", "extractor", "sdkPin", "namespace", "profile", "digest", "project", "files"}
    if (not isinstance(info, dict) or info.keys() != keys or info["schema"] != SCHEMA
            or info["profile"] not in ("preview", "pack") or info["dotnet"] != compiler.TARGET_SDK
            or not re.fullmatch(r"1[01]\.0\.[0-9]+", str(info["extractor"]))
            or not re.fullmatch(r"[0-9a-f]{64}", str(info["sdkPin"]))
            or not isinstance(info["project"], dict) or MANIFEST not in info["project"]
            or not any(p.startswith("Types/") and p.endswith(".cs") for p in info["project"])):
        raise Failure("invalid_receipt", receipt)
    _match(files, info.get("files"), "file_mismatch")
    required = {"bin/" + name + ".dll" for name in compiler.LIBS}
    binaries = {name for name in files if name.startswith("bin/")}
    if binaries != required:
        raise Failure("binary_mismatch", sorted(binaries ^ required))
    required.update({"generated/ProjectFactory.g.cs", "generated/Nova.Types.g.cs",
                     "generated/nova_types.hpp", "generated/types.json", "types.json", "project/types.json"})
    required.update("project/" + name for name in info["project"])
    if files.keys() != required:
        raise Failure("file_mismatch", sorted(required ^ files.keys()))
    for name, expected in info["project"].items():
        if name not in (MANIFEST, "types.json") and files["project/" + name] != expected:
            raise Failure("source_changed", name)
    digest = info["digest"]
    for name in ("types.json", "project/types.json", "generated/types.json"):
        if files.get(name) != digest:
            raise Failure("catalog_digest_mismatch", name)
    if _validate(root / "project", digest) != info["namespace"]:
        raise Failure("project_mismatch", MANIFEST)
    return dict(out=str(root), pin=actual, **{k: info[k] for k in
                ("namespace", "profile", "digest", "dotnet", "extractor", "sdkPin")})


def build(project, sdk, dotnet, out, profile, extractor=None, sdk_pin=None):
    if os.path.lexists(out):
        raise Failure("output_exists", out)
    project, sdk = project.resolve(strict=True), sdk.resolve(strict=True)
    dotnet, extractor = dotnet.resolve(), (extractor or dotnet).resolve()
    out = out.resolve()
    if any(out.is_relative_to(p) for p in (ROOT, project, sdk, dotnet.parent, extractor.parent)):
        raise Failure("output_overlap", out)
    for parent in out.parents:
        if any((parent / name).is_file() for name in (MANIFEST, "build.json", "project-sdk.json")):
            raise Failure("output_overlap", parent)
    sdk_digest, installed = _sdk(sdk, sdk_pin)
    inputs = _inventory(project)
    sources = sorted(name for name in inputs if name.startswith("Types/") and name.endswith(".cs"))
    if MANIFEST not in inputs or not sources:
        raise Failure("invalid_project", f"Expected {MANIFEST} and Types/**/*.cs in {project}")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as temp:
        work = Path(temp)
        candidate = work / "candidate"
        snapshot = candidate / "project"
        shutil.copytree(project, snapshot, symlinks=True, copy_function=shutil.copyfile)
        _match(_inventory(snapshot), inputs, "source_changed")
        compiler.install_packages(work, sdk, installed=installed)
        compile_inputs = ["candidate/project/" + name for name in sources]
        tool_version, managed, rules = compiler.extract(work, extractor, compile_inputs, target=extractor == dotnet)
        digest, singles = _generate(work, managed, sources, rules)
        namespace = _validate(snapshot, digest, singles)
        expected = _inventory(candidate)
        version = compiler.compile_libraries(work, dotnet, profile, digest, compile_inputs)
        files = _inventory(candidate)
        _match({k: v for k, v in files.items() if not k.startswith("bin/")}, expected, "source_changed")
        info = dict(schema=SCHEMA, namespace=namespace, profile=profile, digest=digest, dotnet=version,
                    extractor=tool_version, sdkPin=sdk_digest, project=inputs, files=files)
        data = lib.canonical(info).encode("utf-8")
        (candidate / "build.json").write_bytes(data)
        result = verify(candidate, sha256(data).hexdigest())
        _match(_inventory(project), inputs, "source_changed")
        if _sdk(sdk, sdk_pin) != (sdk_digest, installed):
            raise Failure("sdk_changed", sdk)
        if os.path.lexists(out):
            raise Failure("output_exists", out)
        candidate.rename(out)
        return {**result, "out": str(out)}


def main(argv=None):
    try:
        args = _parse(argv)
        result = verify(args["verify"], args.get("pin")) if "verify" in args else build(**args)
        print(json.dumps(dict(ok=True, **result), sort_keys=True))
        return 0
    except (OSError, ValueError, KeyError, TypeError, AttributeError, ImportError, SyntaxError, InvalidOperation,
            RecursionError, subprocess.TimeoutExpired) as error:
        details = dict(getattr(error, "diagnostic", {}))
        details.setdefault("code", getattr(error, "code", "build_failed"))
        details.setdefault("reason", str(error))
        for key in ("file", "path", "offset"):
            if hasattr(error, key):
                details[key] = getattr(error, key)
        print(json.dumps(dict(ok=False, error=details), default=str))
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
