"""Time project stages during an isolated replay of the exported Windows compilation requests."""
import argparse
import json
from pathlib import Path
import platform
import runpy
import sys
import time
from unittest.mock import patch

from measure import distribution

ROOT = Path(__file__).resolve().parents[2]


def profile(inputs: Path, out: Path, repeats: int):
    if out.is_relative_to(ROOT) or not 1 <= repeats <= 100:
        raise ValueError("use a fresh external output directory and 1–100 repetitions")
    out.mkdir(parents=True)
    project = json.loads(inputs.read_text(encoding="utf-8"))
    game = inputs.parent / "game"
    specs = json.loads((game / "nova.project.json").read_text(encoding="utf-8"))["shaderPasses"]
    expected = {row[k] for row in project["materials"] for k in ("vsVariantKey", "fsVariantKey")}
    wiring = runpy.run_path(str(ROOT / "tests/presentation/td025_host_wiring/run_tests.py"))
    sys.path.insert(0, str(ROOT / "tools/shader_compiler"))
    from nova_shader.compiler import Compiler
    from nova_shader.dxil import DxilCompiler
    from nova_shader.package_v2 import compile_unified_v2_package

    samples = []
    build, dxil = Compiler.build, DxilCompiler.compile_stage
    active = None

    def begin(self, requests, **kwargs):
        nonlocal active
        if len(requests) != 1 or active is not None:
            raise ValueError("expected a serial stage build")
        active = requests[0].shader_id, time.perf_counter_ns()
        return build(self, requests, **kwargs)

    def finish(self, **kwargs):
        nonlocal active
        shader_id, start = active
        result = dxil(self, **kwargs)
        elapsed = time.perf_counter_ns() - start
        samples.append({"shader": shader_id, "stage": kwargs["stage"], "ms": elapsed / 1e6})
        active = None
        return result

    start = time.perf_counter_ns()
    for _ in range(100000):
        time.perf_counter_ns()
    clock_ns = (time.perf_counter_ns() - start) / 100000
    with wiring["_temp_env"](wiring["_slang_env"]()), patch.object(Compiler, "build", begin), \
            patch.object(DxilCompiler, "compile_stage", finish):
        for i in range(repeats):
            path = out / f"round{i:03d}"
            compile_unified_v2_package(
                output_dir=path, target="windows", backend_type="D3D12", build_id=project["buildId"],
                builtin_specs=[], builtin_root=ROOT / "engine/runtime_2d/shaders", require_builtin=False,
                project_specs=specs, project_root=game,
            )
            raw = json.loads((path / "shaders/windows/D3D12/pso_prewarm.json").read_text(encoding="utf-8"))
            if {s["variantKey"] for s in raw["stages"]} != expected or len(samples) != (i + 1) * 4:
                raise ValueError("compiled stage keys differ from the exported project")
    report = {
        "scope": "Project-only stage replay from Compiler.build to DxilCompiler.compile_stage return",
        "includes": "frontend, SPIR-V validation, reflection, cross-compile, DXC, and tool process startup",
        "excludes": "builtin shaders, packaging, linking, runtime, driver PSOs",
        "clockMeanNs": clock_ns, "platform": platform.platform(), "repetitions": repeats,
        "variantKeys": sorted(expected), "stageWallMs": distribution([s["ms"] for s in samples]),
        "samples": samples,
    }
    (out / "stages.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report["stageWallMs"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("inputs", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--repeats", type=int, default=10)
    args = parser.parse_args()
    profile(args.inputs.resolve(), args.output.resolve(), args.repeats)
