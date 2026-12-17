"""Isolated Emscripten WASM acceptance for TASK-005-08 (FX-01..05, ADR-0021)."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/vfx"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_vfx2d_tests", "nova_vfx_purity_probe")


def require(value, detail):
    if not value:
        raise RuntimeError(str(detail))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT.parent), "use an out-of-tree directory")
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")

    def run(name, *args):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        # Limit infrastructure time separately from the test process itself.
        timeout = 600 if name.endswith("_build") else 240
        result = subprocess.run(cmd, cwd=out, env=env, timeout=timeout, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode:
            print(data[-4000:])
        result.check_returncode()
        return data

    require("26.8.1" in run("node", "node", "--version"), "Node version")
    headers = sorted(MODULE.glob("*.hpp"))
    require(len(headers) == 4, f"expected 4 public headers in engine/vfx/, got {len(headers)}")
    all_sources = [*headers, *sorted(MODULE.glob("*.cpp")), *sorted(HERE.glob("*.hpp")), *sorted(HERE.glob("*.cpp"))]
    for source in all_sources:
        text = source.read_text(encoding="utf-8")
        require(
            not re.search(
                r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_[\w]+)\b)|"
                r"#include\s*<(vector|map|unordered_map|set|array|string|string_view|memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream)>",
                text,
            ),
            f"forbidden STL usage in {source}",
        )

    results = {}
    for abi, compiler, version in (("wasm", "em++", "3.1.41"),):
        print("Building", abi, flush=True)
        require(version in run(abi + "_version", compiler, "--version"), f"{abi} compiler version")

        # Standalone public header compilation: ONLY engine/vfx, engine/foundation, engine/rendering/rhi!
        include = ["-I" + str(ROOT / "engine" / p) for p in ("vfx", "foundation", "rendering/rhi")]
        for header in headers:
            path = out / (header.stem + "_header.cpp")
            path.write_text(f'#include "{header.name}"\n', encoding="utf-8")
            trace = run(
                abi + "_" + header.stem + "_header",
                compiler,
                *FLAGS,
                *include,
                "-H",
                "-c",
                path,
                "-o",
                f"{abi}_{header.stem}.o",
            )
            require(
                not re.search(
                    r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|renderer_2d|render_core|scene|camera|scripting|ui|platform)[/\\\s]?",
                    trace,
                    re.I,
                ),
                f"forbidden transitive dependency in {header.name}",
            )

        build = out / abi
        run(
            abi + "_configure",
            "emcmake",
            "cmake",
            "-G",
            "Ninja",
            "-S",
            MODULE,
            "-B",
            build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        )
        run(abi + "_build", "cmake", "--build", build, "--target", *TARGETS,
            "--parallel", env.get("CMAKE_BUILD_PARALLEL_LEVEL", "6"), "--verbose")

        # Strict ADR/architecture link boundary: nova_vfx links ONLY nova_foundation and nova_rhi!
        direct_links = (build / "links.txt").read_text(encoding="utf-8").strip()
        require(direct_links == "nova_foundation;nova_rhi", f"unexpected nova_vfx direct links: {direct_links}")

        commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
        own = [
            item
            for item in commands
            if any(Path(item["file"]).resolve().is_relative_to(folder) for folder in (MODULE, HERE))
        ]
        require(len(own) == 6, f"expected 6 own translation units, got {len(own)}")
        for item in own:
            tokens = item["command"].split()
            require(all(flag in tokens for flag in FLAGS), f"missing required compile flags in {item['file']}")

        llvm_nm = shutil.which("llvm-nm")
        if llvm_nm:
            symbols = run("vfx_symbols", llvm_nm, "-C", build / "libnova_vfx.a")
            require(
                not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", symbols),
                "forbidden STL symbol in libnova_vfx.a",
            )

        results[abi] = []
        for target in TARGETS:
            exe = build / (target + ".js")
            label = abi + "_" + target
            text = run(label, "node", exe)
            text_repeat = run(label + "_repeat", "node", exe)
            require(text == text_repeat, f"{label} non-deterministic repeat output")
            print(text, flush=True)
            results[abi].append(text)

            link_map = (build / (target + ".map")).read_text(errors="replace")
            if target == "nova_vfx_purity_probe":
                require(
                    not re.search(
                        r"libnova_(?:renderer_2d|render_core|scene|camera_2d|kernel|platform_core|ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                        link_map,
                        re.I,
                    ),
                    f"{label} link map contains forbidden dependency",
                )
            else:
                require(
                    not re.search(r"libnova_(?:ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2", link_map, re.I),
                    f"{label} link map contains forbidden OS/GPU/UI/script dependency",
                )

            script = (
                "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
                "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
            )
            imports = json.loads(run(label + "_imports", "node", "-e", script, exe.with_suffix(".wasm")))
            allowed_wasm = {
                "exit",
                "__handle_stack_overflow",
                "emscripten_memcpy_big",
                "emscripten_resize_heap",
                "fd_write",
                "fd_close",
                "fd_seek",
            }
            require(all(item["name"] in allowed_wasm for item in imports), f"{label} unexpected wasm imports: {imports}")

        rows = re.findall(
            r"^tick=(\d+) alive=(\d+) spawned=(\d+) dropped=(\d+) ribbon=(\d+) hash=([\da-f]{16})$",
            results[abi][0],
            re.M,
        )
        require(len(rows) == 12, f"expected 12 simulation trace rows, got {len(rows)}")
        for idx, (tick, alive, spawned, dropped, ribbon, _) in enumerate(rows, start=1):
            require(int(tick) == idx, f"unexpected tick {tick} at row {idx}")
            require(int(alive) <= 12, f"alive exceeded maxParticles budget at tick {idx}")
        require(int(rows[-1][3]) > 0, "expected droppedSpawns > 0 under tight budget")
        require(int(rows[-1][4]) >= 2, "expected ribbon points >= 2")
        require(
            re.search(r"NOVA_VFX2D_TESTS groups=5 checks=\d+ failures=0 leaks=0", results[abi][0]),
            f"{abi} test summary check failed",
        )
        require(results[abi][1] == "NOVA_VFX_PURITY ok", f"{abi} purity probe output mismatch")

    print("PASS headers=4 target=wasm deterministic outputs, wasm imports clean")


if __name__ == "__main__":
    main()
