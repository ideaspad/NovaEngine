"""Standalone P07 (Presentation Asset Catalog, NPAC/NBL1/NSM1/NAT2/NPTR/NEF1/SPN1) verifier."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
ASSET_DIR = ROOT / "engine" / "asset"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti".split()


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def discover_emscripten_env(out: Path) -> dict[str, str]:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    if not shutil.which("em++", path=env.get("PATH")):
        # Prefer C:\nv41sdk if present, else dotnet Emscripten pack (matching engine/asset/verify.py).
        nv41_em = Path(r"C:\nv41sdk\emsdk\upstream\emscripten")
        dotnet_sdk = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
        dotnet_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
        dotnet_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
        if (dotnet_sdk / "emscripten" / "em++.bat").is_file():
            env["PATH"] = f"{dotnet_sdk / 'emscripten'}{os.pathsep}{dotnet_sdk / 'bin'}{os.pathsep}" + env.get("PATH", "")
            if not env.get("EM_CONFIG") and dotnet_cache.is_dir():
                cfg = out / "emconfig.py"
                node_js = shutil.which("node", path=env.get("PATH")) or "node"
                cfg.write_text(
                    f"LLVM_ROOT = r'{dotnet_sdk / 'bin'}'\n"
                    f"BINARYEN_ROOT = r'{dotnet_sdk}'\n"
                    f"NODE_JS = r'{node_js}'\n"
                    f"CACHE = r'{dotnet_cache}'\n"
                    f"FROZEN_CACHE = True\n",
                    encoding="ascii",
                )
                env["EM_CONFIG"] = str(cfg)
                env["EM_CACHE"] = str(dotnet_cache)
                env["EM_FROZEN_CACHE"] = "1"
            if dotnet_py.is_file():
                env["EMSDK_PYTHON"] = str(dotnet_py)
        elif (nv41_em / "em++.bat").is_file():
            env["PATH"] = f"{nv41_em}{os.pathsep}" + env.get("PATH", "")
    if not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def audit_zero_stl() -> None:
    files = [
        ASSET_DIR / "presentation_catalog.hpp",
        ASSET_DIR / "presentation_catalog.cpp",
        HERE / "test_p07_asset_read.cpp",
        HERE / "test_p07_p01_alignment.cpp",
    ]
    pattern = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|thread|this_thread)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|functional|list|deque)>"
    )
    for f in files:
        text = f.read_text(encoding="utf-8")
        m = pattern.search(text)
        require(m is None, f"ADR-0012 STL violation in {f}: {m.group(0) if m else ''}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT), "output must be out-of-tree")
    out.mkdir(parents=True, exist_ok=True)

    audit_zero_stl()
    env = discover_emscripten_env(out)

    def run(name: str, *args) -> str:
        cmd = [str(a) for a in args]
        cmd[0] = shutil.which(cmd[0], path=env.get("PATH")) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        res = subprocess.run(cmd, cwd=out, env=env, timeout=240, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / f"{name}.log").write_bytes(res.stdout)
        text = res.stdout.decode(errors="replace").replace("\r", "").strip()
        if res.returncode != 0:
            print(text[-4000:], file=sys.stderr)
        res.check_returncode()
        return text

    # 1. Standalone header compile check (ZERO RHI, ZERO Scene, ZERO Spine, ZERO platform headers)
    inc_core = [f"-I{ROOT / 'engine' / 'asset'}", f"-I{ROOT / 'engine' / 'foundation'}"]
    hdr_probe = out / "p07_header_probe.cpp"
    hdr_probe.write_text('#include "presentation_catalog.hpp"\n', encoding="utf-8")
    trace = run("header_probe", "em++", *FLAGS, *inc_core, "-H", "-c", hdr_probe, "-o", out / "p07_header_probe.o")
    require(
        not re.search(
            r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|scene|rhi|kernel|platform|scripting|backends|ui|spine)[/\\\s]?",
            trace,
            re.I,
        ),
        "forbidden upward/platform/RHI/Spine dependency in presentation_catalog.hpp",
    )

    # 2. Configure, build, and run tests/presentation/P07 via CMake + Ninja (Emscripten WASM)
    build_dir = out / "wasm_build"
    run("cmake_configure", "emcmake", "cmake", "-G", "Ninja", "-S", HERE, "-B", build_dir)
    run("cmake_build", "cmake", "--build", build_dir, "--target", "nova_p07_asset_read_tests",
        "nova_p07_p01_alignment", "--parallel", "4")

    # 3. Verify libnova_asset.a links ONLY nova_foundation and leaks ZERO STL / RHI / Scene / Spine symbols
    links_txt = (build_dir / "nova_asset" / "asset_links.txt").read_text(encoding="utf-8").strip()
    require(links_txt == "nova_foundation", f"unexpected nova_asset links: {links_txt}")
    symbols = run("asset_symbols", "llvm-nm", "-C", build_dir / "nova_asset" / "libnova_asset.a")
    require(
        not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|function|shared_ptr)<", symbols),
        "STL symbol leaked into libnova_asset.a",
    )
    require(
        not re.search(r"nova::(?:rhi|scene|spine)::|spine::", symbols),
        "RHI/Scene/Spine symbol leaked into libnova_asset.a",
    )

    # 4. Run P07 test executables in Node
    output = run("run_p07", "node", build_dir / "nova_p07_asset_read_tests.js")
    print(output)
    require("NOVA_P07_ASSET_READ_TESTS groups=9" in output and "leaks=0" in output, "P07 test assertion mismatch")
    align_out = run("run_p07_p01_align", "node", build_dir / "nova_p07_p01_alignment.js")
    print(align_out)
    require("NOVA_P07_P01_ALIGNMENT PASS" in align_out, "P07<->P01 alignment test failed")
    print("PASS P07 verification (zero-STL, zero-RHI, zero-Spine, P01-aligned, 9/9 test groups, 0 leaks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
