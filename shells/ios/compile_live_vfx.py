"""Bake the private iPhoneOS burst program through the shared Slang/NVSH compiler."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/shader_compiler"))

from nova_shader.compiler import Compiler
from nova_shader.container import build_stage_record_v3
from nova_shader.metal import MetalCompiler
from nova_shader.metal_bundle import parse_nvsh_v2, serialize_nvsh_v2
from nova_shader.package_v2 import _stage_sources
from nova_shader.reflection import reflect_to_unified
from nova_shader.request import Request, digest
from nova_shader.toolchain import Toolchain


def validate_layout(stage: str, reflection: dict) -> None:
    if stage == "fragment":
        return
    entries = reflection["groups"][0]["entries"]
    stream = entries[0]["members"][0]
    fields = [(m["name"], m["offset"], m["type"]) for m in stream["members"]]
    if stream["arrayStride"] != 32 or fields != [("centerAndExtent", 0, "vec4"), ("axes", 16, "vec4")]:
        raise ValueError(f"{stage}: instance stream ABI mismatch")
    if stage != "compute":
        return
    args = entries[1]["members"][0]
    if args["arrayStride"] != 4 or args["type"] != "uint":
        raise ValueError("invalid indexed indirect argument word")
    block = entries[2]
    if block["blockSize"] != 80 or [(m["name"], m["offset"], m["type"]) for m in block["members"]] != [
        ("count", 0, "uint"), ("ageSteps", 4, "uint"), ("lifetime", 8, "uint"), ("hz", 12, "uint"),
        ("velocity", 16, "vec2"), ("size", 24, "vec2"), ("radiansPerSecond", 32, "float"),
        ("speedLimit", 36, "float"), ("inverseSide", 40, "float"), ("firstStep", 44, "uint"),
        ("capacity", 48, "uint"), ("pointLife", 52, "uint"), ("spacing", 56, "float"),
        ("width", 60, "float"), ("keepTail", 64, "uint"), ("pad0", 68, "uint"),
        ("pad1", 72, "uint"), ("pad2", 76, "uint"),
    ]:
        raise ValueError("timed burst parameters do not match Metal BurstParameters")


def bake(output: Path, *, translation_only: bool) -> None:
    output.mkdir(parents=True, exist_ok=False)
    tools = Toolchain()
    compiler = Compiler(output / "stages", ROOT, tools)
    metal = MetalCompiler(tools)
    stages, binaries, frozen = [], {}, {}
    for stage, name, slots in (
        ("compute", "burstComputeV2", [0, 1, 2]),
        ("vertex", "burstVertex", [2]),
        ("fragment", "burstFragment", []),
    ):
        defines = [["NOVA_BURST_KERNEL", "1"]] if stage == "compute" else []
        request = Request("ios." + name, "shells/ios/live_vfx.slang", name, stage,
                          tuple(f"{k}={v}" for k, v in defines), ("spirv13",), "direct")
        product, = compiler.build([request], replace=True)
        reflection = reflect_to_unified(product.reflection, target="ios", backend_type="Metal")
        expected = [[0, i, 0, "buffer", index] for i, index in enumerate(slots)]
        if reflection["metalBindings"] != expected:
            raise ValueError(f"{stage}: Metal slot ABI mismatch: {reflection['metalBindings']}")
        if stage == "compute" and reflection["workgroupSize"] != [64, 1, 1]:
            raise ValueError("burst kernel requires 64 lanes")
        validate_layout(stage, product.reflection)
        args = dict(spirv=product.spirv, stage=stage, source_entry=name, reflection=reflection,
                    target_entry="nova_" + name)
        source, _ = metal.translate_stage(**args)
        (output / (stage + ".metal")).write_bytes(source)
        if translation_only:
            continue
        payload, entry, apple_tools, options = metal.compile_stage(**args, directory=output)
        inputs = product.reflection["request"]
        main, dependencies = _stage_sources(inputs, frozen)
        frontend = inputs["frontend"]
        metadata = dict(shaderId="ios." + name, source=main, sourceEntry=name, dependencies=dependencies,
                        defines=defines, tools=sorted(tools.v2_tools(frontend, include_es=False) + apple_tools),
                        options=tools.v2_options(frontend, stage, "Direct", is_essl=False) + options)
        record = build_stage_record_v3(
            target="ios", backend_type="Metal", stage=stage, entry_point=entry, output_orientation="Direct",
            bundle_path="shaders/ios/Metal/ios_burst.nvsh", payload=payload, request=metadata,
            reflection={k: reflection[k] for k in ("layout", "blocks", "pairs", "metalBindings")})
        stages.append(record)
        binaries[record["variantKey"]] = payload

    if translation_only:
        print("MSL translation only. No Apple compiler or device execution.")
        return
    versions = dict(min_ios=metal.min_ios, msl_version=metal.msl_version)
    raw = serialize_nvsh_v2(stages, binaries, **versions)
    decoded = parse_nvsh_v2(raw, **versions)
    if len(decoded) != 3 or any(decoded[s["variantKey"]]["payloadSha256"] != s["payloadSha256"] for s in stages):
        raise ValueError("Metal NVSH roundtrip mismatch")
    (output / "ios_burst.nvsh").write_bytes(raw)
    (output / "receipt.json").write_text(json.dumps(dict(stages=stages, sha256=digest(raw), **versions),
                                                   indent=2, sort_keys=True), encoding="utf-8")
    with (output / "ios_burst.inc").open("x", encoding="ascii") as stream:
        stream.write(f"constexpr uint32_t kBurstMinimum = {metal.min_ios}u, kBurstMsl = {metal.msl_version}u;\n")
        stream.write("constexpr uint8_t kBurstBundle[] = {\n")
        for offset in range(0, len(raw), 64):
            stream.write(",".join(map(str, raw[offset:offset + 64])) + ",\n")
        stream.write("};\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--translation-only", action="store_true")
    arguments = parser.parse_args()
    if arguments.output.resolve().is_relative_to(ROOT):
        parser.error("choose an isolated output directory outside the source tree")
    bake(arguments.output.resolve(), translation_only=arguments.translation_only)
