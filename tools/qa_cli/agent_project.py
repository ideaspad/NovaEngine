"""Read one declared project and bind a development observation to its sources.

Installation and build identities come from an authoring receipt or a signed
desktop release. Neither document grants execution or write permissions.
"""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import file_digest, sha256
import json
from pathlib import Path
import stat
import struct

import agent_pick
import agent_protocol as protocol
from agent_protocol import require
from inspect_impact import ADDRESS, revision
from nova_baker import edit_transaction as tx
from nova_baker.asset_impact import _pointer, analyze_source
from nova_baker.ref_delivery import PROJECT, _capture, _groups, _project_root
from nova_baker.registry import MAX_METADATA_BYTES
from nova_edit import _index


_CLIENT = {"SceneClient.dll", "SceneClient.deps.json", "SceneClient.runtimeconfig.json"}


@dataclass(frozen=True)
class _ReadOnly:
    root: Path
    files: dict
    digest = None

    @property
    def versions(self):
        return {"files": {k: {"sha256": sha256(v).hexdigest()} for k, v in self.files.items()}}


def _snapshot(project):
    """Prefer identity-aware S2 snapshots. Never synthesize a writable revision."""
    root = Path(project).absolute()
    try:
        return tx.snapshot(root)
    except tx.TransactionError as error:
        if error.code not in ("windows_unavailable", "identity_unavailable", "usn_unavailable"):
            raise
    root = _project_root(root)
    _, files = _capture(root)
    _capture(root, expected=files)
    return _ReadOnly(root, files)


snapshot = _snapshot


def _inventory(root, expected):
    # Walk the actual inputs. A receipt entry is a comparison key, never a path.
    require(type(expected) is dict and expected, "invalid_inventory", root)
    pending, seen = [root], set()
    while pending:
        path = pending.pop()
        info = path.lstat()
        require(not stat.S_ISLNK(info.st_mode) and not (
            getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT), "unsafe_link", path)
        if stat.S_ISDIR(info.st_mode):
            pending.extend(path.iterdir())
            continue
        name = path.relative_to(root).as_posix()
        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and name in expected,
                "session_file_mismatch", path)
        with path.open("rb") as stream:
            require(file_digest(stream, "sha256").hexdigest() == expected[name], "session_file_mismatch", path)
        seen.add(name)
    require(seen == expected.keys(), "session_file_mismatch", root)


def _session(snap, index):
    """Join only the preview receipt immediately beside its own project/."""
    if snap.root.name.casefold() != "project":
        return {}, None
    folder = snap.root.parent
    binding = snap.versions.get("binding", {}).get("../session.json")
    if not binding and not any(p.name.casefold() in {"client", "session.json"} for p in folder.iterdir()):
        return {}, None
    path = folder / "session.json"
    require(binding or snap.digest is None, "stale", path)
    record, pin = protocol.read_json(path, pin=binding and binding["sha256"], limit=MAX_METADATA_BYTES)
    require(record.get("schema") == "nova.scene.client.v1" and record.get("profile") == "preview"
            and record.get("namespace") == index["namespace"]
            and record.get("digest") == index["declarations"]["sha256"]
            and index["declarations"]["path"] == "types.json", "session_mismatch", path)
    for key in ("installPin", "buildPin"):
        require(protocol.digest(record.get(key)) and record[key] != "0" * 64, "invalid_version", key)
    files = record.get("files")
    require(type(files) is dict and files.keys() == {"client", "code"}, "session_mismatch", path)
    require(type(files["client"]) is dict and _CLIENT <= files["client"].keys(), "session_mismatch", path)
    _inventory(folder / "client", files["client"])
    _inventory(snap.root / "Types", files["code"])
    return record, pin


def describe(snapshot, *, manifest_pin=None):
    """Return the exact editor inventory with project and build provenance."""
    result = _index(snapshot)
    if snapshot.root.name.casefold() == "project":
        names = {item.name.casefold() for item in snapshot.root.parent.iterdir()}
        if names & {"application.json", "nova.desktop.dll", "business"}:
            import agent_desktop

            binding = agent_desktop.describe(snapshot, result, manifest_pin)
            return dict(result, project=str(snapshot.root), contentRevision=revision(snapshot.files),
                        sourceRevision=snapshot.digest, **binding)
    require(manifest_pin is None, "desktop_required", snapshot.root)
    session, pin = _session(snapshot, result)
    return dict(result, project=str(snapshot.root), sessionPin=pin,
                sdkId=session.get("installPin"), buildId=session.get("buildPin"),
                contentRevision=revision(snapshot.files), sourceRevision=snapshot.digest,
                client=session.get("files", {}).get("client", {}))


