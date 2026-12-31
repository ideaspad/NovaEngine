"""RFFLOW-01. Prepare editable sources first. Only pack an existing editor result."""
import argparse
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import re
import stat
import sys
from tempfile import TemporaryDirectory


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
VARIANTS = ("normal", "reordered", "broken", "stale")


def _module(name, file):
    spec = importlib.util.spec_from_file_location(name, file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


cards = _module("counter_cards", HERE.parent / "data/card_fixture.py")


def _require(ok, message):
    if not ok:
        raise ValueError(message)


def _json(value):
    return (json.dumps(value, ensure_ascii=False, allow_nan=False, indent=2) + "\n").encode("utf-8")


def _hashes(files):
    return {name: sha256(raw).hexdigest() for name, raw in sorted(files.items())}


def _inputs(*extra):
    files = (Path(__file__).resolve(), Path(cards.__file__), cards.PNG, *extra)
    return _hashes({path.relative_to(ROOT).as_posix(): path.read_bytes() for path in files})


def _fresh(out, build_id):
    _require(isinstance(build_id, str) and re.fullmatch("[0-9a-f]{64}", build_id) and build_id != "0" * 64,
             "expected the executable SHA-256 as build_id")
    _require(not os.path.lexists(out) and not out.resolve().is_relative_to(ROOT), "use a fresh external directory")
    return out.resolve()


def _scene(variant):
    left = dict(localId="16", name="LeftCard", prefab={"key": "ui/card"})
    right = dict(localId="17", name="RightCard", prefab={"key": "ui/card"})
    if variant == "broken":
        right["prefab"] = {"guid": "c300000000000099"}
    if variant == "stale":
        right["overrides"] = [dict(placements=["4"], node="99", component="11", field="opacity", value=0.5)]
    return _json(dict(schemaVersion=1, guid=cards.SCENE_GUID, key="shop/main", type="Scene",
                      children=[right, left] if variant == "reordered" else [left, right]))


def _sources(types):
    # The older UI exercise starts with the right override already authored. Build
    # this project's A directly so no candidate edit is ever staged by preparation.
    _require(sha256(types).hexdigest() == cards.TYPES_SHA256, "expected the RFTYPE-03 full public catalog")
    png = cards.PNG.read_bytes()
    _require(sha256(png).hexdigest() == "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0",
             "unexpected blade source")
    project = dict(namespace="game", assetRoots=["art", "assets"], identityFiles=[cards.HISTORY_PATH],
                   declarations=dict(path=cards.TYPES_PATH, version=1, sha256=cards.TYPES_SHA256),
                   groups=dict(startup=["game:shop/panel"], onDemand=["game:shop/main", "game:hero/health"]))
    texture = dict(guid=cards.IMAGE_GUID, key="gear/blade", type="Texture")
    texture["import"] = dict(slices=[dict(localId="7", name="tip", rect=[0, 0, 1, 1])])
    image = dict(key=texture["key"], localId="7")
    card = dict(schemaVersion=1, guid=cards.CARD_GUID, key="ui/card", type="Prefab",
                children=[dict(localId="4", name="武器", prefab={"key": "ui/sword"})])
    sword = dict(schemaVersion=1, guid=cards.SWORD_GUID, key="ui/sword", type="Prefab", children=[
        dict(localId="9", name="星光剑", components=[
            dict(localId="11", type="Sprite", fields={}),
            dict(localId="12", type="Halo", fields={"texture": image}),
        ])])
    stars = dict(schemaVersion=1, guid=cards.FX_GUID, key="fx/stars", type="VFX", emitters=[
        dict(localId="9007199254740992", name="星光", count=12, lifetimeMs=500, capacity=48,
             seed=42, texture={"guid": cards.IMAGE_GUID, "localId": "7"})])
    health = dict(schemaVersion=1, guid=cards.DATA_GUID, key="hero/health", type="Data",
                  dataType="Health", fields={"maxHp": 150})
    panel = dict(schemaVersion=1, guid=cards.UI_GUID, key="shop/panel", type="UI", children=[])
    additions = []
    for local, label, left, width in (("16", "左卡", 180, 120), ("17", "右卡", 660, 80)):
        def widget(kind, suffix, x, y, w, h, **fields):
            number = local + suffix
            additions.append(dict(addLocal=cards.UI_GUID, localId=number))
            return dict(type=kind, localId=number, layout=dict(x=x, y=y, width=w, height=h), **fields)

        icon = widget("Image", "1", 8, 8, 24, 24, image=image)
        clip = widget("Panel", "2", 4, 4, 80, 52)
        clip["children"] = [widget("EffectSlot", "3", 0, 0, 80, 56, effect={"key": stars["key"]})]
        title = widget("Text", "4", 20, 10, 60, 44, text=label)
        panel["children"].append(dict(localId=local, name=label, type="Button", action="claim",
                                      layout=dict(x=left, y=238, width=width, height=64),
                                      prefab={"key": card["key"]}, children=[icon, clip, title]))

    assets = [(cards.META_PATH, texture, ["7"]),
              (cards.SCENE_PATH, json.loads(_scene("normal")), ["16", "17"]),
              (cards.CARD_PATH, card, ["4"]), (cards.SWORD_PATH, sword, ["9", "11", "12"]),
              (cards.UI_PATH, panel, ["16", "17"]), (cards.FX_PATH, stars, ["9007199254740992"]),
              (cards.DATA_PATH, health, [])]
    events = [dict(allocate=asset["guid"], key="game:" + asset["key"], locals=ids) for _, asset, ids in assets]
    files = {path: _json(asset) for path, asset, _ in assets}
    files.update({cards.PROJECT_PATH: _json(project), cards.TYPES_PATH: types, cards.IMAGE_PATH: png,
                  cards.HISTORY_PATH: _json(dict(events=events + additions))})
    return files


def prepare(out: Path, types: Path, build_id: str) -> dict:
    """Create four source-only projects. Restore any faulty source with normal/project/assets/scene.json."""
    out = _fresh(out, build_id)
    inputs = _inputs()
    catalog = types.read_bytes()
    files = _sources(catalog)
    variants = {}
    out.mkdir(parents=True)
    for name in VARIANTS:
        root = out / name / "project"
        files[cards.SCENE_PATH] = _scene(name)
        for relative, data in files.items():
            path = root / relative
            path.parent.mkdir(exist_ok=True, parents=True)
            with path.open("xb") as stream:
                stream.write(data)
        variants[name] = _hashes(files)
    _require(_inputs() == inputs and types.read_bytes() == catalog, "inputs changed during preparation")
    result = dict(buildId=build_id, variants=variants, inputs=inputs)
    (out / "summary.json").write_bytes(_json(result))
    return result


def _read(root):
    files = {}
    for path in sorted(root.rglob("*")):
        info = path.lstat()
        _require(not path.is_symlink() and not getattr(info, "st_file_attributes", 0) &
                 stat.FILE_ATTRIBUTE_REPARSE_POINT, f"indirect source: {path}")
        name = path.relative_to(root).as_posix()
        if path.is_dir():
            _require(name in ("art", "assets"), f"unexpected source folder: {name}")
        else:
            _require(path.is_file() and info.st_nlink == 1, f"expected one regular file: {name}")
            files[name] = path.read_bytes()
    return files


def pack(out: Path, source: Path, build_id: str) -> dict:
    """Verify an already accepted B before producing either shipping payload."""
    out = _fresh(out, build_id)
    _require(source.resolve(strict=True) == source.absolute() and not out.is_relative_to(source.absolute()),
             "keep the direct source directory separate from delivery")
    frozen = _read(source)
    baseline = _sources(frozen.get(cards.TYPES_PATH, b""))
    _require(frozen.keys() == baseline.keys(), "unexpected project membership")
    scene = json.loads(frozen[cards.SCENE_PATH])
    items = scene.get("children") if isinstance(scene, dict) else None
    _require(isinstance(items, list) and len(items) == 2 and all(isinstance(x, dict) for x in items),
             "expected two card placements")
    order = [item.get("localId") for item in items]
    _require(order in (["16", "17"], ["17", "16"]) and "overrides" in items[order.index("17")],
             "an editor result is required")
    if order[0] == "17":
        baseline[cards.SCENE_PATH] = _scene("reordered")
    # No compiler or baker is imported until this separate, post-edit operation.
    compose = _module("counter_shipping", HERE.parent / "effects/compose/fixture.py")
    sys.path[:0] = compose.SEARCH
    try:
        from nova_baker import placement_patch
    finally:
        del sys.path[:len(compose.SEARCH)]
    address = dict(rootGuid=cards.SCENE_GUID, placements=["17", "4"], node="9", component="11",
                   typeGuid="d100000000000001", stableId="2", field="opacity")
    placement_patch.verify_patch(baseline, frozen, address, raw_value=b"0.5",
                                 expected=dict(effective=1, overrideExists=False))
    inputs = _inputs(*(Path(m.__file__) for m in
                       (compose, compose.png, compose.startup, compose.ref_delivery, placement_patch)))
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent, prefix=".counter-") as work:
        # Both cooks use the exact checked bytes, including the original PNG, metadata and allocation.
        temp = Path(work)
        project, publish = temp / "source", temp / "publish"
        for name, data in frozen.items():
            target = project / name
            target.parent.mkdir(exist_ok=True, parents=True)
            target.write_bytes(data)
        publish.mkdir()
        delivery = compose.ref_delivery.build_delivery(project, publish / "bundle", target="windows",
                                                        build_id=build_id, abi=1, types_sha256=cards.TYPES_SHA256)
        _require(set(delivery["startup"]) == {cards.UI_GUID, cards.CARD_GUID, cards.SWORD_GUID, cards.FX_GUID,
                                              cards.IMAGE_GUID} and
                 set(delivery["onDemand"]) == {cards.SCENE_GUID, cards.DATA_GUID}, "unexpected delivery groups")
        gpu = compose.gpu_delivery(temp, project)
        (temp / "gpu").rename(publish / "gpu")
        files = compose.inventory(publish / "bundle/delivery")
        textures = compose.inventory(publish / "gpu")
        _require(files.keys() == {"catalog.json", "startup.pack", "onDemand.pack"} and
                 textures.keys() == {"catalog.json", "startup.pack", "delivery.json"},
                 "unexpected shipping files")
        result = dict(**delivery, gpu=gpu, source=_hashes(frozen), files=files, textures=textures, inputs=inputs)
        (publish / "summary.json").write_bytes(_json(result))
        _require(_read(project) == frozen and _read(source) == frozen, "source changed during delivery")
        _require(not os.path.lexists(out), "destination occupied during delivery")
        publish.rename(out)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(required=True)
    for action, function, path in (("prepare", prepare, "types"), ("pack", pack, "source")):
        command = sub.add_parser(action)
        command.set_defaults(function=function)
        command.add_argument("--out", required=True, type=Path)
        command.add_argument("--build-id", required=True)
        command.add_argument("--" + path, required=True, type=Path)
    args = vars(parser.parse_args())
    print(json.dumps(args.pop("function")(**args)))
