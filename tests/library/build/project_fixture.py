"""Materialize TEST-010-09 projects from the shared V05 source contract."""
from hashlib import sha256
import json
from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[3]
BLADE = "c300000000000012"
MAIN = "c300000000000021"
PREVIEW = "c300000000000022"


def write_project(root: Path, *, variant="v05") -> Path:
    """Create a fresh v05, dynamic, undeclared or host project in a test directory.

    The host variant retains the same source files but does not declare any
    content. Entry code for all variants is the installed SDK consumer from 01.
    """
    root = Path(root)
    spec = (ROOT / "specs/010-library/contracts/project-sample.md").read_text(encoding="utf-8")
    match = re.search(r"\x60{3}json\s*(.*?)\s*\x60{3}", spec, re.S)
    if not match:
        raise ValueError("missing V05 file map")
    files = json.loads(match[1])
    project = files["nova.project.json"]
    if variant == "host":
        project.update(host="custom", modules=["RuntimeCore"], assetRoots=[], identityFiles=[])
        del project["groups"]
    elif variant in ("dynamic", "undeclared"):
        if variant == "dynamic":
            project["collections"] = {"gear": project["groups"]["onDemand"]}
        project["groups"]["onDemand"] = [{"collection": "gear"}]
    elif variant != "v05":
        raise ValueError(f"unknown V05 variant {variant!r}")

    inputs = {name: (json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
              for name, value in files.items()}
    inputs["src/game.cpp"] = (ROOT / "tests/library/embed/main.cpp").read_bytes()
    png = (ROOT / "tests/authoring/fixture_project/assets_src/hero.png").read_bytes()
    if sha256(png).hexdigest() != "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0":
        raise ValueError("V05 PNG changed")
    inputs["art/blade.png"] = png
    for name in inputs:
        path = root / name
        if not path.resolve().is_relative_to(root.resolve()) or path.exists():
            raise FileExistsError(path)
    for name, data in inputs.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as stream:
            stream.write(data)
    return root
