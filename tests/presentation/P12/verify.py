"""P12 standalone verification driver (P12.a-P12.d): ADR-0012 STL audit, header purity,
link-graph & symbol separation, Emscripten WASM build & Node test execution, and host CLI smoke."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
VFX_DIR = ROOT / "engine/vfx"

FORBIDDEN_STL_RE = re.compile(
    r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_[\w]+)\b)|"
    r"#include\s*<(vector|map|unordered_map|set|array|string|string_view|memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream)>"
)
FORBIDDEN_HEADER_DEP_RE = re.compile(
    r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|renderer_2d|render_core|scene|camera|scripting|ui|platform)[/\\\s]?",
    re.I,
)
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()


def require(cond, msg):
    if not cond:
        raise RuntimeError(str(msg))


def run_cmd(cmd, env, cwd=None):
    proc = subprocess.run(cmd, env=env, cwd=cwd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Command failed ({proc.returncode}): {' '.join(map(str, cmd))}\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    return proc.stdout


def prepare_env(out: Path):
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    # If em++ is already configured in the caller's environment (e.g. C:\nv41sdk\private.ps1),
    # keep that exact toolchain intact so EM_CONFIG / LLVM versions stay matched!
    if shutil.which("em++", path=env.get("PATH", "")) is not None:
        return env
    extra = []
    tc = Path.home() / ".nova_toolchains"
    if tc.is_dir():
        for sub in ("bin", "ninja", "ninja-win", "emsdk/install/emscripten", "emsdk/install/bin",
                    "emsdk/upstream/emscripten", "emsdk/upstream/bin"):
            cand = tc / sub
            if cand.is_dir():
                extra.append(str(cand))
        if not env.get("EM_CONFIG") and (tc / "emsdk/.emscripten").is_file():
            env["EM_CONFIG"] = str(tc / "emsdk/.emscripten")
        if not env.get("EM_CACHE") and (tc / "emsdk/cache").is_dir():
            env["EM_CACHE"] = str(tc / "emsdk/cache")
    if extra:
        env["PATH"] = os.pathsep.join([*extra, env.get("PATH", "")])
    return env


def audit_zero_stl():
    sources = [
        *sorted(VFX_DIR.glob("*.hpp")),
        *sorted(VFX_DIR.glob("*.cpp")),
        *sorted((VFX_DIR / "data").glob("*.hpp")),
        *sorted((VFX_DIR / "data").glob("*.cpp")),
        *sorted(HERE.glob("*.hpp")),
        *sorted(HERE.glob("*.cpp")),
    ]
    for src in sources:
        txt = src.read_text(encoding="utf-8")
        m = FORBIDDEN_STL_RE.search(txt)
        require(m is None, f"ADR-0012 forbidden STL usage in {src}: {m.group(0) if m else ''}")
    return len(sources)


def check_standalone_headers(out: Path, env: dict):
    emxx = shutil.which("em++", path=env["PATH"])
    require(emxx is not None, "em++ not found in toolchain PATH")
    inc = ["-I" + str(ROOT / "engine" / p) for p in ("vfx", "foundation", "rendering/rhi")]
    headers = sorted(VFX_DIR.glob("*.hpp"))
    hdr_dir = out / "header_checks"
    hdr_dir.mkdir(parents=True, exist_ok=True)
    for h in headers:
        tu = hdr_dir / f"{h.stem}_hdr.cpp"
        obj = hdr_dir / f"{h.stem}_hdr.o"
        tu.write_text(f'#include "{h.name}"\n', encoding="utf-8")
        proc = subprocess.run([emxx, *FLAGS, *inc, "-H", "-c", str(tu), "-o", str(obj)],
                              env=env, capture_output=True, text=True)
        require(proc.returncode == 0, f"Standalone header compile failed for {h.name}:\n{proc.stderr}")
        m = FORBIDDEN_HEADER_DEP_RE.search(proc.stderr)
        require(m is None, f"Forbidden transitive header in {h.name}: {m.group(0) if m else ''}")
    return [h.name for h in headers]


def verify_emitter_cli(node, cli_js, out, env, fixtures):
    """Use the exact schema-1 loader that runs at startup. Schema-2 goes through NEF1."""
    emitter = {
        "schema": 1, "name": "spark", "emitterId": 73, "maxParticles": 128,
        "lifetimeMin": 0.45, "lifetimeMax": 0.8,
        "initialSizeMin": [4, 4], "initialSizeMax": [9, 9],
        "outputs": [{"type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle"}],
    }

    def encode(**changes):
        return (json.dumps({**emitter, **changes}, separators=(",", ":")) + "\n").encode()

    source = out / "emitter.json"
    cmd = [node, str(cli_js), "validate-emitter", str(source)]
    valid = encode()
    linear = encode(outputs=[dict(type="canvas_quad", samplerKey="linear", pipelineKey="quad")])
    for data in (valid, linear, valid.ljust(256 * 1024, b" ")):
        source.write_bytes(data)
        result = json.loads(run_cmd(cmd, env))
        require(result == {"ok": True, "kind": "vfx-emitter", "sourceSha256": hashlib.sha256(data).hexdigest()},
                f"Unexpected emitter validation: {result}")
    rejected = {
        "scalarInsteadOfVector": encode(initialSizeMin=4),
        "forcedGpu": encode(simMode="force_gpu"),
        "badSampler": encode(outputs=[dict(type="canvas_quad", samplerKey="linear_mistyped")]),
        "badPipeline": encode(outputs=[dict(type="canvas_quad", pipelineKey="quad2")]),
        "wrongPipeline": encode(outputs=[dict(type="canvas_quad", pipelineKey="trail")]),
        "groupConflict": encode(outputs=[dict(type="canvas_quad", groupOrder=0),
                                         dict(type="canvas_quad", groupOrder=0, sortBackToFront=False)]),
        "badLifetime": encode(lifetimeMin=-1),
        "duplicate": b'{"schema":1,' + valid[1:],
        "singleNode": (fixtures / "effect_single_node_v2.json").read_bytes(),
        "fourNode": (fixtures / "effect_four_node_v2.json").read_bytes(),
        "oversize": valid.ljust(256 * 1024 + 1, b" "),
    }
    for name, data in rejected.items():
        source.write_bytes(data)
        proc = subprocess.run(cmd, env=env, capture_output=True, text=True)
        expected = 3 if name == "oversize" else 1
        reason = "failed to read input file" if name == "oversize" else "VFX emitter rejected"
        require(proc.returncode == expected and not proc.stdout.strip() and reason in proc.stderr,
                f"{name} should fail closed, got {proc.returncode}: {proc.stdout} {proc.stderr}")
    source.write_bytes(valid)
    print(f"[P12.b] validate-emitter PASS (exact source hash, 256 KiB boundary, {len(rejected)} rejections)")
    return {"valid": 3, "rejected": sorted(rejected)}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True, help="Out-of-tree build & evidence directory")
    args = parser.parse_args()

    out = Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = prepare_env(out)

    stl_checked = audit_zero_stl()
    print(f"[P12] ADR-0012 zero-STL check PASS ({stl_checked} files)")

    headers = check_standalone_headers(out, env)
    print(f"[P12] Standalone header purity PASS ({', '.join(headers)})")

    build_dir = out / "build_wasm"
    emcmake = shutil.which("emcmake", path=env["PATH"])
    cmake = shutil.which("cmake", path=env["PATH"])
    node = shutil.which("node", path=env["PATH"])
    require(emcmake and cmake and node, f"Missing tools: emcmake={emcmake}, cmake={cmake}, node={node}")

    run_cmd([emcmake, cmake, "-G", "Ninja", "-S", str(HERE), "-B", str(build_dir),
             "-DCMAKE_BUILD_TYPE=Release"], env)
    run_cmd([cmake, "--build", str(build_dir), "--target",
             "nova_p12_vfx_tests", "nova_p12_runtime_purity_probe", "nova_vfx_cook_cli",
             "--parallel", "4"], env)

    # Verify P12.a link boundaries
    links_plan = (build_dir / "vfx/links_plan.txt").read_text(encoding="utf-8").strip()
    links_cpu = (build_dir / "vfx/links_cpu.txt").read_text(encoding="utf-8").strip()
    links_cook = (build_dir / "vfx/links_host_cook.txt").read_text(encoding="utf-8").strip()
    require(links_plan == "nova_foundation", f"Unexpected nova_vfx_plan links: {links_plan}")
    require(links_cpu == "nova_vfx_plan;nova_foundation;nova_rhi", f"Unexpected nova_vfx_cpu links: {links_cpu}")
    require(links_cook == "nova_vfx_plan;nova_foundation", f"Unexpected nova_vfx_host_cook links: {links_cook}")
    print(f"[P12.a] Link-graph isolation PASS (plan={links_plan}, cpu={links_cpu}, cook={links_cook})")

    # Verify runtime CPU library contains ZERO host JSON / compiler symbols!
    nm = shutil.which("llvm-nm", path=env["PATH"]) or shutil.which("emnm", path=env["PATH"])
    if nm:
        cpu_syms = run_cmd([nm, "-C", str(build_dir / "vfx/libnova_vfx_cpu.a")], env)
        for forbidden in ("ScanEffectSourceJson", "CompileEffectSourceToNef1", "LoadEffectFromJson",
                          "LoadEmitterFromJson", "StrictJsonScanner", "JsonReader"):
            require(forbidden not in cpu_syms, f"Host JSON/compiler symbol leaked into nova_vfx_cpu: {forbidden}")
        print("[P12.a] Symbol audit PASS (0 host JSON/compiler symbols in libnova_vfx_cpu.a)")

    # Run runtime purity probe and full P12 test suite
    purity_out = run_cmd([node, str(build_dir / "nova_p12_runtime_purity_probe.js")], env)
    print(purity_out.strip())
    tests_out = run_cmd([node, str(build_dir / "nova_p12_vfx_tests.js")], env)
    print(tests_out.strip())

    # End-to-end CLI smoke test against frozen P00 4-node fixture!
    fixture = ROOT / "tests/presentation/contracts/fixtures/effect_four_node_v2.json"
    require(fixture.is_file(), f"P00 fixture missing: {fixture}")
    cli_js = build_dir / "vfx/nova_vfx_cook_cli.js"
    emitter_results = verify_emitter_cli(node, cli_js, out, env, fixture.parent)
    single = fixture.parent / "effect_single_node_v2.json"
    single_scan = json.loads(run_cmd([node, str(cli_js), "scan", str(single), "ab00000000000002"], env))
    require(single_scan["ok"] and single_scan["emitters"] == 1, f"Single-node scan unexpected: {single_scan}")
    blob_out = out / "four_node_cli.nbl1"
    scan_json = json.loads(run_cmd([node, str(cli_js), "scan", str(fixture), "ab00000000000001"], env))
    require(scan_json["ok"] and scan_json["emitters"] == 4, f"CLI scan unexpected: {scan_json}")
    comp_json = json.loads(run_cmd([node, str(cli_js), "compile", str(fixture), str(blob_out), "--test-reflection"], env))
    require(comp_json["ok"] and comp_json["blobBytes"] == 1092 and comp_json["bodyBytes"] == 1088, f"CLI compile unexpected: {comp_json}")
    expected_sha = "af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb"
    actual_sha = hashlib.sha256(blob_out.read_bytes()).hexdigest()
    require(actual_sha == expected_sha and comp_json["envelopeSha256"] == expected_sha,
            f"CLI SHA-256 mismatch: {actual_sha}")
    rb_json = json.loads(run_cmd([node, str(cli_js), "readback", str(blob_out), expected_sha], env))
    require(rb_json["ok"] and rb_json["groups"] == 3 and rb_json["nodes"] == 4, f"CLI readback unexpected: {rb_json}")
    print(f"[P12.b] Host CLI scan/compile/readback PASS against P00 fixture (1092B sha256={actual_sha})")

    # Summary JSON
    summary = {
        "status": "PASS",
        "stlCheckedFiles": stl_checked,
        "standaloneHeaders": headers,
        "links": {"plan": links_plan, "cpu": links_cpu, "host_cook": links_cook},
        "purityProbe": purity_out.strip(),
        "p12Tests": tests_out.strip(),
        "emitterCli": emitter_results,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"[P12] ALL CHECKS PASSED -> {out / 'summary.json'}")


if __name__ == "__main__":
    main()
