"""Create a C08 instrumented copy of an external Runtime2D game for the D3D12 device test."""
import argparse
import copy
import json
from pathlib import Path
import runpy
import shutil
import sys
import time

ROOT = Path(__file__).resolve().parents[2]


def export(source: Path, out: Path):
    if out.is_relative_to(ROOT) or out.is_relative_to(source):
        raise ValueError("Use a fresh output directory outside the engine and the source game")
    wiring = runpy.run_path(str(ROOT / "tests/presentation/td025_host_wiring/run_tests.py"))
    project, dist = out / "game", out / "dist"
    shutil.copytree(source, project)
    config = project / "nova.project.json"
    doc = json.loads(config.read_text(encoding="utf-8"))
    if doc.get("shaderPasses"):
        raise ValueError("The two-pass control requires a project without existing custom passes")
    state = wiring["prewarm"].read_builtin_passes()[0]["state"]
    shader = (ROOT / "engine/runtime_2d/shaders/quad2d_inst.slang").read_text(encoding="utf-8")
    pixel = "return q.color * texel;"
    if shader.count(pixel) != 1:
        raise ValueError("quad fragment ABI changed, review the two tint controls")
    doc["shaderPasses"] = []
    for channel, tint in (("red", "1,0,0,1"), ("green", "0,1,0,1")):
        key = "project.c08_" + channel
        rel = "shaders/c08_" + channel + ".slang"
        target = project / rel
        target.parent.mkdir(exist_ok=True)
        target.write_text(shader.replace(pixel, f"return q.color * texel * float4({tint});"), encoding="utf-8")
        doc.setdefault("requiredProjectFiles", []).append(rel)
        doc["shaderPasses"].append({
            "materialId": key, "passId": "main",
            "vertex": [key + ".vertex", rel, "vertexMain"],
            "fragment": [key + ".fragment", rel, "fragmentMain"],
            "defines": [], "slotCounts": [4], "orientations": ["Direct"],
            "usage": [["scene", "arena"]], "state": copy.deepcopy(state),
        })
    config.write_text(json.dumps(doc, ensure_ascii=False, indent=2), encoding="utf-8")
    start = time.perf_counter()
    with wiring["_temp_env"](wiring["_slang_env"]()):
        result = wiring["run_export_pipeline"](
            project_dir=project, target="windows", profile="release-2d-windows-static",
            out_dir=dist, templates_root=ROOT / "templates", runtime_mode="runtime-2d",
        )
    if not result.get("ok"):
        raise RuntimeError(result)
    manifest = json.loads((dist / "build-manifest.json").read_text(encoding="utf-8"))
    assert len(manifest["projectShaderMaterials"]) == 2
    prewarm = dist / manifest["prewarmManifest"]["path"]
    payload = json.loads(prewarm.read_text(encoding="utf-8"))
    paths = sorted({stage["bundlePath"] for stage in payload["stages"]})
    assert len(paths) == 1 and (dist / paths[0]).is_file()
    inputs = {
        "source": str(source), "gameId": doc["gameId"], "profile": "release-2d-windows-static",
        "buildId": manifest["buildId"], "prewarm": str(prewarm), "bundle": str(dist / paths[0]),
        "sprite": str(project / doc["spritePng"]), "materials": manifest["projectShaderMaterials"],
        "exportWallSec": time.perf_counter() - start,
    }
    (out / "inputs.json").write_text(json.dumps(inputs, indent=2), encoding="utf-8")
    print(json.dumps(inputs, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    export(args.project.resolve(), args.output.resolve())

