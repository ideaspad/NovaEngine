"""PROBE-08 Real Hardware GPU Capture Correlation & Negative Rejection Verifier.

Runs real Chrome WebGL2 (Emscripten wasm32) hardware GPU readback through
LocalProbe + GpuCaptureSource + real RmlUi 6.1 DOM + tools/qa_cli verify-gpu-capture.
"""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
from typing import Any

try:
    from PIL import Image
except ImportError:
    Image = None

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = Path("C:/AA/.temp/NovaEngine")
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_probe08_gpu"
DEFAULT_TOOLCHAIN = BASE / "TASK-008-03/toolchain"
RMLUI_DIR = Path(os.environ.get("RMLUI_SOURCE_DIR") or (BASE / "deps/rmlui-58c75153"))
SDK = Path(os.environ.get("VULKAN_SDK") or (BASE / "tools/vulkan-sdk-1.4.363.1"))
SLANG = Path(os.environ.get("NOVA_SLANGC") or os.environ.get("NOVA_SLANG") or shutil.which("slangc") or (BASE / "tools/slang-2026.24/bin/slangc.exe"))
CROSS = Path(os.environ.get("NOVA_SPIRV_CROSS") or shutil.which("spirv-cross") or (SDK / "Bin/spirv-cross.exe"))
VAL = Path(os.environ.get("NOVA_SPIRV_VAL") or shutil.which("spirv-val") or (SDK / "Bin/spirv-val.exe"))
CHROME = Path(os.environ.get("NOVA_CHROME") or "C:/Program Files/Google/Chrome/Application/chrome.exe")
QA_CLI = ROOT / "tools/qa_cli/nova_qa.py"

RHI = runpy.run_path(str(ROOT / "tests/rhi/verify.py"))

STL_FORBIDDEN_RE = re.compile(
    r"std::(?!(?:atomic(?:_flag|_ref)?|memory_order_\w+|move|forward|exchange|swap|launder|declval|"
    r"initializer_list|nothrow|thread|mutex|unique_lock|lock_guard|condition_variable|"
    r"is_\w+|enable_if\w*|conditional\w*|remove_\w+|add_\w+|decay\w*|underlying_type\w*|"
    r"true_type|false_type|integral_constant|nullptr_t|size_t|ptrdiff_t|byte|numeric_limits)\b)|"
    r"#include\s*<(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream)>",
)
STL_SYMBOL_RE = re.compile(
    r"std::(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<"
)
SOFTWARE_RENDERER_TOKENS = (
    "swiftshader",
    "llvmpipe",
    "lavapipe",
    "software",
    "microsoft basic render",
    "warp",
)


def is_hardware_renderer(renderer: str) -> bool:
    if not isinstance(renderer, str) or not renderer.strip():
        return False
    lowered = renderer.lower()
    return not any(tok in lowered for tok in SOFTWARE_RENDERER_TOKENS)


