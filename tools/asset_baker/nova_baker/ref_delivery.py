"""REF JSON delivery. Put tools/asset_baker and tools/binding_generator on PYTHONPATH.

Only delivery/ goes to the consumer. Keep receipt.json and sources.json separate,
together with the matching source snapshot.
"""
import argparse
from collections import defaultdict
import hashlib
from pathlib import Path
import re
import stat
import struct
import sys
from tempfile import TemporaryDirectory

from type_catalog import Catalog

from .atlas import texture
from .registry import (Asset, CookError, MAX_MANIFEST_BYTES, MAX_METADATA_BYTES, MAX_SOURCE_BYTES,
                       _read_bounded, canonical, digest)
from .source_index import _check_path, _collect, _key, _qualify
from .source_json import SourceError, parse
from .structured_graph import Graph, build_graph


PROJECT, HISTORY = "nova.project.json", "assets.ids.json"
GROUPS = ("startup", "onDemand")
HEADER = struct.Struct("<4sB3x32s")


def _require(ok, field, code="invalid_project", path=PROJECT):
    if not ok:
        raise CookError(code, path=path, field=field)


def _pin(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value) and value != "0" * 64


def _parse(raw, name):
    try:
        return parse(raw)
    except SourceError as error:
        raise CookError(error.code, path=name, field=error.path, offset=error.offset) from error


def _project_root(root):
    """Use the same direct, non-reparse project path for preview and delivery."""
    for parent in (root, *root.parents):
        info = parent.lstat()
        if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise CookError("invalid_path", path=str(parent))
    return root.resolve(strict=True)


def _capture(root, expected=None, *, read=None, directories=None):
    """Freeze only declared inputs. Repeat the inventory before publication."""
    files = {}
    budgets = {False: MAX_SOURCE_BYTES, True: MAX_METADATA_BYTES}

    def take(name, path, meta):
        if not path.is_file():
            raise CookError("missing_input", path=name)
        reader = _read_bounded if read is None else read
        raw = reader(path, budgets[meta], MAX_METADATA_BYTES if meta else MAX_SOURCE_BYTES,
                     "metadata_budget" if meta else "source_budget", name)
        budgets[meta] -= len(raw)
        if expected is not None and expected.get(name) != raw:
            raise CookError("source_changed", path=name)
        files[name] = raw if expected is None else expected[name]
        return raw

    project = _parse(take(PROJECT, _check_path(root, PROJECT), True), PROJECT).value
    required = {"namespace", "assetRoots", "identityFiles", "declarations", "groups"}
    _require(required <= project.keys() <= required | {"application", "host", "modules", "metadata"}, "")
    _require(project["identityFiles"] == [HISTORY], "identityFiles")
    roots = project["assetRoots"]
    _require(isinstance(roots, list) and roots and all(isinstance(r, str) for r in roots), "assetRoots")
    decl = project["declarations"]
    _require(isinstance(decl, dict) and decl.keys() == {"version", "path", "sha256"}, "declarations")
    types = decl["path"]
    _require(isinstance(types, str) and types.endswith(".json"), "declarations.path")
    members, orphan, missing = _collect(root, roots, [HISTORY, types], directories=directories)
    if orphan or missing:
        raise CookError("unpaired_source", orphan=orphan, missing=missing)
    for name in (HISTORY, types):
        take(name, _check_path(root, name), True)
    for name, path in sorted(members.items()):
        _require(name.endswith((".json", ".png", ".png.meta")), "", "invalid_path", name)
        take(name, path, name.endswith(".meta"))
    if expected is not None and expected.keys() != files.keys():
        raise CookError("source_changed", path=min(expected.keys() - files.keys()))
    return project, files


