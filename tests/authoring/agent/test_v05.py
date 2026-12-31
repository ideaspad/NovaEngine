"""RFC-0022. Cook generated Prefabs and read the Windows V05 content back.

An image on a placement node belongs to that node. Runtime instance overrides
and rendered pixels are outside this offline check.
"""
import argparse
import json
from pathlib import Path
import shutil
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / path) for path in (
    "tests/library/build", "tests/library/platform/mobile_web", "tools/asset_baker", "tools/project_builder")]

from check_screenshots import encode_png_rgba
from project_fixture import BLADE, MAIN, PREVIEW, write_project
from nova_baker.registry import CookError, canonical, document
from nova_builder.library_project import build_project, inspect_project

RED = bytes((255, 0, 0, 255))
GREEN = bytes((0, 255, 0, 255))
PIXELS = RED + GREEN + RED * 2


def expect(label, actual, expected):
    if actual != expected:
        raise AssertionError(f"{label} expected {expected!r}, received {actual!r}")


def prepare(generated, work):
    project = write_project(work / "project")
    for name, source in (("NovaModules", "engine/bridges/registration/generate.py"),
                         ("NovaMetadata", "tools/binding_generator/library_metadata.py")):
        folder = work / "tools/share" / name
        folder.mkdir(parents=True)
        shutil.copyfile(ROOT / source, folder / Path(source).name)

    history = project / "assets.ids.json"
    ids = document(history.read_bytes(), history.name)
    ids["events"].extend([{"addLocal": MAIN, "localId": "2"}, {"addLocal": BLADE, "localId": "8"}])
    history.write_bytes(canonical(ids))
    meta = project / "art/blade.png.meta"
    blade = document(meta.read_bytes(), meta.name)
    blade["import"]["slices"].append({"localId": "8", "name": "edge", "rect": [1, 0, 1, 1]})
    meta.write_bytes(canonical(blade))
    (project / "art/blade.png").write_bytes(encode_png_rgba(2, 2, PIXELS))
    for name in ("main.json", "preview.json"):
        shutil.copyfile(generated / name, project / "prefabs" / name)
    return project


def check_catalog(catalog, directory, placement_image):
    graph = catalog["graph"]
    expect("startup", graph["startup"], [BLADE, PREVIEW, MAIN])
    expect("onDemand", graph["onDemand"], [])
    expect("dependencies", graph["dependencies"],
           {BLADE: [], PREVIEW: [BLADE], MAIN: [BLADE, PREVIEW] if placement_image else [PREVIEW]})
    fields = ("source", "nodeLocalId", "field", "stableFieldId", "expectedType", "target", "localId")
    edges = [(PREVIEW, "1", "nodes[0].image", "1", "Texture", BLADE, "7"),
             (MAIN, "1", "nodes[0].prefab", "2", "Prefab", PREVIEW, None)]
    if placement_image:
        edges.append((MAIN, "2", "nodes[1].image", "1", "Texture", BLADE, "8"))
    edges.append((MAIN, "2", "nodes[1].prefab", "2", "Prefab", PREVIEW, None))
    expect("field bindings", [tuple(e[k] for k in fields) for e in graph["edges"]], edges)

    blade = catalog["assets"][BLADE]
    expect("dimensions", (blade["width"], blade["height"]), (2, 2))
    expect("slices", [(s["localId"], s["rect"]) for s in blade["slices"]],
           [("7", [0, 0, 1, 1]), ("8", [1, 0, 1, 1])])
    # The two-slice NBL1 block ends with 16 aligned RGBA8 bytes.
    end = blade["offset"] + blade["size"]
    expect("cooked texels", (directory / "startup.pack").read_bytes()[end - len(PIXELS):end], PIXELS)


def run(generated, work):
    if work.is_relative_to(ROOT) or work.is_relative_to(generated):
        raise ValueError("use a work directory outside the repository and generated inputs")
    work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="RFC-0022-V05-", dir=work))
    project = prepare(generated, work)
    history = project / "assets.ids.json"
    registered = history.read_bytes()
    out = work / "build"

    def build():
        return build_project(project, out, target="windows", tools=work / "tools")

    first = build()
    catalog = inspect_project(out)
    main = document((project / "prefabs/main.json").read_bytes(), "prefabs/main.json")
    placement_image = main["nodes"][1].get("image")
    check_catalog(catalog, out / first["directory"], placement_image)

    preview = project / "prefabs/preview.json"
    original = preview.read_bytes()
    bad = document(original, "prefabs/preview.json")
    bad["nodes"][0]["image"]["localId"] = "9"
    current = out / "current.json"
    before = current.read_bytes()
    try:
        preview.write_bytes(canonical(bad))
        build()
        raise AssertionError("Baker accepted missing slice 9")
    except CookError as exc:
        problem = exc.diagnostic
        expect("rejection", problem["code"], "invalid_references")
        expect("broken field", [(e["path"], e["field"], e["reason"]) for e in problem["errors"]],
               [("prefabs/preview.json", "nodes[0].image", "missing_slice")])
    finally:
        preview.write_bytes(original)
    expect("publication after rejection", current.read_bytes(), before)
    expect("readback after rejection", inspect_project(out), catalog)
    fixed = build()
    expect("new publication", current.read_bytes() != before, True)
    expect("recovered content", fixed["contentRevision"], first["contentRevision"])
    recovered = inspect_project(out)
    expect("recovered catalog", recovered, catalog)
    expect("identity history", history.read_bytes(), registered)
    # Return the cooked references. A node's position in the source array
    # is deliberately excluded from the address used for editing.
    edges = recovered["graph"]["edges"]
    references = [dict(target=e["target"], slice=e["localId"], field=e["stableFieldId"],
                       site=e["source"] + "/" + e["nodeLocalId"]) for e in edges if e["expectedType"] == "Texture"]
    return dict(ok=True, contentRevision=fixed["contentRevision"], edges=len(edges), references=references,
                placementImageLocalId=placement_image and placement_image["localId"],
                rejected=problem["errors"][0]["reason"], recovered=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("generated", type=Path)
    parser.add_argument("work", type=Path)
    args = parser.parse_args()
    print(json.dumps(run(args.generated.resolve(), args.work.resolve())))
