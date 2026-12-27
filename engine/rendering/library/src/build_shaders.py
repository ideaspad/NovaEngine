"""Build Nova's fixed quad shaders without creating a graphics device.

D3D12 consumes DXIL. WebGL2 compiles the embedded GLSL ES at context creation.
"""
import argparse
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
        else:
            vertex = glsl("quad.vert")
            fragment = glsl("quad.frag")
        header = "\n\n".join(("#pragma once", "namespace nova::graphics::detail {",
                               array("kVertexShader", vertex), array("kFragmentShader", fragment),
                               "} // namespace nova::graphics::detail"))
        # Publish the pair together only after both stages have succeeded.
        staged = work / "quad_shaders.hpp"
        staged.write_text(header + "\n", encoding="ascii", newline="\n")
        os.replace(staged, output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=("d3d12", "webgl2"), required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dxc", type=Path, help="DXC executable for D3D12")
    args = parser.parse_args()
    if (args.backend == "d3d12") != (args.dxc is not None):
        parser.error("--dxc is required for d3d12 and not used for webgl2")
    try:
        generate(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{parser.prog}: {exc}\n")


if __name__ == "__main__":
    main()