def _validate(project, files, types_sha256, *, trace=None):
    decl = project["declarations"]
    _require(decl["sha256"] == types_sha256, "declarations.sha256", "catalog_digest_mismatch")
    catalog = Catalog.from_bytes(files[decl["path"]], digest=types_sha256, version=decl["version"])
    sources = {name: raw for name, raw in files.items()
               if name.endswith(".json") and name not in (PROJECT, HISTORY, decl["path"])}
    metadata = {name: raw for name, raw in files.items() if name.endswith(".meta")}
    args = sources, metadata, files[HISTORY], catalog, project["namespace"]
    graph = build_graph(*args) if trace is None else Graph._traced(*args, trace)
    docs = {guid: asset.document for guid, asset in graph.assets.items()}
    for name, raw in metadata.items():
        doc = _parse(raw, name)
        guid = doc.value["guid"]
        docs[guid] = doc
        image = name.removesuffix(".meta")
        # Validate actual PNG dimensions even for a texture outside the exported closure.
        header = texture(Asset(guid, image, "Texture", files[image], (), {}))[:8]
        width, height = struct.unpack_from("<HH", header, 4)
        for i, row in enumerate(doc.value.get("import", {}).get("slices", [])):
            x, y, w, h = row["rect"]
            _require(x + w <= width and y + h <= height, f"import.slices[{i}].rect", "invalid_import", name)
    return graph, docs


def _groups(project, graph):
    names = project["groups"]
    _require(isinstance(names, dict) and {"startup"} <= names.keys() <= set(GROUPS), "groups")
    roots, members, used = {}, {}, set()
    for group in GROUPS:
        values = names.get(group, [])
        _require(isinstance(values, list) and (group != "startup" or values), "groups." + group)
        ids = []
        for i, value in enumerate(values):
            field = f"groups.{group}[{i}]"
            _require(isinstance(value, str), field, "invalid_key")
            try:
                key = _key(value, project["namespace"], field)
            except CookError as exc:
                raise CookError("invalid_key", path=PROJECT, field=field) from exc
            guid = graph.identities.keys.get(key)
            _require(guid is not None, field, "missing_target")
            ids.append(guid)
        _require(len(set(ids)) == len(ids), "groups." + group, "duplicate_root")
        roots[group] = ids
        pending = ids.copy()
        members[group] = []
        while pending:
            guid = pending.pop()
            if guid not in used:
                used.add(guid)
                members[group].append(guid)
                pending.extend(graph.dependencies[guid])
        members[group].sort()
    return roots, members


def _compact(doc):
    """Remove JSON whitespace without round-tripping a number through a float."""
    data = bytearray()

    def emit(value, path):
        if isinstance(value, dict):
            data.extend(b"{")
            for i, (key, child) in enumerate(value.items()):
                if i:
                    data.extend(b",")
                at = path + (key,)
                data.extend(doc.raw[slice(*doc.key_spans[at])])
                data.extend(b":")
                emit(child, at)
            data.extend(b"}")
        elif isinstance(value, list):
            data.extend(b"[")
            for i, child in enumerate(value):
                if i:
                    data.extend(b",")
                emit(child, path + (i,))
            data.extend(b"]")
        else:
            data.extend(doc.raw[slice(*doc.spans[path])])

    emit(doc.value, ())
    return bytes(data)


def _layout(project, files, graph, docs, catalog):
    roots, members = _groups(project, graph)
    catalog.update(namespace=project["namespace"], groups=roots, assets={})
    types = project["declarations"]["path"]
    origins = {"declarations": dict(path=types, sha256=digest(files[types])), "files": {}}
    keys = defaultdict(set)
    for key, guid in graph.identities.keys.items():
        keys[guid].add(key)
    payloads = {}
    for group, ids in members.items():
        if not ids:
            continue
        parts = payloads[group] = []
        offset = HEADER.size

        def append(raw):
            nonlocal offset
            block = dict(offset=offset, size=len(raw), sha256=digest(raw))
            parts.append(raw)
            offset += len(raw)
            return block

        if group == "startup":
            catalog["declarations"] = dict(version=project["declarations"]["version"], **append(files[types]))
        for guid in ids:
            name, doc = graph.identities.paths[guid], docs[guid]
            key = _qualify(doc.value.get("key"), project["namespace"])
            ids_here = (graph.assets[guid].entries if guid in graph.assets else
                        [s["localId"] for s in doc.value.get("import", {}).get("slices", [])])
            row = catalog["assets"][guid] = dict(
                type=doc.value["type"], key=key, aliases=sorted(keys[guid] - {key}), locals=sorted(ids_here),
                dependencies=sorted(graph.dependencies[guid]), pack=group, document=append(_compact(doc)))
            source = origins["files"][guid] = {"document": dict(path=name, sha256=digest(doc.raw))}
            if row["type"] == "Texture":
                image = name.removesuffix(".meta")
                row["image"] = append(files[image])
                source["image"] = dict(path=image, sha256=row["image"]["sha256"])
    return members, payloads, origins


