"""Archive a verified authoring kit, two original projects and their exported check sessions."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
import zipfile


REPO = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(REPO), str(REPO / "tools/asset_baker"), str(REPO / "tools/binding_generator")]
try:
    from sdk.packaging.authoring import package
    from nova_baker import ref_delivery as delivery
    from nova_baker.registry import canonical, digest, document
    from project_build import LIBS, SDK_LIBS
finally:
    del sys.path[:3]


KIT = "NovaAuthoring"
CLIENT = {f"client/{name}.dll" for name in (*LIBS, "SceneClient")} | {
    "client/SceneClient.deps.json", "client/SceneClient.runtimeconfig.json"}
CHECK = CLIENT | {"delivery/catalog.json", "delivery/startup.pack", "session.json"}
SCHEMA = "nova.authoring.release.v1"


def _require(ok, path, reason):
    if not ok:
        raise ValueError(f"{path}: {reason}")


def _entries(folder):
    package._check_path(folder, directory=True)
    seen = set()
    for path in sorted(folder.iterdir()):
        key = path.name.casefold()
        _require(key not in seen and not key.endswith((".", " "))
                 and not re.search(r'[<>:"/\\|?*\x00-\x1f]', key)
                 and not re.fullmatch(r"con|prn|aux|nul|com[1-9]|lpt[1-9]", key.partition(".")[0]),
                 path, "ambiguous archive name")
        seen.add(key)
        yield path
    _require(seen, folder, "empty directory")


def _tree(root):
    files = {}
    pending = [root]
    while pending:
        for entry in _entries(pending.pop()):
            if package._check_path(entry, directory=None):
                pending.append(entry)
            else:
                files[entry.relative_to(root).as_posix()] = entry.read_bytes()
    return files


def _hashes(files):
    return {name: digest(data) for name, data in files.items()}


def _receipt(checks, name, raw, pin, profile):
    # The separate CLI receipt, not an address embedded in it, supplies the
    # session pin. Absolute paths can change when the input tree is relocated.
    path = checks / (name + ".json")
    package._check_path(path)
    data = path.read_bytes()
    receipt = document(data, str(path))
    _require(receipt.get("ok") is True and digest(raw) == receipt.get("pin"), path, "session pin mismatch")
    session = document(raw, name + "/session.json")
    keys = {"namespace", "digest", "profile", "installPin", "buildPin"}
    if profile == "pack":
        keys.update(("buildId", "contentRevision"))
    _require(session.keys() == keys | {"schema", "files"} and session["schema"] == "nova.scene.client.v1"
             and session["profile"] == profile and session["installPin"] == pin
             and all(receipt.get(key) == session[key] for key in keys)
             and all(delivery._pin(session[key]) for key in keys - {"namespace", "profile"}),
             path, "session identity mismatch")
    return session, digest(data)


def _content(name, check, session):
    raw = check["delivery/catalog.json"]
    catalog = document(raw, name + "/delivery/catalog.json")
    pack = check["delivery/startup.pack"]
    binding = bytes.fromhex(digest(canonical({k: v for k, v in catalog.items() if k not in ("packs", "binding")})))
    _require(catalog.get("schema") == "nova.ref.delivery" and catalog.get("profile") == "shipping"
             and catalog.get("version") == 1 and catalog.get("abi") == 1 and catalog.get("target") == "windows"
             and catalog.get("namespace") == session["namespace"] and catalog.get("buildId") == session["buildId"]
             and digest(raw) == session["contentRevision"] and catalog.get("binding") == binding.hex()
             and catalog.get("packs") == {"startup": {"size": len(pack), "sha256": digest(pack)}}
             and pack.startswith(delivery.HEADER.pack(b"RFP1", 1, binding)), name, "delivery identity mismatch")

    # Every byte after the header must belong to a declared, hashed block.
    end = delivery.HEADER.size

    def take(block):
        nonlocal end
        size = block["size"]
        _require(block["offset"] == end and type(size) is int and 0 < size <= len(pack) - end,
                 name, "invalid startup.pack block")
        data = pack[end:end + size]
        end += size
        _require(digest(data) == block["sha256"], name, "startup.pack block digest mismatch")
        return data

    types = take(catalog["declarations"])
    _require(digest(types) == session["digest"], name, "declaration digest mismatch")
    for guid, row in sorted(catalog["assets"].items()):
        asset = document(take(row["document"]), name + "/" + guid)
        _require(asset["guid"] == guid and asset["type"] == row["type"] and row["pack"] == "startup",
                 name, "wrong packed asset")
    _require(end == len(pack), name, "unlisted startup.pack bytes")
    return catalog, types


def _original(name, files, catalog, types):
    scripts = {key[6:]: digest(data) for key, data in files.items() if re.fullmatch("Types/[^/]+[.]cs", key)}
    assets = [key for key in files if re.fullmatch("Assets/[^/]+[.]json", key)]
    _require(len(files) == 5 and len(scripts) == 1 and len(assets) == 2
             and {delivery.PROJECT, delivery.HISTORY} <= files.keys(), name, "expected five original project files")
    manifest = document(files[delivery.PROJECT], name + "/" + delivery.PROJECT)
    _require(manifest.keys() == {"namespace", "assetRoots", "identityFiles", "groups"}
             and manifest["namespace"] == name.lower() == catalog["namespace"]
             and manifest["assetRoots"] == ["Assets"] and manifest["identityFiles"] == [delivery.HISTORY],
             name, "original project identity mismatch")
    # The check session can contain edited placements. Validate original
    # values with its actual declarations, retaining the original source bytes.
    manifest["declarations"] = dict(path="types.json", version=catalog["declarations"]["version"], sha256=digest(types))
    graph, docs = delivery._validate(manifest, {**files, "types.json": types}, digest(types))
    roots, _ = delivery._groups(manifest, graph)
    _require(roots == catalog["groups"] and docs.keys() == catalog["assets"].keys()
             and {d.value["type"] for d in docs.values()} == {"Scene", "Prefab"}, name, "wrong assets or roots")
    for guid, doc in docs.items():
        row = catalog["assets"][guid]
        _require(row["type"] == doc.value["type"] and graph.identities.keys.get(row["key"]) == guid,
                 name, f"asset identity mismatch for {guid}")
    return scripts


def _session(checks, name, source, check, installation, kit):
    label = name + "-Check"
    _require(check.keys() == CHECK, label, f"missing or unexpected check files {sorted(check.keys() ^ CHECK)}")
    pin = installation["installPin"]
    session, receipt = _receipt(checks, label, check["session.json"], pin, "pack")
    _require(session["files"].keys() == {"client", "delivery"}, label, "unexpected session scope")
    for group in ("client", "delivery"):
        actual = {key.split("/", 1)[1]: digest(raw) for key, raw in check.items() if key.startswith(group + "/")}
        package._match(label + "/" + group, actual, session["files"][group])
    for lib in SDK_LIBS:
        _require(check[f"client/{lib}.dll"] == kit[f"ProjectSDK/{lib}.dll"], label, f"foreign {lib}.dll")
    _require(session["buildId"] == digest(check["client/Game.Factory.dll"]), label, "factory buildId mismatch")
    catalog, types = _content(label, check, session)
    scripts = _original(name, source, catalog, types)
    record = {key: value for key, value in session.items() if key not in ("schema", "files")}
    record.update(pin=digest(check["session.json"]), receiptSha256=receipt)

    # Check the source code and type DLL against the open receipt. Neither
    # the editable workspace nor its journal ships.
    package._check_path(checks / name, directory=True)
    path = checks / name / "session.json"
    package._check_path(path)
    original = path.read_bytes()
    preview, preview_receipt = _receipt(checks, name, original, pin, "preview")
    _require(preview["namespace"] == session["namespace"] and preview["digest"] == session["digest"]
             and preview["files"]["client"]["Game.Types.dll"] == session["files"]["client"]["Game.Types.dll"],
             name, "source and check sessions disagree")
    package._match(name + "/Types", scripts, preview["files"]["code"])
    record.update(previewPin=digest(original), previewReceiptSha256=preview_receipt)
    return record


def _capture(kit, kit_pin, sources, checks):
    installation = package.verify(kit, kit_pin)
    trees = {KIT: _tree(kit)}
    sessions = {}
    for source in _entries(sources):
        name = source.name
        label = name + "-Check"
        _require(re.fullmatch("[A-Za-z][A-Za-z0-9_-]*", name) and name.casefold() != KIT.casefold()
                 and not name.casefold().endswith("-check"), source, "invalid project name")
        trees[name] = _tree(source)
        trees[label] = _tree(checks / label)
        sessions[label] = _session(checks, name, trees[name], trees[label], installation, trees[KIT])
    _require(len(sessions) == 2, sources, "expected two independent projects")
    return installation, trees, sessions


def _write_zip(work, stage, name, files):
    path = stage / (name + ".zip")
    members = [name + "/" + key for key in sorted(files)]
    with zipfile.ZipFile(path, "x") as bundle:
        for member, key in zip(members, sorted(files)):
            info = zipfile.ZipInfo(member, (1980, 1, 1, 0, 0, 0))
            info.create_system = 3
            info.external_attr = (stat.S_IFREG | 0o644) << 16
            bundle.writestr(info, files[key], compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
    with zipfile.ZipFile(path) as bundle:
        _require(bundle.namelist() == members, path, "wrong ZIP layout")
        bundle.extractall(work)
    _require(_tree(work / name) == files, path, "ZIP round trip changed the inputs")
    raw = path.read_bytes()
    return dict(sha256=digest(raw), bytes=len(raw), files=_hashes(files))


def _doctor(root, installation):
    pin = installation["installPin"]
    package.verify(root, pin)
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", root / "nova.py", "--install-pin", pin, "doctor"]
    run = subprocess.run(command, cwd=root, stdin=subprocess.DEVNULL, capture_output=True, timeout=90)
    _require(run.returncode == 0 and document(run.stdout, "doctor") == installation, root,
             "extracted kit failed doctor")
    package.verify(root, pin)


def archive(kit: Path, kit_pin: str, sources: Path, checks: Path, out: Path) -> dict:
    _require(delivery._pin(kit_pin), kit, "expected an installation SHA-256")
    roots = tuple(package._outside(path) for path in (kit, sources, checks))
    kit, sources, checks = roots
    for root in roots:
        package._check_path(root, directory=True)
        _require(sum(root.is_relative_to(p) for p in roots) == 1, root, "overlapping inputs")
    dest = package._outside(out)
    _require(not os.path.lexists(dest) and not any(dest.is_relative_to(p) for p in (*roots, REPO)),
             dest, "expected a fresh destination outside the checkout and inputs")
    installation, trees, sessions = _capture(kit, kit_pin, sources, checks)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as scratch:
        stage = Path(scratch) / "release"
        stage.mkdir()
        work = Path(scratch) / "extracted"
        entries = {name + ".zip": _write_zip(work, stage, name, files) for name, files in sorted(trees.items())}
        _doctor(work / KIT, installation)
        metadata = {key: installation[key] for key in ("installPin", "projectPin", "editPin")}
        release = dict(schema=SCHEMA, archives=entries, sessions=sessions, **metadata)
        raw = package._canonical(release)
        (stage / "release.json").write_bytes(raw)
        _require(_capture(kit, kit_pin, sources, checks) == (installation, trees, sessions),
                 dest, "input changed during archiving")
        package._check_tree(stage, {**{k: v["sha256"] for k, v in entries.items()}, "release.json": digest(raw)})
        _require(package._outside(out) == dest and not os.path.lexists(dest), dest, "destination changed")
        stage.rename(dest)
    return dict(ok=True, releasePin=digest(raw), archives={k: v["sha256"] for k, v in entries.items()},
                sessions=sessions, **metadata)


def main(argv=None):
    parser = package.Parser(description=__doc__, allow_abbrev=False)
    for name in ("kit", "kit-pin", "sources", "checks", "out"):
        parser.add_argument("--" + name, type=str if name == "kit-pin" else Path, required=True, action=package.Once)
    try:
        result = archive(**vars(parser.parse_args(argv)))
    except (OSError, ValueError, TypeError, KeyError, AttributeError, RecursionError,
            zipfile.BadZipFile, subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, error=dict(code="archive_failed", reason=str(error)))))
        return 2
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
