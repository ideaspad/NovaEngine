"""RFCORE-01. Cook one shipping texture and print separate pins for the native consumer."""
import argparse
import json
from pathlib import Path
import shutil
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / path) for path in (
    "tests/library/assets", "tests/library/platform/mobile_web", "tools/asset_baker", "tools/project_builder")]

from check_screenshots import encode_png_rgba
from startup_project import FIRST_GUID, cook_project, create_project, generators
from nova_builder.library_project import inspect_delivery, inspect_project


def cook(out: Path):
    out = out.resolve()
    if out.is_relative_to(ROOT) or out.exists():
        raise ValueError("use a new output directory outside the checkout")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="RFCORE-01-", dir=out.parent) as temp:
        work = Path(temp)
        project = work / "project"
        create_project(project, names=("sprite",), namespace="direct")
        manifest = project / "nova.project.json"
        config = json.loads(manifest.read_bytes())
        config["modules"] = ["RuntimeCore", "Resources", "Renderer2D"]
        manifest.write_text(json.dumps(config), encoding="utf-8")
        # Six distinct opaque texels expose channel swaps, mirroring and row-stride errors.
        rgba = bytes.fromhex("ff0000ff 00ff00ff 0000ffff ffff00ff ff00ffff 00ffffff")
        (project / "art/sprite.png").write_bytes(encode_png_rgba(3, 2, rgba))
        generators(work / "tools")
        folder, pin = cook_project(project, work / "tools", work / "build", target="windows", profile="shipping")
        catalog = inspect_project(work / "build")
        guid = f"{FIRST_GUID:016x}"
        if catalog["graph"]["startup"] != [guid] or set(catalog["assets"]) != {guid}:
            raise ValueError("expected exactly one startup asset")
        sprite = catalog["assets"][guid]
        if (sprite["type"], sprite["width"], sprite["height"], sprite["slices"]) != ("Texture", 3, 2, []):
            raise ValueError("expected a whole 3x2 texture")
        if {p.name for p in folder.iterdir()} != {"delivery.json", "catalog.json", "startup.pack"}:
            raise ValueError("unexpected shipping content")
        shutil.copytree(folder, out)

    receipt = inspect_delivery(out, target="windows", compatibility=catalog["compatibility"], delivery_sha256=pin)
    if (receipt["profile"], receipt["abi"]) != ("shipping", 3):
        raise ValueError("expected Windows shipping ABI 3")
    return {"compatibility": receipt["compatibility"], "delivery": pin, "contentRevision": receipt["contentRevision"]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    print(json.dumps(cook(parser.parse_args().out)))
