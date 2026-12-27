"""Read-only suggestions for the two V05 edits supported by the update host.

Paths select local inputs only. No commands or live permissions are sent to a
game. Recheck a saved proposal against the trusted input pair before use.
"""

from collections import deque
from pathlib import Path
import stat
import struct
from tempfile import TemporaryDirectory

from trace_catalog import _freeze, _reparse, _require, load
from nova_baker import atlas
from nova_baker.registry import Asset, CookError, MAX_FILE_BYTES, _read_bounded, canonical, digest
from nova_baker.source_index import scan_project
from nova_builder.library_project import build_project


_TOOLS = Path(__file__).resolve().parents[1]
_BLADE = "c300000000000012"
_GREEN = "c300000000000013"
_MAIN = "c300000000000021"
_PREVIEW = "c300000000000022"
_LAYOUT = "c300000000000023"
_PLACEMENT = "prefabs/layout.json"
_TEXTURE = "art/blade.png"
_FILES = {"nova.project.json", "assets.ids.json", "src/game.cpp", _TEXTURE, _TEXTURE + ".meta",
          "prefabs/main.json", "prefabs/preview.json"}
_EXTRA = {_PLACEMENT, "art/green.png", "art/green.png.meta"}
_DELIVERY = {"catalog.json", "sources.json", "delivery.json", "startup.pack", "onDemand.pack"}
_PIN = ("target", "profile", "abi", "compatibility", "buildId", "contentRevision", "delivery", "sourceMap")


# Retain only hashes, never projects, paths, proposals or user code. The same
# source/target pair is normally checked several times before authorization.
_BUILDS = deque(maxlen=8)


def _generators():
    """Use only the trusted 09 generators, never tools supplied by a project."""
    paths = {"share/NovaModules/generate.py": _TOOLS.parent / "engine/bridges/registration/generate.py",
             "share/NovaMetadata/library_metadata.py": _TOOLS / "binding_generator/library_metadata.py"}
    installed = (_TOOLS / "share").is_dir()
    return {name: (_TOOLS / name if installed else path).read_bytes() for name, path in paths.items()}


def _inventory(root, files):
    _require(isinstance(root, Path) and ".." not in root.parts and not root.drive.startswith("\\\\"),
             "invalid directory")
    root = root.absolute()
    for path in (*reversed(root.parents), root):
        info = path.lstat()
        _require(stat.S_ISDIR(info.st_mode) and not _reparse(info), "invalid directory")
    # Check the closed V05 file set before opening any leaf.
    for folder in ("", *sorted({name.split("/")[0] for name in files if "/" in name})):
        prefix = folder + "/" if folder else ""
        wanted = {name[len(prefix):].partition("/")[0] for name in files if name.startswith(prefix)}
        for item in (root / folder).iterdir():
            _require(item.name in wanted, "unexpected file: " + item.name)
            wanted.remove(item.name)
            info = item.lstat()
            check = stat.S_ISREG if prefix + item.name in files else stat.S_ISDIR
            _require(check(info.st_mode) and not _reparse(info), "invalid path: " + item.name)
        _require(not wanted, "missing input: " + ", ".join(sorted(wanted)))


def _snapshot(project, files):
    _inventory(project, files)
    return {name: _read_bounded(project / name, MAX_FILE_BYTES, MAX_FILE_BYTES, "input_limit", name)
            for name in sorted(files)}


def _hashes(snapshot):
    return {name: digest(raw) for name, raw in snapshot.items()}


def _rebuild(snapshot, tools, target):
    with TemporaryDirectory(prefix="nova-suggestion-") as tmp:
        work = Path(tmp)
        for folder, files in (("project", snapshot), ("tools", tools)):
            for name, raw in files.items():
                path = work / folder / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(raw)
        receipt = build_project(work / "project", work / "out", target=target, tools=work / "tools")
        return receipt["delivery"]["sha256"]


def _read_delivery(directory, target):
    _inventory(directory, _DELIVERY)
    return load(directory, target=target)


def _inspect(project, directory, target, files, tools):
    snapshot = _snapshot(project, files)
    hashes = _hashes(snapshot)
    catalog = _read_delivery(directory, target)
    key = digest(canonical([target, hashes, _hashes(tools)]))
    proof = (key, catalog["delivery"])
    if proof not in _BUILDS:
        _require(_rebuild(snapshot, tools, target) == catalog["delivery"], "project and delivery differ")
        _BUILDS.append(proof)
    index = scan_project(project)
    _require(dict(index.inputs) == {name: sha for name, sha in hashes.items() if name != "src/game.cpp"},
             "source changed")
    info = {key: catalog[key] for key in _PIN}
    info["inputs"] = hashes
    return info, index, catalog["mapping"]["assets"]


def _reference(assets, source, node, field):
    owner = assets[source]
    rows = [r for r in owner["references"] if r["nodeLocalId"] == node
            and r["typeGuid"] == "b500000000000002" and r["stableFieldId"] == field]
    _require(len(rows) == 1, "missing or ambiguous field")
    return {**rows[0], "path": owner["path"], "sha256": owner["sha256"]}


def _image(index, assets, guid, path, key, local, green):
    asset, item = index.assets[guid], assets[guid]
    _require(item["path"] == path and item["type"] == "Texture" and item["key"] == key
             and item["localIds"] == [local] and item["slices"][0]["rect"] == [0, 0, 1, 1], "wrong slice")
    red = bytes((255, 0, 0, 255))
    tip = bytes((0, 255, 0, 255)) if green else red
    pixels = atlas.texture(Asset(guid, path, "Texture", asset.data, (), {}))
    _require(pixels == struct.pack("<4sHH", b"NRG1", 2, 2) + tip + red * 3, "unexpected V05 pixels")


