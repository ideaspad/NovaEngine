"""Isolated Emscripten WASM acceptance for TASK-005-09 (DIAG-01..06, ADR-0021)."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/diagnostics"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_diagnostics_tests", "nova_diagnostics_purity_probe", "nova_diagnostics_bench")
PROFILES = ("DEBUG", "DEVELOPMENT", "SHIPPING")


def require(value, detail):
    if not value:
        raise RuntimeError(str(detail))


def extract_symbol_lines(nm_output):
    """Return symbol names from nm output (excluding archive member header lines ending with ':')."""
    names = []
    for raw in nm_output.splitlines():
        line = raw.strip()
        if not line or line.endswith(":"):
            continue
        # Typical nm line: "<addr> <type> <symbol>" or "         U <symbol>"
        m = re.match(r"^(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(.+)$", line)
        if m:
            names.append(m.group(2))
    return names


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT.parent), "use an out-of-tree directory")
    out.mkdir(parents=True, exist_ok=True)

    env = dict(os.environ)
    existing_path = env.get("PATH", "")
    tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if tc_root:
        root_path = Path(tc_root)
        tc_candidates = (
            root_path / "emsdk" / "install" / "emscripten",
            root_path / "emsdk" / "install" / "bin",
            root_path / "emsdk" / "upstream" / "emscripten",
            root_path / "emsdk" / "upstream" / "bin",
            root_path,
        )
        tc_parts = [str(p) for p in tc_candidates if p.is_dir()]
        em_cfg = root_path / "emsdk" / ".emscripten"
        if em_cfg.is_file():
            env["EM_CONFIG"] = str(em_cfg)
        existing_entries = [
            p for p in existing_path.split(os.pathsep)
            if p and not p.strip(' "').upper().startswith("F:")
        ]
        ordered = [*tc_parts, *existing_entries]
    else:
        existing_entries = [p for p in existing_path.split(os.pathsep) if p]
        fallback_parts = [
            candidate
            for candidate in ("F:/emsdk/upstream/emscripten", "F:/emsdk/upstream/bin", "F:/ninja-win")
            if Path(candidate).is_dir()
        ]
        ordered = [*existing_entries, *fallback_parts]
    seen = set()
    deduped = []
    for entry in ordered:
        key = os.path.normcase(os.path.normpath(entry))
        if key not in seen:
            seen.add(key)
            deduped.append(entry)
    full_path = os.pathsep.join(deduped)
    env.update(PATH=full_path, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")

    def run(name, *args):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0], path=full_path) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        result = subprocess.run(cmd, cwd=out, env=env, timeout=240, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode:
            print(data[-4000:])
        result.check_returncode()
        return data

    require("26.8.1" in run("node", "node", "--version"), "Node version")

    headers = sorted(MODULE.glob("*.hpp"))
    require(len(headers) == 6, f"expected 6 public headers in engine/diagnostics/, got {len(headers)}")
    all_sources = [*headers, *sorted(MODULE.glob("*.cpp")), *sorted(HERE.glob("*.hpp")), *sorted(HERE.glob("*.cpp"))]
    for source in all_sources:
        text = source.read_text(encoding="utf-8")
        require(
            not re.search(
                r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_[\w]+)\b)|"
                r"#include\s*<(vector|map|unordered_map|set|array|string|string_view|memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|thread|mutex)>",
                text,
            ),
            f"forbidden STL usage in {source}",
        )

    # Standalone header compilation on em++ in BOTH Development and Shipping modes.
    for abi, compiler, version in (("wasm", "em++", "3.1.41"),):
        require(version in run(abi + "_version", compiler, "--version"), f"{abi} compiler version")
        include = ["-I" + str(ROOT / "engine" / p) for p in ("diagnostics", "foundation")]
        for hdr_mode, extra in (("dev", []), ("ship", ["-DNOVA_DIAG_SHIPPING=1"])):
            for header in headers:
                path = out / f"{header.stem}_{hdr_mode}_header.cpp"
                path.write_text(f'#include "{header.name}"\n', encoding="utf-8")
                trace = run(
                    f"{abi}_{hdr_mode}_{header.stem}_header",
                    compiler,
                    *FLAGS,
                    *extra,
                    *include,
                    "-H",
                    "-c",
                    path,
                    "-o",
                    out / f"{abi}_{hdr_mode}_{header.stem}.o",
                )
                require(
                    not re.search(
                        r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|renderer_2d|render_core|scene|camera|scripting|ui|platform)[/\\\s]?",
                        trace,
                        re.I,
                    ),
                    f"forbidden transitive dependency in {header.name} ({abi}/{hdr_mode})",
                )

    det_results = {profile: {} for profile in PROFILES}
    bench_checksums = set()
    bench_summary = {}

    for profile in PROFILES:
        abi = "wasm"
        tag = f"{abi}_{profile.lower()}"
        print(f"Building {tag}", flush=True)
        build = out / tag
        run(
            tag + "_configure",
            "emcmake",
            "cmake",
            "-G",
            "Ninja",
            "-S",
            MODULE,
            "-B",
            build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DNOVA_DIAG_PROFILE_MODE={profile}",
        )
        run(tag + "_build", "cmake", "--build", build, "--target", *TARGETS, "--parallel", "6", "--verbose")

        # Strict link boundary: nova_diagnostics links ONLY nova_foundation.
        direct_links = (build / "links.txt").read_text(encoding="utf-8").strip()
        require(direct_links == "nova_foundation", f"unexpected nova_diagnostics direct links: {direct_links}")

        # Verify compile flags on all own translation units.
        commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
        own = [
            item
            for item in commands
            if any(Path(item["file"]).resolve().is_relative_to(folder) for folder in (MODULE, HERE))
        ]
        require(len(own) == 8, f"expected 8 own translation units in {tag}, got {len(own)}")
        for item in own:
            tokens = item["command"].split()
            require(all(flag in tokens for flag in FLAGS), f"missing required compile flags in {item['file']}")

        # Symbol table checks on libnova_diagnostics.a via llvm-nm.
        lib_syms_raw = run(tag + "_lib_symbols", "llvm-nm", "-C", build / "libnova_diagnostics.a")
        lib_syms = extract_symbol_lines(lib_syms_raw)
        require(
            not any(
                re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", s)
                for s in lib_syms
            ),
            f"forbidden STL symbol in {tag}/libnova_diagnostics.a",
        )
        if profile == "SHIPPING":
            bad_dd_lib = [s for s in lib_syms if re.search(r"DebugDraw", s, re.I)]
            bad_sc_lib = [s for s in lib_syms if re.search(r"ScopedCpuZone", s, re.I)]
            require(not bad_dd_lib, f"Shipping {tag}/libnova_diagnostics.a leaked DebugDraw symbols: {bad_dd_lib}")
            require(not bad_sc_lib, f"Shipping {tag}/libnova_diagnostics.a leaked ScopedCpuZone symbols: {bad_sc_lib}")
        else:
            has_dd_lib = any(re.search(r"DebugDrawCollector", s) for s in lib_syms)
            require(has_dd_lib, f"{tag}/libnova_diagnostics.a missing expected DebugDrawCollector symbols")

        det_results[profile][abi] = []
        for target in TARGETS:
            exe = build / (target + ".js")
            label = f"{tag}_{target}"
            text = run(label, "node", exe)
            print(text, flush=True)

            # Link map purity check.
            link_map = (build / (target + ".map")).read_text(errors="replace")
            require(
                not re.search(
                    r"libnova_(?:renderer_2d|render_core|scene|camera_2d|kernel|platform_core|ui|script|rhi|vfx|save)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                    link_map,
                    re.I,
                ),
                f"{label} link map contains forbidden dependency",
            )

            # Shipping object symbol check: ZERO DebugDraw / ScopedCpuZone symbols in Shipping objects!
            if profile == "SHIPPING":
                obj_candidates = list((build / "tests").rglob(f"*{target}*.o")) + list(
                    (build / "tests").rglob("*.cpp.o")
                )
                for obj in obj_candidates:
                    obj_syms_raw = run(f"{label}_{obj.stem}_symbols", "llvm-nm", "-C", obj)
                    obj_syms = extract_symbol_lines(obj_syms_raw)
                    bad_dd_obj = [s for s in obj_syms if re.search(r"DebugDraw", s, re.I)]
                    bad_sc_obj = [s for s in obj_syms if re.search(r"ScopedCpuZone", s, re.I)]
                    require(not bad_dd_obj, f"Shipping {obj} leaked DebugDraw symbols: {bad_dd_obj}")
                    require(not bad_sc_obj, f"Shipping {obj} leaked ScopedCpuZone symbols: {bad_sc_obj}")

            # WASM import purity check.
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
            if target == "nova_diagnostics_bench":
                allowed_wasm.update({"clock_time_get", "emscripten_get_now", "_emscripten_get_now_is_monotonic"})
            require(
                all(item["name"] in allowed_wasm for item in imports),
                f"{label} unexpected wasm imports: {imports}",
            )

            if target == "nova_diagnostics_tests":
                require(
                    re.search(
                        rf"NOVA_DIAGNOSTICS_TESTS profile={profile.title()} groups=5 checks=\d+ failures=0 leaks=0",
                        text,
                    ),
                    f"{label} test summary check failed",
                )
                text_repeat = run(label + "_repeat", "node", exe)
                require(text == text_repeat, f"{label} non-deterministic repeat output")
                det_results[profile][abi].append(text)
            elif target == "nova_diagnostics_purity_probe":
                expected_draw_eval = 0 if profile == "SHIPPING" else 1
                require(
                    re.search(
                        rf"NOVA_DIAG_PURITY profile={profile.title()} tag=nova_diagnostics/0\.4-{profile.lower()} draw_eval={expected_draw_eval} verify_eval=1 leaks=0 ok",
                        text,
                    ),
                    f"{label} purity probe output mismatch",
                )
                det_results[profile][abi].append(text)
            elif target == "nova_diagnostics_bench":
                require("ok=1" in text and "leaks=0" in text, f"{label} bench check failed")
                for m in re.finditer(
                    r"BENCH_MODE .*?mode=(\S+) rounds=(\d+) frames_per_round=(\d+) samples=(\d+).*?checksum=([0-9a-f]{16})",
                    text,
                ):
                    require(
                        int(m.group(4)) == int(m.group(2)) * int(m.group(3)),
                        f"{label} {m.group(1)} discarded samples (expected all rounds retained)",
                    )
                    bench_checksums.add(m.group(5))
                require("BENCH_RAW_ROUNDS" in text, f"{label} missing raw round samples")
                if profile in ("DEVELOPMENT", "SHIPPING"):
                    bench_summary[tag] = text

    # Identical deterministic simulation workload checksum across Debug/Development ON/OFF & Shipping on WASM.
    require(len(bench_checksums) == 1, f"bench workload checksum mismatch across modes: {bench_checksums}")

    summary_path = out / "summary.json"
    summary_path.write_text(
        json.dumps(
            {
                "headers_checked": len(headers),
                "profiles": list(PROFILES),
                "bench_workload_checksum": next(iter(bench_checksums)),
                "deterministic_results": det_results,
                "bench_summary": bench_summary,
            },
            indent=2,
        ),
        encoding="utf-8",
    )
    print(
        f"PASS headers={len(headers)} profiles={len(PROFILES)} wasm deterministic outputs, "
        f"shipping 0 DebugDraw symbols, wasm imports clean, bench_checksum={next(iter(bench_checksums))}"
    )


if __name__ == "__main__":
    main()