def require(cond: Any, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def save_json(path: Path, data: Any) -> None:
    path.write_text(json.dumps(data, indent=2, sort_keys=True, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


class Runner:
    def __init__(self, out_dir: Path) -> None:
        self.out = out_dir
        self.run = Path(tempfile.mkdtemp(prefix="run-", dir=out_dir))
        tc_env = os.environ.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        self.tc = Path(tc_env) if tc_env else (DEFAULT_TOOLCHAIN if DEFAULT_TOOLCHAIN.is_dir() else None)
        path_env = os.environ.get("PATH", "")

        def resolve_tool(name: str, tc_rel: str | None = None) -> Path | None:
            if self.tc is not None and tc_rel:
                cand = self.tc / tc_rel
                if cand.is_file():
                    return cand
            found = shutil.which(name, path=path_env)
            return Path(found) if found else None

        self.emxx = resolve_tool("em++", "emsdk/install/emscripten/em++.bat")
        self.emcmake = resolve_tool("emcmake", "emsdk/install/emscripten/emcmake.bat")
        self.cmake = resolve_tool("cmake")
        self.ninja = resolve_tool("ninja", "ninja.exe")
        self.nm = resolve_tool("llvm-nm", "emsdk/install/bin/llvm-nm.exe")
        self.em = self.emxx.parent if self.emxx is not None else None

        missing: list[str] = []
        if Image is None:
            missing.append("Pillow (pip install pillow)")
        if self.emxx is None:
            missing.append("em++")
        if self.emcmake is None:
            missing.append("emcmake")
        if self.cmake is None:
            missing.append("cmake")
        if self.ninja is None:
            missing.append("ninja")
        if not RMLUI_DIR.is_dir():
            missing.append(f"RMLUI_SOURCE_DIR ({RMLUI_DIR})")
        if not SLANG.is_file():
            missing.append(f"slangc ({SLANG})")
        if not CROSS.is_file():
            missing.append(f"spirv-cross ({CROSS})")
        if not VAL.is_file():
            missing.append(f"spirv-val ({VAL})")
        if not CHROME.is_file():
            missing.append(f"NOVA_CHROME ({CHROME})")
        require(not missing, f"missing prerequisites for probe08_gpu/verify.py: {', '.join(missing)}")

        # Respect external EM_CACHE if set; otherwise use isolated cache inside out_dir.
        env_em_cache = os.environ.get("EM_CACHE", "").strip()
        if env_em_cache:
            self.em_cache = Path(env_em_cache)
            self.em_cache.mkdir(parents=True, exist_ok=True)
        else:
            self.em_cache = self.out / "em_cache"
            seed_cache = self.em / "cache" if self.em is not None else None
            if seed_cache is not None and not (self.em_cache / "sysroot_install.stamp").is_file() and seed_cache.is_dir():
                shutil.copytree(seed_cache, self.em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("build", "*.lock"))
            self.em_cache.mkdir(parents=True, exist_ok=True)

        self.env = os.environ.copy()
        extra_paths = [str(p) for p in (self.em, self.ninja.parent if self.ninja else None, self.tc) if p is not None]
        inherited = [p for p in path_env.split(os.pathsep) if p]
        self.env.update(
            PATH=os.pathsep.join([*extra_paths, *inherited]),
            EM_CACHE=str(self.em_cache),
            TEMP=str(self.run),
            TMP=str(self.run),
            TMPDIR=str(self.run),
            PYTHONDONTWRITEBYTECODE="1",
        )
        if self.tc is not None:
            self.env["NOVA_TOOLCHAIN_ROOT"] = str(self.tc)
            tc_cfg = self.tc / "emsdk/.emscripten"
            if tc_cfg.is_file() and not self.env.get("EM_CONFIG"):
                self.env["EM_CONFIG"] = str(tc_cfg)
        print("Run:", self.run, flush=True)

    def execute(self, label: str, *args: Any, cwd: Path | None = None, expect_rc: int | None = 0) -> tuple[int, str]:
        cmd = RHI["wrap_command"](args)
        proc = subprocess.run(
            cmd,
            cwd=cwd or self.run,
            env=self.env,
            capture_output=True,
            encoding="utf-8",
            errors="replace",
            timeout=1800,
        )
        log = proc.stdout + ("\n--- stderr ---\n" + proc.stderr if proc.stderr else "")
        (self.run / f"{label}.log").write_text(log, encoding="utf-8")
        if expect_rc is not None and proc.returncode != expect_rc:
            raise RuntimeError(f"{label} failed (rc={proc.returncode}, expected={expect_rc}):\n{log[-4000:]}")
        return proc.returncode, proc.stdout.strip()

    def compile_shaders(self) -> dict[str, Any]:
        source = HERE / "shaders/probe_quad.slang"
        data: dict[str, Any] = {"source": sha256_file(source)}
        webgl2_modules: list[bytes] = []
        varyings = None
        for stage, short in (("vertex", "vert"), ("fragment", "frag")):
            key = f"probe_quad.{short}"
            spv = self.run / f"{key}.spv"
            glsl = self.run / f"{key}.glsl"
            self.execute(key, SLANG, source, "-entry", stage + "Main", "-stage", stage,
                         "-target", "spirv", "-profile", "spirv_1_3", "-O1", "-o", spv)
            require(spv.read_bytes()[4:8] == b"\x00\x03\x01\x00", f"{key}: SPIR-V 1.3 required")
            self.execute(key + ".val", VAL, "--target-env", "vulkan1.3", spv)
            _, refl_out = self.execute(key + ".reflect", CROSS, spv, "--reflect")
            refl = json.loads(refl_out)
            require(refl["entryPoints"] == [{"name": "main", "mode": short}], key)
            inputs = sorted((v["location"], v["type"]) for v in refl.get("inputs", []))
            outputs = sorted((v["location"], v["type"]) for v in refl.get("outputs", []))
            if short == "vert":
                require(inputs == [(0, "vec4"), (1, "vec4")], f"{key} inputs={inputs}")
                varyings = outputs
            else:
                require(inputs == varyings and outputs == [(0, "vec4")], f"{key} frag mismatch")
            flags = ["--fixup-clipspace"] if short == "vert" else []
            for loc, _ in varyings or []:
                flags.extend(["--rename-interface-variable", "out" if short == "vert" else "in", str(loc), f"varying{loc}"])
            self.execute(key + ".cross", CROSS, spv, "--es", "--version", "300", *flags, "--output", glsl)
            require(glsl.read_text(encoding="utf-8").startswith("#version 300 es"), f"{key} GLSL ES 300 required")
            data[key] = {"spv": sha256_file(spv), "glsl": sha256_file(glsl)}
            webgl2_modules.append(glsl.read_bytes())

        hdr = self.out / "shaders" / "webgl2" / "probe_gpu_shaders.hpp"
        hdr.parent.mkdir(parents=True, exist_ok=True)
        lines = [
            "#pragma once",
            '#include "text/string_view.hpp"',
            "namespace nova::probe08_gpu {",
            "struct OfflineShaders { StringView vert; StringView frag; };",
            "inline OfflineShaders GetOfflineShaders() noexcept {",
        ]
        for idx, blob in enumerate(webgl2_modules):
            lines.append(f"    alignas(4) static const unsigned char s{idx}[] = {{{','.join(map(str, blob))},0}};")
        lines.append("    return {StringView(reinterpret_cast<const char*>(s0), sizeof(s0) - 1u), "
                     "StringView(reinterpret_cast<const char*>(s1), sizeof(s1) - 1u)};")
        lines.extend(["}", "}", ""])
        body = "\n".join(lines)
        if not hdr.exists() or hdr.read_text(encoding="utf-8") != body:
            hdr.write_text(body, encoding="utf-8")
        return data

    def build(self) -> Path:
        label = "web"
        build_dir = self.out / f"build_{label}"
        cmake = [
            self.emcmake,
            "cmake", "-G", "Ninja", "-S", HERE, "-B", build_dir,
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DSHADER_DIR={(self.out / 'shaders').as_posix()}",
            f"-DRMLUI_SOURCE_DIR={RMLUI_DIR.as_posix()}",
            f"-DCMAKE_MAKE_PROGRAM={self.ninja.as_posix()}",
        ]
        print(f"Building {label}...", flush=True)
        self.execute(f"{label}_configure", *cmake)
        self.execute(f"{label}_build", "cmake", "--build", build_dir, "--target", "probe08_gpu", "-j", "6")

        # Audit zero-STL symbols in own objects + libnova_ai_probe.a.
        if self.nm is not None and self.nm.is_file():
            obj = next((build_dir / "CMakeFiles/probe08_gpu.dir").glob("probe08_*.cpp.o*"))
            ai_probe_lib = build_dir / "engine/ai_probe/libnova_ai_probe.a"
            _, syms = self.execute(f"{label}_nm", self.nm, "-C", obj, ai_probe_lib)
            require(not STL_SYMBOL_RE.search(syms), f"STL symbol leaked in {label} probe08_gpu/libnova_ai_probe")
        return build_dir / "bin"

    def run_chrome(self, web_bin: Path) -> dict[str, Any]:
        (web_bin / "harness.html").write_bytes((HERE / "harness.html").read_bytes())
        server = RHI["ResultServer"](web_bin)
        server.start()
        cmd = [
            str(CHROME), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist",
            "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
            f"--user-data-dir={self.run / 'chrome_profile'}",
            f"http://127.0.0.1:{server.port}/",
        ]
        save_json(self.run / "chrome_cmd.json", cmd)
        try:
            with (self.run / "chrome.log").open("wb") as lf:
                proc = subprocess.Popen(cmd, cwd=self.run, env=self.env, stdout=lf, stderr=lf)
                try:
                    require(server.event.wait(120), f"Chrome WebGL2 timeout: {server.requests}")
                finally:
                    if proc.poll() is None:
                        subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                                       capture_output=True, timeout=30, env=self.env)
                        if proc.poll() is None:
                            proc.kill()
                    try:
                        proc.wait(timeout=30)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=10)
        finally:
            server.stop()
        return server.result


def verify_frame_pixels(qa_dir: Path, raw_report: dict[str, Any], label: str) -> list[dict[str, Any]]:
    """Cross-verify real GPU RGBA8 PNG pixels directly against RmlUi DOM rects and game state."""
    expected_scores = (0, 10, 30)
    expected_ticks = (0, 1, 3)
    expected_seqs = (0, 4, 6)
    expected_score_widths = (40, 80, 160)
    shas: list[str] = []
    probes: list[dict[str, Any]] = []

    for idx, cap in enumerate(raw_report["captures"]):
        png_path = qa_dir / f"gpu_frame_{idx + 1:03d}.png"
        require(png_path.is_file(), f"{label}: missing archived PNG {png_path}")
        actual_sha = sha256_file(png_path)
        require(actual_sha == cap["pixels"]["sha256"], f"{label} frame {idx}: SHA-256 mismatch")
        shas.append(actual_sha)

        require(cap["gpuFrameId"] == idx + 1, f"{label} frame {idx}: gpuFrameId={cap['gpuFrameId']}")
        require(cap["simTick"] == expected_ticks[idx], f"{label} frame {idx}: simTick={cap['simTick']}")
        require(cap["inputSeq"] == expected_seqs[idx], f"{label} frame {idx}: inputSeq={cap['inputSeq']}")
        require(cap["score"] == expected_scores[idx], f"{label} frame {idx}: score={cap['score']}")
        require(cap.get("stateHash", 0) != 0, f"{label} frame {idx}: missing submit-time stateHash")
        require(cap.get("frozenScoreText") == f"Score: {expected_scores[idx]}",
                f"{label} frame {idx}: frozenScoreText={cap.get('frozenScoreText')!r}")
        obs = cap.get("observationMetrics") or {}
        require(obs.get("sourcePixelBytes") == 256 * 256 * 4
                and obs.get("deviceStagingBytes") == 256 * 256 * 4
                and obs.get("pngOutputBytes", 0) > 0
                and obs.get("peakObservationBytes") == obs["sourcePixelBytes"] + obs["pngOutputBytes"] + obs["deviceStagingBytes"]
                and obs.get("timingsAvailable") is True,
                f"{label} frame {idx}: invalid observationMetrics={obs}")
        if idx > 0:
            require(cap["domVersion"] > raw_report["captures"][idx - 1]["domVersion"],
                    f"{label} frame {idx}: domVersion did not increase")

        sx, sy, sw, sh = cap["scoreRect"]
        hx, hy, hw, hh = cap["domHitBox"]["rect"]
        require(sw == expected_score_widths[idx], f"{label} frame {idx}: RmlUi #score width={sw} != {expected_score_widths[idx]}")
        require(hw == 120 and hh == 44, f"{label} frame {idx}: RmlUi #hit size=({hw},{hh})")

        with Image.open(png_path) as img:
            require(img.size == (256, 256) and img.mode == "RGBA", f"{label} frame {idx}: size/mode={img.size}/{img.mode}")
            bg = img.getpixel((4, 4))
            score_inside = img.getpixel((sx + 4, sy + 4))
            score_right_in = img.getpixel((sx + sw - 4, sy + 4))
            score_right_out = img.getpixel((sx + sw + 4, sy + 4))
            hit_border = img.getpixel((hx + 2, hy + 2))
            hit_center = img.getpixel((hx + hw // 2, hy + hh // 2))
            px = 24 + (expected_ticks[idx] % 6) * 32
            player_px = img.getpixel((px + 12, 96 + 12))

        require(bg == (20, 28, 41, 255), f"{label} frame {idx}: bg={bg}")
        require(score_inside == (245, 190, 45, 255) and score_right_in == (245, 190, 45, 255),
                f"{label} frame {idx}: score bar pixels={score_inside}/{score_right_in}")
        require(score_right_out == bg, f"{label} frame {idx}: score bar overflow={score_right_out}")
        require(hit_border == (32, 130, 235, 255), f"{label} frame {idx}: hit button border={hit_border}")
        expected_hit_center = (220, 240, 255, 255) if expected_seqs[idx] > 0 else (32, 130, 235, 255)
        require(hit_center == expected_hit_center, f"{label} frame {idx}: hit center={hit_center} != {expected_hit_center}")
        expected_player = (64, 224, 128, 255) if expected_scores[idx] >= 30 else (48, 200, 235, 255)
        require(player_px == expected_player, f"{label} frame {idx}: player={player_px} != {expected_player}")

        probes.append({
            "frameId": cap["gpuFrameId"],
            "simTick": cap["simTick"],
            "inputSeq": cap["inputSeq"],
            "domVersion": cap["domVersion"],
            "stateHash": cap["stateHash"],
            "frozenScoreText": cap["frozenScoreText"],
            "observationMetrics": obs,
            "score": cap["score"],
            "scoreRect": cap["scoreRect"],
            "hitRect": cap["domHitBox"]["rect"],
            "sha256": actual_sha,
            "pixels": {
                "bg": list(bg),
                "scoreInside": list(score_inside),
                "scoreRightOut": list(score_right_out),
                "hitBorder": list(hit_border),
                "hitCenter": list(hit_center),
                "player": list(player_px),
            },
        })

    require(len(set(shas)) == 3, f"{label}: expected 3 distinct GPU PNG SHA-256 digests, got {shas}")
    return probes


def verify_qa_cli_negatives(runner: Runner, base_report: dict[str, Any]) -> dict[str, Any]:
    """Verify tools/qa_cli verify-gpu-capture rejects all 4 PROBE-08 negative classes."""
    cases = [
        ("neg_software_frame", lambda r: r["captures"][0].update({"captureSource": "software_offscreen"}),
         "UnsupportedPlatform", "software_frame_rejected"),
        ("neg_stale_device_epoch", lambda r: r["captures"][1].update({"deviceEpoch": r["deviceEpoch"] - 1}),
         "DeviceLost", "stale_device_epoch_rejected"),
        ("neg_missing_readback", lambda r: r["captures"][0].update({"pixels": None}),
         "UnsupportedPlatform", "missing_gpu_readback_rejected"),
        ("neg_cross_session_splice", lambda r: r["captures"][2].update({"sessionId": r["sessionId"] + 1}),
         "CrossContext", "cross_session_splice_rejected"),
        ("neg_cross_match_epoch", lambda r: r["captures"][2].update({"worldEpoch": r["worldEpoch"] + 1}),
         "CrossContext", "cross_session_splice_rejected"),
        ("neg_dom_snapshot_mismatch", lambda r: r["captures"][1]["sceneSnapshot"].update({"domVersion": 999}),
         "VersionMismatch", "scene_snapshot_correlation_mismatch"),
    ]
    results: dict[str, Any] = {}
    for name, mutator, exp_code, exp_err in cases:
        mutated = copy.deepcopy(base_report)
        mutator(mutated)
        rep_file = runner.run / f"{name}.json"
        save_json(rep_file, mutated)
        rc, _ = runner.execute(
            f"qa_cli_{name}",
            sys.executable, "-B", str(QA_CLI), "verify-gpu-capture",
            "--report", str(rep_file),
            "--expected-source", "gpu_webgl2",
            expect_rc=2,
        )
        log_text = (runner.run / f"qa_cli_{name}.log").read_text(encoding="utf-8")
        stderr_part = log_text.split("--- stderr ---\n", 1)[-1].strip()
        payload = json.loads(stderr_part)
        require(rc == 2 and payload.get("ok") is False and payload.get("code") == exp_code and payload.get("error") == exp_err,
                f"{name}: unexpected qa_cli response: {payload}")
        results[name] = {"rc": rc, "code": payload["code"], "error": payload["error"]}
    return results


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out = args.output.resolve()
    repo = ROOT.parent if (ROOT.parent / ".git").exists() else ROOT
    require(not out.is_relative_to(repo) and not repo.is_relative_to(out), f"--output must stay outside repository: {out}")
    out.mkdir(parents=True, exist_ok=True)

    # 1. Static zero-STL check across tests/probe08_gpu/ and engine/ai_probe/.
    scanned: list[str] = []
    for folder in (HERE, ROOT / "engine/ai_probe"):
        for src in sorted([*folder.glob("*.hpp"), *folder.glob("*.cpp")]):
            require(not STL_FORBIDDEN_RE.search(src.read_text(encoding="utf-8")), f"STL violation in {src}")
            scanned.append(src.relative_to(ROOT).as_posix())
    print(f"PASS zero-STL static scan ({len(scanned)} files)", flush=True)

    runner = Runner(out)
    # 2. Verify NOVA_SHIPPING=1 rejects both LocalProbe and WorldStateSource cleanly.
    inc_flags = [f"-I{(ROOT / 'engine' / p).as_posix()}" for p in
                 ("ai_probe", "scripting", "foundation", "scene", "kernel/core", "kernel/jobs", "platform/core")]
    for label, src, token in (
        ("shipping_negative", '#include "ai_probe.hpp"\nnova::probe::LocalProbe forbidden;\n', "LocalProbe"),
        ("shipping_negative_world", '#include "ai_probe.hpp"\nstruct S : nova::probe::WorldStateSource {};\n', "WorldStateSource"),
    ):
        ship_neg = runner.run / f"{label}.cpp"
        ship_neg.write_text(src, encoding="utf-8")
        rc_ship, _ = runner.execute(
            label,
            runner.emxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
            "-DNOVA_SHIPPING=1", *inc_flags, "-fsyntax-only", ship_neg,
            expect_rc=None,
        )
        ship_log = (runner.run / f"{label}.log").read_text(encoding="utf-8")
        require(rc_ship != 0 and token in ship_log, f"NOVA_SHIPPING=1 must reject {token}:\n{ship_log}")
        print(f"PASS NOVA_SHIPPING=1 rejected {token} registration", flush=True)

    # 3. Compile offline Slang -> SPIR-V 1.3 + GLSL ES 300 shaders.
    shader_info = runner.compile_shaders()
    print("PASS offline shaders compiled & validated (SPIR-V 1.3 + GLSL ES 300)", flush=True)

    # 4. Build & run Chrome WebGL2 real hardware GPU capture.
    web_bin = runner.build()
    browser = runner.run_chrome(web_bin)
    require(not browser.get("error") and browser.get("rc") == 0 and browser.get("glError") == 0
            and browser.get("lost") is False
            and "WebGL 2.0" in browser.get("version", "")
            and is_hardware_renderer(browser.get("renderer", ""))
            and any("PASS PROBE08_WEBGL2" in line for line in browser.get("logs", []))
            and any("live=0 pending=0" in line for line in browser.get("logs", []))
            and any("leaks=0 bytes=0 invalid=0" in line for line in browser.get("logs", [])),
            f"Chrome WebGL2 gate failed: { {k: v for k, v in browser.items() if k != 'reportJson'} }")
    gl_report_path = runner.run / "probe08_webgl2_report.json"
    gl_report = json.loads(browser["reportJson"])
    require(gl_report["negatives"].get("duplicateFrameCode") != 0
            and gl_report["negatives"].get("newEpochFrame1Accepted") is True,
            f"Same-epoch duplicate frame / new-epoch frame 1 check failed: {gl_report['negatives']}")
    save_json(gl_report_path, gl_report)

    qa_gl_dir = runner.run / "qa_gl"
    _, qa_gl_out = runner.execute(
        "qa_cli_webgl2",
        sys.executable, "-B", str(QA_CLI), "verify-gpu-capture",
        "--report", str(gl_report_path),
        "--expected-source", "gpu_webgl2",
        "--out", str(qa_gl_dir),
    )
    qa_gl_summary = json.loads(qa_gl_out)
    require(qa_gl_summary["ok"] is True and qa_gl_summary["captureSource"] == "gpu_webgl2"
            and qa_gl_summary["gpuReadback"] is True and len(qa_gl_summary["captures"]) == 3,
            f"qa_cli webgl2 verification failed: {qa_gl_summary}")
    gl_probes = verify_frame_pixels(qa_gl_dir, gl_report, "webgl2")
    print(f"PASS Chrome WebGL2 ({browser['renderer']}) GPU capture correlation (3 frames + 12 in-process negatives + qa_cli)", flush=True)

    # 5. Verify all 4 negative rejection classes through tools/qa_cli verify-gpu-capture.
    qa_negatives = verify_qa_cli_negatives(runner, gl_report)
    print(f"PASS tools/qa_cli verify-gpu-capture rejected {len(qa_negatives)} negative classes", flush=True)

    summary = {
        "result": "PASS",
        "workItem": "PROBE-08",
        "runDir": str(runner.run),
        "stlScannedFiles": scanned,
        "shippingRejectedLocalProbe": True,
        "shaders": shader_info,
        "webgl2": {
            "agent": browser["agent"],
            "version": browser["version"],
            "renderer": browser["renderer"],
            "logs": browser["logs"],
            "sessionId": gl_report["sessionId"],
            "worldEpoch": gl_report["worldEpoch"],
            "deviceEpoch": gl_report["deviceEpoch"],
            "captures": gl_probes,
            "inProcessNegatives": gl_report["negatives"],
        },
        "qaCliNegatives": qa_negatives,
    }
    save_json(runner.run / "probe08_summary.json", summary)
    print(f"Summary: {runner.run / 'probe08_summary.json'}", flush=True)
    print("RESULT PASS", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
