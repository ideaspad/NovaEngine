"""Build Nova's fixed quad shaders without creating a graphics device.

D3D12 consumes DXIL. WebGL2 and Android GLES3 compile embedded GLSL ES 300 at
context creation. Android Vulkan consumes offline SPIR-V compiled via glslc.
Both Metal stages use the same offline library and its SHA-256 identity.
"""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile


SOURCE = Path(__file__).resolve().parent


def dxil(dxc, work, entry):
    target = work / f"{entry}.dxil"
    subprocess.run([dxc, "-T", f"{entry}_6_0", "-E", entry, "-WX", "-Ges", "-O3",
                    "-Fo", target, SOURCE / "quad.hlsl"], check=True)
    data = target.read_bytes()
    if (len(data) < 32 or data[:4] != b"DXBC" or not any(data[4:20])
            or int.from_bytes(data[24:28], "little") != len(data) or b"DXIL" not in data):
        raise ValueError(f"invalid DXIL output for {entry}")
    return data


def spirv(glslc, work, stage, filename):
    target = work / f"{stage}.spv"
    subprocess.run([glslc, "--target-env=vulkan1.1", "-O", f"-fshader-stage={stage}",
                    "-o", target, SOURCE / filename], check=True)
    data = target.read_bytes()
    if len(data) < 20 or (len(data) % 4) != 0 or data[:4] != b"\x03\x02\x23\x07":
        raise ValueError(f"invalid SPIR-V output for {filename}")
    return data


def glsl(name):
    data = (SOURCE / name).read_bytes()
    if not data.isascii() or b"\0" in data or data.splitlines()[:1] != [b"#version 300 es"]:
        raise ValueError(f"{name}: expected ASCII GLSL ES 300 without embedded NULs")
    return data


def array(name, data):
    lines = [f"inline constexpr unsigned char {name}[] = {{"]
    for offset in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{x:02x}" for x in data[offset:offset + 16]) + ",")
    lines.append("};")
    return "\n".join(lines)


def generate(args):
    output = args.out.resolve()
    if output.suffix != ".hpp":
        raise ValueError("expected an output header ending in .hpp")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as folder:
        work = Path(folder)
        if args.backend == "d3d12":
            vertex = dxil(args.dxc, work, "vs")
            fragment = dxil(args.dxc, work, "ps")
        elif args.backend == "vulkan":
            vertex = spirv(args.glslc, work, "vertex", "quad_vk.vert")
            fragment = spirv(args.glslc, work, "fragment", "quad_vk.frag")
        elif args.backend == "metal":
            vertex = fragment = args.metallib.read_bytes()
            if len(vertex) < 8 or not vertex.startswith(b"MTLB"):
                raise ValueError("invalid metallib")
        else:
            vertex = glsl("quad.vert")
            fragment = glsl("quad.frag")
        sections = ["#pragma once", "namespace nova::graphics::detail {",
                    array("kVertexShader", vertex), array("kFragmentShader", fragment)]
        if args.backend == "metal":
            digest = hashlib.sha256(vertex).digest()
            sections.extend((array("kVertexShaderDigest", digest), array("kFragmentShaderDigest", digest)))
        header = "\n\n".join([*sections, "} // namespace nova::graphics::detail"])
        # Publish the pair together only after both stages have succeeded.
        staged = work / "quad_shaders.hpp"
        staged.write_text(header + "\n", encoding="ascii", newline="\n")
        os.replace(staged, output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=("d3d12", "webgl2", "gles3", "vulkan", "metal"), required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dxc", type=Path, help="DXC executable for D3D12")
    parser.add_argument("--glslc", type=Path, help="glslc executable for Vulkan SPIR-V")
    parser.add_argument("--metallib", type=Path, help="offline iPhoneOS metallib containing both entry points")
    args = parser.parse_args()
    if (args.backend == "d3d12") != (args.dxc is not None):
        parser.error("--dxc is required for d3d12 and not used for other backends")
    if (args.backend == "vulkan") != (args.glslc is not None):
        parser.error("--glslc is required for vulkan and not used for other backends")
    if (args.backend == "metal") != (args.metallib is not None):
        parser.error("--metallib is required for metal and not used for other backends")
    try:
        generate(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{parser.prog}: {exc}\n")


if __name__ == "__main__":
    main()