def _write(path, parts):
    checksum = hashlib.sha256()
    with path.open("xb") as stream:
        for part in parts:
            stream.write(part)
            checksum.update(part)
        size = stream.tell()
    return dict(size=size, sha256=checksum.hexdigest())


def _verify(candidate, outputs):
    if set(candidate.rglob("*")) != outputs.keys() | {candidate / "delivery"}:
        raise CookError("delivery_mismatch", path="inventory")
    for path, block in outputs.items():
        if path.is_symlink() or not path.is_file() or path.stat().st_size != block["size"]:
            raise CookError("delivery_mismatch", path=path.name)
        with path.open("rb") as stream:
            if hashlib.file_digest(stream, "sha256").hexdigest() != block["sha256"]:
                raise CookError("delivery_mismatch", path=path.name)


def build_delivery(project: Path, out: Path, *, target: str, build_id: str, abi: int, types_sha256: str) -> dict:
    """Publish a new immutable bundle. The caller owns the destination exclusively."""
    root, out = Path(project).absolute(), Path(out).absolute()
    if out.exists() or out.is_symlink():
        raise FileExistsError(out)
    root, out = _project_root(root), out.resolve()
    _require(not out.is_relative_to(root), "out", "invalid_destination")
    _require(target == "windows", "target", "unsupported_target")
    _require(_pin(build_id) and _pin(types_sha256) and type(abi) is int and 0 < abi < 2**32,
             "compatibility", "invalid_compatibility")
    project, files = _capture(root)
    graph, docs = _validate(project, files, types_sha256)
    identity = dict(buildId=build_id, abi=abi, target=target, profile="shipping")
    catalog = dict(schema="nova.ref.delivery", version=1, **identity)
    members, payloads, origins = _layout(project, files, graph, docs, catalog)
    # Bind even an unchanged on-demand payload to its matching startup revision.
    binding = hashlib.sha256(canonical(catalog)).digest()
    catalog.update(binding=binding.hex(), packs={})
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent, prefix=".ref-") as work:
        candidate = Path(work) / "candidate"
        delivery = candidate / "delivery"
        delivery.mkdir(parents=True)
        outputs = {}
        for group, parts in payloads.items():
            header = HEADER.pack(b"RFP1", GROUPS.index(group) + 1, binding)
            path = delivery / (group + ".pack")
            outputs[path] = catalog["packs"][group] = _write(path, [header, *parts])
        raw = canonical(catalog)
        _require(len(raw) <= MAX_MANIFEST_BYTES, "size", "catalog_limit", "catalog.json")
        _parse(raw, "catalog.json")  # The reader enforces JSON depth, value and path budgets too.
        path = delivery / "catalog.json"
        outputs[path] = _write(path, [raw])
        revision = outputs[path]["sha256"]
        receipt = dict(contentRevision=revision, **identity, **members)
        origins["contentRevision"] = revision
        for name, value in (("receipt.json", receipt), ("sources.json", origins)):
            path = candidate / name
            outputs[path] = _write(path, [canonical(value)])
        _verify(candidate, outputs)
        _capture(root, expected=files)
        if out.exists() or out.is_symlink():
            raise FileExistsError(out)
        candidate.rename(out)
    return receipt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--target", required=True)
    parser.add_argument("--build-id", required=True)
    parser.add_argument("--abi", required=True, type=int)
    parser.add_argument("--types-sha256", required=True)
    try:
        receipt = build_delivery(**vars(parser.parse_args()))
    except (ValueError, OSError) as error:
        print(error, file=sys.stderr)
        return 1
    print(canonical(receipt).decode())
    return 0


if __name__ == "__main__":
    sys.exit(main())