def _fields(snap):
    """Resolve an instance list against a single validated graph, including aliases."""
    graph = tx.graph(snap)
    config = json.loads(snap.files[PROJECT])
    groups, _ = _groups(config, graph)
    roots = {guid for group in groups.values() for guid in group}
    types = json.loads(snap.files[config["declarations"]["path"]])["types"]
    catalog = {(t["guid"], f["stableId"]): f for t in types for f in t["fields"]}

    def resolve(address):
        require(type(address) is dict and address.keys() == set(ADDRESS)
                and all(type(address[k]) is str for k in ADDRESS if k != "placements")
                and type(address["placements"]) is list
                and all(type(p) is str for p in address["placements"]), "invalid_address", "address")
        root = address["rootGuid"]
        require(root in roots and root in graph.assets, "undeclared_root", root)
        hit = graph.resolve(root, address["placements"], address["node"], address["component"], address["field"])
        require((hit.type_guid, hit.stable_id) == (address["typeGuid"], address["stableId"]),
                "field_identity_mismatch", "address")
        field = catalog[hit.type_guid, hit.stable_id]
        require("read" in field["permissions"], "read_denied", hit.name)
        # REF's authored layers start at the supplied field or its fallback.
        # The managed client always shows the declaration first if it exists.
        layers = []
        if field["defaultText"] is not None:
            layers.append(dict(layer="default", value=json.loads(field["defaultText"]), sourceName=None,
                               file="catalog:" + config["declarations"]["sha256"],
                               path=f"/types/{hit.type_guid}/fields/{hit.stable_id}/defaultText"))
        for layer in hit.layers:
            if layer.layer == "default":
                continue
            loc = layer.location
            name = loc.path[-1] if layer.layer == "field" else graph.assets[loc.guid].at(loc.path[:-1] + ("field",))
            value = float(layer.value) if field["type"] == "float32" else layer.value
            layers.append(dict(layer=layer.layer, value=value, sourceName=name,
                               file=loc.file, path=_pointer(loc.path)))
        return field, layers, hit.runtime

    return resolve


def inspect(snapshot, address):
    """Show declaration, authored chain and source impact without granting edits."""
    field, layers, _ = _fields(snapshot)(address)
    return dict(address=address, declaration=field, layers=layers, source=analyze_source(snapshot.files, address))


def _same_value(value, expected, kind, *, runtime=False):
    if kind == "float32":
        if type(value) not in (int, float):
            return False
        try:
            # Runtime JSON may use the shortest decimal round-tripping to a
            # managed Single. Authored numbers still compare before rounding.
            return (struct.pack("<f", value) == struct.pack("<f", expected)
                    if runtime else value == expected)
        except (OverflowError, struct.error):
            return False
    return type(value) is type(expected) and value == expected


def validate_instances(snapshot, rows):
    """Check visible source layers. Runtime masks are observable, never write grants."""
    resolve = _fields(snapshot)
    for i, item in enumerate(rows):
        require(type(item) is dict, "invalid_instance", f"instances[{i}]")
        if item.get("address") is None:
            continue
        where = f"instances[{i}]"
        field, expected, runtime = resolve(item["address"])
        layers = item.get("layers")
        require(type(layers) is list and len(layers) == len(expected), "layer_mismatch", where)
        for j, (given, actual) in enumerate(zip(layers, expected)):
            require(type(given) is dict and {"layer", "value"} <= given.keys() <= actual.keys()
                    and all(given[k] == actual[k] for k in given if k != "value")
                    and _same_value(given["value"], actual["value"], field["type"]),
                    "layer_mismatch", f"{where}.layers[{j}]")
        if item.get("runtimeOverride") is not True and item.get("dynamic") is not True:
            require(_same_value(item.get("runtime"), runtime, field["type"], runtime=True),
                    "runtime_mismatch", where)


def discover(project, observation=None, *, snapshot=None, manifest_pin=None):
    """Expose verified facts only. A capture, including its text, grants no authority."""
    snap = snapshot if snapshot is not None else _snapshot(project)
    require(Path(project).absolute() == snap.root, "project_mismatch", project)
    result = describe(snap, manifest_pin=manifest_pin)
    mode = protocol.mode(observation)
    presented = mode == "presented"
    result.update(mode=mode, hostBound=False, instances=[], instancesComplete=False, viewports=[],
                  unavailableViewports=[],
                  capabilities=dict(inspect=True, instances=observation is not None, screen=presented, select=False),
                  permissions=dict(read=True, drive=False, writeSource=False, build=False, publish=False))
    if observation is None:
        return result
    agent_pick.validate(observation)
    for key in protocol.VERSIONS:
        require(observation[key] == result[key], "version_mismatch", key)
    host = observation["host"]
    client = result["client"]
    name = host["assembly"]
    if "desktop" in result:
        desktop = result["desktop"]
        expected = desktop["host"]
        require(all(host.get(k) == v for k, v in expected.items()), "host_mismatch", name)
        result["hostBound"] = desktop["manifestPinned"]
    elif name.casefold() in {key.casefold() for key in client}:
        require(client.get(name) == host["sha256"], "host_mismatch", name)
        # A matching dependency DLL is not the executable entry point.
        result["hostBound"] = name == "SceneClient.dll"
    validate_instances(snap, observation["instances"])
    result.update({k: observation[k] for k in (*protocol.IDENTITY, "host")})
    result["instances"] = observation["instances"]
    result["instancesComplete"] = observation.get("instancesComplete", False)
    # Discover and point selection must agree on a unique, same-generation
    # receipt. Never choose the first of two conflicting submissions.
    names = dict.fromkeys(f["viewport"] for f in observation["frames"]
                          if type(f.get("viewport")) is str and f["viewport"])
    for viewport in names:
        frame, reasons = agent_pick.latest(observation, viewport)
        if frame is None:
            result["unavailableViewports"].append(dict(viewport=viewport, reasons=reasons))
        else:
            result["viewports"].append({k: frame[k] for k in ("viewport", "frame", "submission", "bounds")})
    result["capabilities"]["select"] = bool(result["viewports"])
    return result
