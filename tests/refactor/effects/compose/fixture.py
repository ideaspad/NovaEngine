"""RFFX-02. Produce the UI/scene source, its immutable delivery and the two
GPU textures consumed through the installed Windows shipping resource ABI.
Only the driver chooses which inputs reach each process.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SEARCH = [str(ROOT / folder) for folder in (
    "tests/refactor/data", "tests/library/assets", "tests/library/platform/mobile_web",
    "tools/asset_baker", "tools/binding_generator", "tools/project_builder")]
sys.path[:0] = SEARCH
try:
    import card_fixture as cards
    import check_screenshots as png
    import startup_project as startup
    from nova_baker import ref_delivery
    from nova_builder.library_project import inspect_delivery, inspect_project
finally:
    del sys.path[:len(SEARCH)]


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def write(path, value):
    path.write_bytes((json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))


def source_project(root, types):
    cards.make_project(root, types)
    panel = json.loads((root / cards.UI_PATH).read_bytes())
    history = json.loads((root / cards.HISTORY_PATH).read_bytes())
    sword = json.loads((root / cards.SWORD_PATH).read_bytes())
    sprite = next(c for c in sword["children"][0]["components"] if c["type"] == "Halo")
    texture = sprite["fields"]["texture"]
    for button in panel["children"]:
        def widget(kind, suffix, x, y, w, h, **fields):
            local = button["localId"] + suffix
            history["events"].append(dict(addLocal=cards.UI_GUID, localId=local))
            return dict(type=kind, localId=local, layout=dict(x=x, y=y, width=w, height=h), **fields)

        image = widget("Image", "1", 8, 8, 24, 24, image=texture)
        clip = widget("Panel", "2", 4, 4, 80, 52)
        clip["children"] = [widget("EffectSlot", "3", 0, 0, 80, 56, effect=button.pop("effect"))]
        label = widget("Text", "4", 20, 10, 60, 44, text=button.pop("text"))
        button["children"] = [image, clip, label]
    write(root / cards.UI_PATH, panel)
    write(root / cards.HISTORY_PATH, history)


def gpu_delivery(out, source):
    # Reuse the game image, slice metadata and identity allocation byte for
    # byte. The white tint source is a separate whole texture.
    project = out / "graphics"
    startup.create_project(project, names=("white",), namespace="game")
    white = f"{startup.FIRST_GUID:016x}"
    (project / "art/white.png").write_bytes(png.encode_png_rgba(1, 1, b"\xff" * 4))
    for name in (cards.IMAGE_PATH, cards.META_PATH):
        shutil.copyfile(source / name, project / name)

    project_file = project / cards.PROJECT_PATH
    config = json.loads(project_file.read_bytes())
    ledger = json.loads((project / cards.HISTORY_PATH).read_bytes())
    history = json.loads((source / cards.HISTORY_PATH).read_bytes())
    allocation, = (record for record in history["events"] if record.get("allocate") == cards.IMAGE_GUID)
    ledger["events"].append(allocation)
    config["modules"] = ["RuntimeCore", "Resources", "Renderer2D"]
    config["groups"]["startup"].append(allocation["key"])
    write(project_file, config)
    write(project / cards.HISTORY_PATH, ledger)

    decoded = png.decode_png((source / cards.IMAGE_PATH).read_bytes())
    slices = json.loads((source / cards.META_PATH).read_bytes())["import"]["slices"]
    require((decoded.width, decoded.height, decoded.rgba[:4]) == (2, 2, bytes.fromhex("ff0000ff")) and
            len(slices) == 1 and slices[0]["localId"] == "7" and slices[0]["rect"] == [0, 0, 1, 1],
            "expected the original red blade slice")
    startup.generators(out / "tools")
    sys.path[:0] = SEARCH
    try:
        delivery, pin = startup.cook_project(project, out / "tools", out / "cooked",
                                              target="windows", profile="shipping")
        catalog = inspect_project(out / "cooked")
        require(set(catalog["graph"]["startup"]) == set(catalog["assets"]) == {white, cards.IMAGE_GUID},
                "wrong shipping texture graph")
        for guid, size, expected in ((white, 1, []), (cards.IMAGE_GUID, 2, slices)):
            row = catalog["assets"][guid]
            require((row["type"], row["width"], row["height"], row["slices"]) ==
                    ("Texture", size, size, expected), f"wrong shipping image: {guid}")
        require(set(inventory(delivery)) == {"delivery.json", "catalog.json", "startup.pack"},
                "unexpected GPU delivery files")
        shutil.copytree(delivery, out / "gpu")
        receipt = inspect_delivery(out / "gpu", target="windows", compatibility=catalog["compatibility"],
                                   delivery_sha256=pin)
    finally:
        del sys.path[:len(SEARCH)]
    require((receipt["profile"], receipt["abi"]) == ("shipping", 3), "wrong GPU profile")
    return dict(compatibility=receipt["compatibility"], delivery=pin, contentRevision=receipt["contentRevision"])


def prepare(out: Path, types: Path, build_id: str) -> dict:
    out, types = out.resolve(), types.resolve(strict=True)
    require(not out.is_relative_to(ROOT) and not out.is_relative_to(types.parent) and not os.path.lexists(out),
            "expected a new external output")
    out.mkdir(parents=True)
    source, bundle = out / "source", out / "bundle"
    source_project(source, types)
    frozen = inventory(source)
    delivery = ref_delivery.build_delivery(source, bundle, target="windows", build_id=build_id,
                                           abi=1, types_sha256=cards.TYPES_SHA256)
    require(cards.UI_GUID in delivery["startup"] and cards.FX_GUID in delivery["startup"] and
            cards.SCENE_GUID in delivery["onDemand"], "wrong asset closure")
    gpu = gpu_delivery(out, source)
    require(inventory(source) == frozen, "source changed while producing deliveries")
    report = dict(**delivery, gpu=gpu, source=frozen, files=inventory(bundle / "delivery"),
                  textures=inventory(out / "gpu"), inputs={p.relative_to(ROOT).as_posix(): digest(p) for p in (
                      Path(__file__).resolve(), cards.PNG, Path(cards.__file__), Path(png.__file__),
                      Path(startup.__file__), Path(ref_delivery.__file__)
                  )})
    write(out / "summary.json", report)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--types", required=True, type=Path)
    parser.add_argument("--build-id", required=True)
    print(json.dumps(prepare(**vars(parser.parse_args()))))