def _references(index, assets, phase):
    """Pair the 08 reverse lookup with the 09 typed declaration at the same stable node."""
    placed = phase in ("P", "Q")
    expected = {_BLADE, _MAIN, _PREVIEW}
    if placed:
        expected.update((_GREEN, _LAYOUT))
    _require(set(index.assets) == set(assets) == expected, "unexpected assets")
    _image(index, assets, _BLADE, _TEXTURE, "game:gear/blade", "7", phase == "B")
    if placed:
        _image(index, assets, _GREEN, "art/green.png", "game:gear/green", "8", True)
    refs = []
    for source, name in ((_MAIN, "main"), (_PREVIEW, "preview")):
        item = _reference(assets, source, "1", "1")
        _require(item["path"] == f"prefabs/{name}.json" and item["target"] == _BLADE
                 and assets[source]["localIds"] == ["1"] and assets[source]["key"] == f"game:unit/{name}"
                 and item["localId"] == "7" and len(assets[source]["references"]) == 1, "template changed")
        refs.append(item)

    guid, local = (_GREEN, "8") if phase == "Q" else (_BLADE, "7")
    if placed:
        _require(assets[_LAYOUT]["path"] == _PLACEMENT and assets[_LAYOUT]["localIds"] == ["10", "20"]
                 and len(assets[_LAYOUT]["references"]) == 3, "unexpected placement")
        for site in ("10", "20"):
            child = _reference(assets, _LAYOUT, site, "2")
            _require(child["target"] == _PREVIEW, "wrong template")
        entry = _reference(assets, _LAYOUT, "20", "1")
        _require(entry["original"] == {"guid": guid, "localId": local}, "wrong placement texture")
        if phase == "Q":
            refs.clear()
        refs.append(entry)
    reverse = {(row.source, row.field) for row in index.references
               if row.target == guid and row.local_id == local}
    _require(reverse == {(item["source"], item["field"]) for item in refs}, "referrer mismatch")
    return refs


def _placement(old, new, assets, refs):
    # Only this project maps the containing node's image to an override on
    # its child. A matching value is not evidence of the winning live layer.
    prior = old.assets[_LAYOUT].metadata
    updated = new.assets[_LAYOUT].metadata
    site = next(node for node in prior["nodes"] if node["localId"] == "20")
    site["image"] = {"guid": _GREEN, "localId": "8"}
    _require(canonical(prior) == canonical(updated), "unrelated placement edit")
    return {"root": _LAYOUT, "asset": _PREVIEW, "node": "1", "sites": ["20"],
            "template": _reference(assets, _PREVIEW, "1", "1"),
            "include": _reference(assets, _LAYOUT, "20", "2"),
            "before": refs["before"][-1], "after": refs["after"][-1]}


def suggest(before_project: Path, before_delivery: Path, after_project: Path, after_delivery: Path,
            *, target: str, transition: str) -> dict:
    """Describe A->B, B->A or P->Q without applying changes or executing game code.

    Both delivery arguments are the directories containing delivery.json.
    The returned immutable JSON value has no runtime identity or authority.
    """
    _require(transition in ("A->B", "B->A", "P->Q"), "unsupported transition")
    _require(target in ("windows", "web"), "unsupported target")
    placed = transition == "P->Q"
    files = _FILES | _EXTRA if placed else _FILES
    path = _PLACEMENT if placed else _TEXTURE
    try:
        tools = _generators()
        before, old, a = _inspect(before_project, before_delivery, target, files, tools)
        after, new, b = _inspect(after_project, after_delivery, target, files, tools)
        _require(before["buildId"] == after["buildId"] and before["compatibility"] == after["compatibility"],
                 "incompatible delivery")
        changed = {name for name in files if before["inputs"][name] != after["inputs"][name]}
        _require(changed == {path} and before["contentRevision"] != after["contentRevision"],
                 "expected a single source change: " + path)
        refs = {"before": _references(old, a, transition[0]), "after": _references(new, b, transition[-1])}
        placement = _placement(old, new, b, refs) if placed else None
        for project, directory, expected in ((before_project, before_delivery, before),
                                              (after_project, after_delivery, after)):
            _require(_hashes(_snapshot(project, files)) == expected["inputs"], "source changed")
            _require(_read_delivery(directory, target)["delivery"] == expected["delivery"], "delivery changed")
        _require(_generators() == tools, "generator changed")
    except (CookError, OSError, KeyError, TypeError, StopIteration) as error:
        raise ValueError("invalid update inputs: " + str(error)) from error

    change = {"path": path, "before": before["inputs"][path], "after": after["inputs"][path]}
    result = {"transition": transition, "target": target, "before": before, "after": after,
              "changes": [change], "referrers": refs, "placement": placement}
    return _freeze({**result, "digest": digest(canonical(result))})


def verify(suggestion: dict, before_project: Path, before_delivery: Path,
           after_project: Path, after_delivery: Path, *, target: str, transition: str) -> dict:
    """Recompute using caller-selected inputs. Never trust paths or a digest supplied by the proposal."""
    expected = suggest(before_project, before_delivery, after_project, after_delivery,
                       target=target, transition=transition)
    try:
        _require(isinstance(suggestion, dict) and canonical(suggestion) == canonical(expected), "stale suggestion")
    except (TypeError, RecursionError) as error:
        raise ValueError("invalid suggestion") from error
    return expected
