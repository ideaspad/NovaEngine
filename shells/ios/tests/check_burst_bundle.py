"""Host-only MSL translation and NVSH roundtrip. Synthetic libraries are never shipped."""
import json
import argparse
import os
from pathlib import Path
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import compile_live_vfx as compiler
from test_metal_bundle import library_fixture


def fixture(_self, *, stage, target_entry, **_kwargs):
    kind = {"vertex": 0, "fragment": 1, "compute": 2}[stage]
    data = library_fixture(functions=[(target_entry, kind)])
    return data, target_entry, [], []


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture-dir", type=Path, help="fresh external directory for the C++ reader test")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as d, patch.dict(
        os.environ, NOVA_IOS_MIN_VERSION="15.0", NOVA_MSL_VERSION="2.4"
    ), patch.object(compiler.MetalCompiler, "compile_stage", fixture):
        folder = Path(d) / "host-only"
        compiler.bake(folder, translation_only=False)
        for path in (folder / "stages" / "objects").glob("*/reflection.json"):
            raw = json.loads(path.read_text(encoding="utf-8"))
            if raw["stage"] != "compute":
                continue
            raw["groups"][0]["entries"][2]["members"][10]["offset"] = 44
            try:
                compiler.validate_layout("compute", raw)
            except ValueError:
                break
            raise ValueError("overlapping capacity offset accepted")
        else:
            raise ValueError("missing reflected kernel")
        receipt = json.loads((folder / "receipt.json").read_text(encoding="utf-8"))
        stages = {s["stage"]: s["entryPoint"] for s in receipt["stages"]}
        if stages != {"compute": "nova_burstComputeV2", "vertex": "nova_burstVertex", "fragment": "nova_burstFragment"}:
            raise ValueError("incorrect stage names")
        for name, required in (
            ("compute", ["[[buffer(0)]]", "[[buffer(1)]]", "[[buffer(2)]]", "[[thread_position_in_grid]]",
                         "threadgroup_barrier", "mem_threadgroup"]),
            ("vertex", ["[[buffer(2)]]", "[[instance_id]]", "[[vertex_id]]"]),
            ("fragment", ["[[color(0)]]"]),
        ):
            msl = (folder / (name + ".metal")).read_text(encoding="utf-8")
            if any(token not in msl for token in required):
                raise ValueError(f"unexpected {name} ABI")
        if args.fixture_dir:
            output = args.fixture_dir.resolve()
            if output.is_relative_to(compiler.ROOT):
                parser.error("test fixtures must stay outside the checkout")
            output.mkdir(parents=True, exist_ok=False)
            (output / "burst_test_fixture.inc").write_bytes((folder / "ios_burst.inc").read_bytes())
        print("PASS: three Slang stages through SPIR-V/MSL. Synthetic MTLB roundtrip only. No iOS execution.")


if __name__ == "__main__":
    main()
