"""Shared source-only project for RFDATA and RFLOAD. No Builder or cache."""

from hashlib import sha256
import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
PNG = ROOT / "tests/authoring/fixture_project/assets_src/hero.png"
TYPES_SHA256 = "78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8"
PROJECT_PATH, TYPES_PATH, HISTORY_PATH = "nova.project.json", "types.json", "assets.ids.json"
IMAGE_PATH, META_PATH = "art/blade.png", "art/blade.png.meta"
IMAGE_GUID = "c300000000000012"
SCENE_GUID, SCENE_PATH = "c300000000000021", "assets/scene.json"
CARD_GUID, CARD_PATH = "c300000000000022", "assets/card.json"
SWORD_GUID, SWORD_PATH = "c300000000000023", "assets/sword.json"
UI_GUID, UI_PATH = "c300000000000024", "assets/panel.json"
FX_GUID, FX_PATH = "c300000000000025", "assets/stars.json"
DATA_GUID, DATA_PATH = "c300000000000026", "assets/health.json"


def _encode(value) -> bytes:
    return (json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


def _button(local, label, left, width):
    return dict(localId=local, name=label, type="Button", text=label, action="claim",
                layout=dict(x=left, y=238, width=width, height=64),
                prefab={"key": "ui/card"}, effect={"key": "fx/stars"})


def make_project(root: Path, types: Path) -> None:
    """Create in a fresh test directory. types is the RFTYPE-03 full types.json."""
    catalog = types.read_bytes()
    if sha256(catalog).hexdigest() != TYPES_SHA256:
        raise ValueError("expected RFTYPE-03 full types.json")
    png = PNG.read_bytes()
    if sha256(png).hexdigest() != "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0":
        raise ValueError("unexpected V05 blade source")

    project = dict(namespace="game", assetRoots=["art", "assets"], identityFiles=[HISTORY_PATH],
                   declarations=dict(path=TYPES_PATH, version=1, sha256=TYPES_SHA256),
                   groups=dict(startup=["game:shop/panel"], onDemand=["game:shop/main", "game:hero/health"]))
    texture = dict(guid=IMAGE_GUID, key="gear/blade", type="Texture")
    texture["import"] = dict(slices=[dict(localId="7", name="tip", rect=[0, 0, 1, 1])])
    override = dict(placements=["4"], node="9", component="11", field="opacity", value=0.5)
    scene = dict(schemaVersion=1, guid=SCENE_GUID, key="shop/main", type="Scene", children=[
        dict(localId="16", name="LeftCard", prefab={"key": "ui/card"}),
        dict(localId="17", name="RightCard", prefab={"key": "ui/card"}, overrides=[override]),
    ])
    ui = dict(schemaVersion=1, guid=UI_GUID, key="shop/panel", type="UI", children=[
        _button("16", "左卡", 180, 120), _button("17", "右卡", 660, 80),
    ])
    card = dict(schemaVersion=1, guid=CARD_GUID, key="ui/card", type="Prefab",
                children=[dict(localId="4", name="武器", prefab={"key": "ui/sword"})])
    sword = dict(schemaVersion=1, guid=SWORD_GUID, key="ui/sword", type="Prefab", children=[
        dict(localId="9", name="星光剑", components=[
            dict(localId="11", type="Sprite", fields={}),
            dict(localId="12", type="Halo", fields={"texture": {"key": "gear/blade", "localId": "7"}}),
        ]),
    ])
    stars = dict(schemaVersion=1, guid=FX_GUID, key="fx/stars", type="VFX", emitters=[
        dict(localId="9007199254740992", name="星光", count=12, lifetimeMs=500, capacity=48,
             seed=42, texture={"guid": IMAGE_GUID, "localId": "7"}),
    ])
    health = dict(schemaVersion=1, guid=DATA_GUID, key="hero/health", type="Data",
                  dataType="Health", fields={"maxHp": 150})

    # Freeze allocations independently of today's traversal, including both
    # components and the texture slice. Editing a snapshot never rewrites history.
    inputs = [
        (META_PATH, texture, ["7"]),
        (SCENE_PATH, scene, ["16", "17"]),
        (CARD_PATH, card, ["4"]),
        (SWORD_PATH, sword, ["9", "11", "12"]),
        (UI_PATH, ui, ["16", "17"]),
        (FX_PATH, stars, ["9007199254740992"]),
        (DATA_PATH, health, []),
    ]
    events = [dict(allocate=asset["guid"], key="game:" + asset["key"], locals=ids)
              for _, asset, ids in inputs]
    files = {path: _encode(value) for path, value, _ in inputs}
    files.update({PROJECT_PATH: _encode(project), TYPES_PATH: catalog,
                  HISTORY_PATH: _encode({"events": events}), IMAGE_PATH: png})
    root.mkdir(exist_ok=True, parents=True)
    if any(root.iterdir()):
        raise FileExistsError(f"fixture requires an empty directory: {root}")
    for path, raw in files.items():
        target = root / path
        target.parent.mkdir(exist_ok=True, parents=True)
        with target.open("xb") as out:
            out.write(raw)


def snapshots(root: Path) -> tuple[dict[str, bytes], dict[str, bytes], bytes]:
    """Take a fresh full graph input after edits or moves within the fixture roots."""
    assets, metadata = {}, {}
    for base in ("art", "assets"):
        for path in sorted((root / base).rglob("*")):
            if not path.is_file():
                continue
            name = path.relative_to(root).as_posix()
            if name.endswith(".json"):
                assets[name] = path.read_bytes()
            elif name.endswith(".png.meta"):
                if not path.with_suffix("").is_file():
                    raise FileNotFoundError(f"missing PNG for {name}")
                metadata[name] = path.read_bytes()
            elif name.endswith(".png") and not path.with_suffix(".png.meta").is_file():
                raise FileNotFoundError(f"missing metadata for {name}")
    return assets, metadata, (root / HISTORY_PATH).read_bytes()
