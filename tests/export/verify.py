"""End-to-end verification suite for TASK-005-10 (PKG-01..04, EXPORT-01..08, REL-01..04)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/packaging"
TEMPLATES = ROOT / "templates"
BUILDER = ROOT / "tools/project_builder"
CLI = BUILDER / "nova_build.py"

FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
CPP_TARGETS = ("nova_packaging_tests", "nova_packaging_purity_probe")
ALL_EXPORT_TARGETS = (
    ("web", "release-2d-web-static"),
    ("macos", "release-2d-mobile"),
    ("ios", "release-2d-mobile"),
    ("android", "release-2d-mobile"),
    ("headless", "headless"),
)
RETIRED_EXPORT_TARGETS = ("windows", "minigame_wx", "minigame_tt", "ohos")
RETIRED_EXPORT_PROFILES = ("release-2d-minigame-static", "release-2d-minigame-source")


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def extract_symbol_lines(nm_output: str) -> list[str]:
    names: list[str] = []
    for raw in nm_output.splitlines():
        line = raw.strip()
        if not line or line.endswith(":"):
            continue
        m = re.match(r"^(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(.+)$", line)
        if m:
            names.append(m.group(2))
    return names


def write_sample_project(project_dir: Path, overrides: dict | None = None) -> Path:
    if project_dir.exists():
        shutil.rmtree(project_dir)
    project_dir.mkdir(parents=True, exist_ok=True)
    (project_dir / "ui").mkdir()
    (project_dir / "ui" / "panel.rml").write_text(
        '<rml><head><link type="text/rcss" href="panel.rcss"/></head>'
        '<body><div id="status">Package probe</div></body></rml>', encoding="utf-8")
    (project_dir / "ui" / "panel.rcss").write_text("body { color: #ffffff; }\n", encoding="utf-8")
    (project_dir / "assets").mkdir()
    (project_dir / "assets" / "palette.json").write_text('{"color":"#ffffff"}\n', encoding="utf-8")
    (project_dir / "scripts").mkdir()
    (project_dir / "scripts" / "rules.das").write_text(
        "options gen2\nrequire nova_runtime2d\n\n[export]\ndef on_reset(var ctx: Runtime2DStepCtx) {\n"
        "    set_field(ctx, 1l, 0l)\n}\n\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
        "    set_field(ctx, 1l, get_field(ctx, 1l, 0l) + 1l)\n}\n",
        encoding="utf-8",
    )
    cfg = {
        "projectName": "PackageProbe",
        "gameId": "com.novaengine.packaging",
        "simulationMode": "script-driven",
        "entryScript": "scripts/rules.das",
        "channel": "local-verify",
        "uiRml": "ui/panel.rml",
        "uiRcss": "ui/panel.rcss",
        "requiredProjectFiles": ["scripts/rules.das", "ui/panel.rml", "ui/panel.rcss", "assets/palette.json"],
        "scenes": [{"path": "scenes/main_2d.scene", "components": ["Sprite2D", "Camera2D"]}],
        "stripPolicy": {"Sprite2D": "remove", "Camera2D": "remove"},
        "subpackages": [
            {"name": "palette", "assets": ["assets/palette.json"], "dependencies": ["bootstrap"]},
        ],
        "gpuVendorId": 4318,
        "deviceId": 9999,
        "driverVersion": "560.70.0",
        "requiredShaderVariants": ["sprite_default", "sdf_text_default"],
        "shaderVariants": [
            {"variantKey": "sprite_default", "backend": "Vulkan", "compiled": True, "binaryHash": "11" * 32, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "Vulkan", "compiled": True, "binaryHash": "22" * 32, "tier": "bootstrap"},
            {"variantKey": "sprite_default", "backend": "WebGL2", "compiled": True, "binaryHash": "33" * 32, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "WebGL2", "compiled": True, "binaryHash": "44" * 32, "tier": "bootstrap"},
            {"variantKey": "sprite_default", "backend": "Metal", "compiled": True, "binaryHash": "55" * 32, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "Metal", "compiled": True, "binaryHash": "66" * 32, "tier": "bootstrap"},
        ],
        "thirdPartyLicenses": [
            {"name": "nova_foundation", "license": "MIT (Godot Engine)", "origin": "in-repo"},
        ],
        "fontLicenses": [
            {"name": "DejaVuSans-Subset", "license": "Bitstream-Vera", "subsettingPermitted": True},
        ],
    }
    if overrides:
        cfg.update(overrides)
    (project_dir / "nova.project.json").write_text(json.dumps(cfg, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
    return project_dir


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT.parent), "use an out-of-tree output directory")
    out.mkdir(parents=True, exist_ok=True)
    logs_dir = out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)

    toolchain = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", "F:/"))
    paths = [
        toolchain / "emsdk/install/emscripten",
        toolchain / "emsdk/install/bin",
        toolchain / "emsdk/upstream/emscripten",
        toolchain / "emsdk/upstream/bin",
    ]
    if (toolchain / "ninja.exe").is_file():
        paths.append(toolchain)
    path_parts = [str(candidate) for candidate in paths if candidate.is_dir()]
    existing_path = os.environ.get("PATH", "")
    full_path = os.pathsep.join([*path_parts, existing_path]) if path_parts else existing_path
    env = dict(os.environ, PATH=full_path, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")

    def run(name: str, *args, cwd: Path | None = None, expect_fail: bool = False) -> tuple[int, str]:
        cmd = [str(a) for a in args]
        cmd[0] = shutil.which(cmd[0], path=full_path) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        res = subprocess.run(
            cmd,
            cwd=str(cwd or out),
            env=env,
            shell=False,
            stdin=subprocess.DEVNULL,
            timeout=900 if "--compile-native" in cmd else 240,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
        )
        (logs_dir / f"{name}.log").write_bytes(res.stdout)
        text = res.stdout.decode("utf-8", errors="replace").replace("\r", "").strip()
        if expect_fail:
            require(res.returncode != 0, f"{name} unexpectedly succeeded (expected non-zero exit):\n{text}")
        else:
            if res.returncode != 0:
                print(text[-4000:], flush=True)
                raise RuntimeError(f"{name} failed with exit code {res.returncode}")
        return res.returncode, text

    # ---- 1. Toolchain & Zero-STL static audit ----
    _, node_ver = run("node_version", "node", "--version")
    require("v26.8.1" in node_ver, f"unexpected Node version: {node_ver}")
    _, emxx_ver = run("emxx_version", "em++", "--version")
    require("3.1.41" in emxx_ver, f"unexpected em++ version: {emxx_ver}")

    headers = sorted(MODULE.glob("*.hpp"))
    require(len(headers) == 6, f"expected 6 public headers in engine/packaging/, got {len(headers)}")
    cpp_sources = [
        *headers,
        *sorted(MODULE.glob("*.cpp")),
        *sorted(HERE.glob("*.hpp")),
        *sorted(HERE.glob("*.cpp")),
        *[p for p in TEMPLATES.rglob("*") if p.is_file() and (
            p.suffix in (".cpp", ".hpp", ".h", ".mm") or p.name.endswith((".cpp.tmpl", ".hpp.tmpl", ".mm.tmpl"))
        )],
    ]
    stl_re = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_[\w]+)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|array|string|string_view|memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|thread|mutex)>"
    )
    for src in cpp_sources:
        require(not stl_re.search(src.read_text(encoding="utf-8")), f"forbidden STL usage in {src}")

    # ---- 2. Standalone header compilation on em++ 3.1.41 (ADR-0021) ----
    hdr_work = out / "standalone_headers"
    hdr_work.mkdir(exist_ok=True)
    for abi, compiler in (("wasm", "em++"),):
        includes = ["-I" + str(ROOT / "engine/packaging"), "-I" + str(ROOT / "engine/foundation")]
        for header in headers:
            tu = hdr_work / f"{abi}_{header.stem}.cpp"
            tu.write_text(f'#include "{header.name}"\n', encoding="utf-8")
            _, trace = run(
                f"hdr_{abi}_{header.stem}",
                compiler, *FLAGS, *includes, "-H", "-c", tu, "-o", hdr_work / f"{abi}_{header.stem}.o",
            )
            require(
                not re.search(
                    r"[/\\](?:windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*)|"
                    r"[/\\]engine[/\\](?:renderer_2d|render_core|scene|camera|scripting|ui|platform|kernel|rhi|vfx|save)[/\\]",
                    trace, re.I,
                ),
                f"forbidden transitive include in {header.name} ({abi})",
            )

    # ---- 3. Emscripten WASM CMake + Ninja build & runtime verification (REL-01..04) ----
    em_toolchain = toolchain / "emsdk/install/emscripten/cmake/Modules/Platform/Emscripten.cmake"
    if not em_toolchain.is_file():
        em_toolchain = toolchain / "emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake"
    det_outputs: dict[str, list[str]] = {"wasm": []}
    for abi in ("wasm",):
        bdir = out / f"build_{abi}"
        if bdir.exists():
            shutil.rmtree(bdir)
        if em_toolchain.is_file():
            prefix = []
            extra = [f"-DCMAKE_TOOLCHAIN_FILE={em_toolchain.as_posix()}"]
        else:
            prefix = ["emcmake"]
            extra = []
        run(
            f"cmake_cfg_{abi}",
            *prefix, "cmake", "-G", "Ninja", "-S", MODULE, "-B", bdir,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *extra,
        )
        run(f"cmake_build_{abi}", "cmake", "--build", bdir, "--target", *CPP_TARGETS, "--parallel", "6", "--verbose")

        direct_links = (bdir / "links.txt").read_text(encoding="utf-8").strip()
        require(direct_links == "nova_foundation", f"{abi} nova_packaging direct links != nova_foundation: {direct_links}")

        cmds = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
        own = [c for c in cmds if any(Path(c["file"]).resolve().is_relative_to(d) for d in (MODULE, HERE))]
        require(len(own) == 7, f"expected 7 own TUs in {abi}, got {len(own)}")
        for item in own:
            tokens = item["command"].split()
            require(all(f in tokens for f in FLAGS), f"missing required compile flags in {item['file']}")

        _, lib_syms_raw = run(f"syms_{abi}", "llvm-nm", "-C", bdir / "libnova_packaging.a")
        lib_syms = extract_symbol_lines(lib_syms_raw)
        require(
            not any(re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", s) for s in lib_syms),
            f"forbidden STL symbol in {abi}/libnova_packaging.a",
        )

        for target in CPP_TARGETS:
            exe = bdir / (target + ".js")
            _, text = run(f"run_{abi}_{target}", "node", exe)
            print(f"[{abi}] {text}", flush=True)
            _, text_repeat = run(f"run_{abi}_{target}_repeat", "node", exe)
            require(text == text_repeat, f"{abi}/{target} non-deterministic repeat output")
            det_outputs[abi].append(text)

            lmap = (bdir / f"{target}.map").read_text(errors="replace")
            require(
                not re.search(r"libnova_(?:renderer_2d|render_core|scene|camera_2d|kernel|platform_core|ui|script|rhi|vfx|save)\.a\(|vulkan-1|opengl32|glfw|SDL2", lmap, re.I),
                f"{abi}/{target} link map contains forbidden dependency",
            )
            js = "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
            _, wimp_raw = run(f"imports_{abi}_{target}", "node", "-e", js, exe.with_suffix(".wasm"))
            wimp = json.loads(wimp_raw)
            allowed_wasm = {
                "exit", "__handle_stack_overflow", "emscripten_memcpy_big",
                "emscripten_resize_heap", "fd_write", "fd_close", "fd_seek",
            }
            require(all(i["name"] in allowed_wasm for i in wimp), f"{abi}/{target} unexpected wasm imports: {wimp}")

            if target == "nova_packaging_tests":
                require(re.search(r"NOVA_PACKAGING_TESTS tag=nova_packaging/0\.4-rel groups=5 checks=\d+ failures=0 leaks=0", text) is not None,
                        f"{abi} runtime test output mismatch: {text}")
            else:
                require(re.search(r"NOVA_PACKAGING_PURITY tag=nova_packaging/0\.4-rel sha8=[0-9a-f]{8} ios_verdict=uncertified leaks=0 ok", text) is not None,
                        f"{abi} purity probe output mismatch: {text}")

    # ---- 4. Python unit tests ----
    run("python_unit_tests", sys.executable, "-B", "-m", "unittest", str(BUILDER / "test_project_builder.py"), "-v", cwd=ROOT)

    # ---- 5. End-to-end CLI verification (PKG-01..04, EXPORT-01..08, REL-04) ----
    sample_proj = write_sample_project(out / "sample_project")
    signing_key = out / "local_signing_key.json"
    secret_seed = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
    signing_key.write_text(json.dumps({"keyId": 1, "seedHex": secret_seed}), encoding="utf-8")

    # Export all configured targets!
    exported_manifests: list[Path] = []
    exported_dirs: dict[str, Path] = {}
    for target, profile in ALL_EXPORT_TARGETS:
        tdir = out / "exports" / target
        stage_log_dir = out / "stage_logs" / target
        extra_flags = ["--web-script-profile", "nano-aot"] if (target == "web" and profile == "release-2d-web-static") else []
        _, exp_out = run(
            f"export_{target}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj,
            "--target", target,
            "--profile", profile,
            *extra_flags,
            "--out", tdir,
            "--signing-key", signing_key,
            "--stage-logs-dir", stage_log_dir,
        )
        exp_json = json.loads(exp_out)
        require(exp_json["ok"] and exp_json["stagesCompleted"] == 9, f"export {target} did not complete 9 stages")
        manifest_path = tdir / "build-manifest.json"
        exported_manifests.append(manifest_path)
        exported_dirs[target] = tdir

        # Validate every exported manifest via CLI
        _, val_out = run(f"validate_{target}", sys.executable, "-B", CLI, "validate", "--manifest", manifest_path, "--strict-licenses")
        val_json = json.loads(val_out)
        require(val_json["ok"] and val_json["signatureVerified"], f"validate {target} failed: {val_json}")

        # Verify .build_stages is kept out of release dir & secret seed NEVER leaked into stage logs or manifest!
        require(not (tdir / ".build_stages").exists(), f".build_stages leaked inside release package for {target}")
        require(secret_seed not in manifest_path.read_text(encoding="utf-8"), f"secret leaked into {target} manifest")
        for log_file in stage_log_dir.rglob("*"):
            if log_file.is_file():
                require(secret_seed not in log_file.read_text(encoding="utf-8"), f"secret leaked into {log_file}")

    # ADR-0020: Retired export targets (windows player pkg, minigame_wx, minigame_tt) & profiles MUST be explicitly rejected!
    for retired_target in RETIRED_EXPORT_TARGETS:
        sentinel_dir = out / "neg_retired" / retired_target
        sentinel_dir.mkdir(parents=True, exist_ok=True)
        sentinel_file = sentinel_dir / "keep.txt"
        sentinel_file.write_text("preserve-existing-dir\n", encoding="utf-8")
        rc, ret_out = run(
            f"adr0020_neg_retired_target_{retired_target}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj, "--target", retired_target, "--profile", "release-2d-web-static",
            "--out", sentinel_dir, expect_fail=True,
        )
        ret_json = json.loads(ret_out)
        require(rc == 2 and not ret_json.get("ok") and ret_json.get("code") == "retired_target_adr0020",
                f"ADR-0020 expected retired_target_adr0020 for {retired_target}: rc={rc} out={ret_out}")
        require(sentinel_file.read_text(encoding="utf-8") == "preserve-existing-dir\n",
                f"ADR-0020 retired target {retired_target} modified existing output dir")

    for retired_profile in RETIRED_EXPORT_PROFILES:
        rc, ret_out = run(
            f"adr0020_neg_retired_profile_{retired_profile}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj, "--target", "web", "--profile", retired_profile,
            "--out", out / "neg_retired" / retired_profile, expect_fail=True,
        )
        ret_json = json.loads(ret_out)
        require(rc == 2 and not ret_json.get("ok") and ret_json.get("code") == "retired_profile_adr0020",
                f"ADR-0020 expected retired_profile_adr0020 for {retired_profile}: rc={rc} out={ret_out}")

    # Missing required project dependency negative test on formal Web export
    bad_dep_proj = write_sample_project(out / "neg_missing_dep")
    (bad_dep_proj / "assets" / "palette.json").unlink()
    run("export01_neg_missing_dep", sys.executable, "-B", CLI, "export",
        "--project", bad_dep_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--out", out / "neg_missing_dep_out", expect_fail=True)

    # EXPORT-02: Web static profile refuses dynamic script loading & agrees with manifest
    web_dir = exported_dirs["web"]
    web_manifest = json.loads((web_dir / "build-manifest.json").read_text(encoding="utf-8"))
    require(bool(re.fullmatch(r"[0-9a-f]{64}", web_manifest.get("apiSchemaSha256", ""))),
            f"C19-01 missing/invalid apiSchemaSha256 in web manifest: {web_manifest.get('apiSchemaSha256')}")
    require(web_manifest["apiSchemaSha256"] != web_manifest["schemaHash"],
            "C19-01 apiSchemaSha256 must be distinct from project config schemaHash")
    web_check_js = (
        "const fs=require('fs');"
        "const host=require(process.argv[1]);"
        "const manifest=JSON.parse(fs.readFileSync(process.argv[2],'utf8'));"
        "const ag=host.verifyCapabilityAgreement(manifest);"
        "const dyn=host.tryLoadDynamicScript(manifest,'hot_b.das');"
        "if(!ag.ok||dyn.loaded||(dyn.reason!=='dynamic_script_refused_by_nano_aot_profile'&&dyn.reason!=='dynamic_script_refused_by_static_profile')){process.exit(2);}"
        "console.log(JSON.stringify({agreement:ag,dynamicRefusal:dyn}));"
    )
    run("export02_web_capability_check", "node", "-e", web_check_js, web_dir / "nova_web_host.js", web_dir / "build-manifest.json")

    # C22-01 negative CLI check: missing simulationMode & default-sandbox rejected without touching output
    no_sim_proj = write_sample_project(out / "neg_no_sim")
    no_sim_cfg = json.loads((no_sim_proj / "nova.project.json").read_text(encoding="utf-8"))
    no_sim_cfg.pop("simulationMode", None)
    (no_sim_proj / "nova.project.json").write_text(json.dumps(no_sim_cfg, indent=2), encoding="utf-8")
    _, neg_no_sim_out = run("c22_neg_missing_sim_mode", sys.executable, "-B", CLI, "export",
                            "--project", no_sim_proj, "--target", "web", "--profile", "release-2d-web-static",
                            "--web-script-profile", "nano-aot", "--out", out / "neg_no_sim_out", expect_fail=True)
    require("missing_simulation_mode" in neg_no_sim_out, f"C22-01 missing simulationMode mismatch: {neg_no_sim_out}")

    # EXPORT-04: macOS & iOS Metal + AOT capability matrix & missing Apple signing/Xcode gap
    ios_manifest = json.loads((exported_dirs["ios"] / "build-manifest.json").read_text(encoding="utf-8"))
    macos_manifest = json.loads((exported_dirs["macos"] / "build-manifest.json").read_text(encoding="utf-8"))
    require(ios_manifest["appleCapabilities"]["strictlyNoJit"] and not ios_manifest["appleCapabilities"]["jitAllowed"],
            "EXPORT-04 iOS must strictly forbid JIT")
    require(ios_manifest["appleCapabilities"]["gpuBackend"] == "Metal" and macos_manifest["appleCapabilities"]["gpuBackend"] == "Metal",
            "EXPORT-04 macOS/iOS must use Metal")
    require(len(ios_manifest["environmentGaps"]) >= 1 and len(macos_manifest["environmentGaps"]) >= 1,
            "EXPORT-04 missing Xcode/Apple signing must be explicitly listed")

    # EXPORT-05: Android wrong-ABI .so injection rejected by validate
    and_copy = out / "neg_android_wrong_abi"
    if and_copy.exists():
        shutil.rmtree(and_copy)
    shutil.copytree(exported_dirs["android"], and_copy)
    bad_so = bytearray(64)
    bad_so[0:4] = b"\x7fELF"
    bad_so[4] = 1
    bad_so[5] = 1
    struct.pack_into("<HHI", bad_so, 16, 3, 0x28, 1)  # ARM32 inside arm64-v8a!
    (and_copy / "libs" / "arm64-v8a" / "libnova_game.so").write_bytes(bytes(bad_so))
    _, and_neg_out = run("export05_neg_wrong_abi", sys.executable, "-B", CLI, "validate", "--manifest", and_copy / "build-manifest.json", expect_fail=True)
    require("ANDROID_ABI_ERROR" in and_neg_out, f"EXPORT-05 expected ANDROID_ABI_ERROR: {and_neg_out}")

    # EXPORT-08: Shader prewarm table checks across Vulkan/WebGL2/Metal + missing variant negative gate
    for t_name, expected_backend in (("android", "Vulkan"), ("web", "WebGL2"), ("ios", "Metal")):
        pw = json.loads((exported_dirs[t_name] / "pso_prewarm.json").read_text(encoding="utf-8"))
        hdr = pw["diskCacheHeader"]
        require(pw["backendType"] == expected_backend and hdr["backendType"] == expected_backend,
                f"EXPORT-08 backend mismatch for {t_name}")
        for required_hdr_key in ("gpuVendorId", "deviceId", "driverVersion", "backendType", "engineCacheVersion", "buildId"):
            require(required_hdr_key in hdr, f"EXPORT-08 missing diskCacheHeader.{required_hdr_key}")
        require(pw["totalVariants"] == 2 and pw["filteredOutCount"] == 4, f"EXPORT-08 filtering mismatch for {t_name}: {pw}")
        require(pw.get("builtinPipelinesRequired") == 4, f"C08-01 builtinPipelinesRequired != 4 for {t_name}: {pw}")
        require(pw.get("requiredVariants") == ["sdf_text_default", "sprite_default"], f"C08-01 requiredVariants mismatch: {pw}")

    bad_shader_proj = write_sample_project(out / "neg_missing_shader", overrides={
        "requiredShaderVariants": ["sprite_default", "uncompiled_fx"],
        "shaderVariants": [
            {"variantKey": "sprite_default", "backend": "WebGL2", "compiled": True, "binaryHash": "33" * 32, "tier": "bootstrap"},
            {"variantKey": "uncompiled_fx", "backend": "WebGL2", "compiled": False, "binaryHash": "", "tier": "scene"},
        ],
    })
    _, neg_shader_out = run("export08_neg_uncompiled_shader", sys.executable, "-B", CLI, "export",
                            "--project", bad_shader_proj, "--target", "web", "--profile", "release-2d-web-static",
                            "--web-script-profile", "nano-aot",
                            "--out", out / "neg_shader_out", expect_fail=True)
    require("uncompiled_shader_variant" in neg_shader_out, f"EXPORT-08 negative gate mismatch: {neg_shader_out}")

    # PKG-01 negative CLI tests (headless+RHI & debug component without StripPolicy)
    bad_headless_proj = write_sample_project(out / "neg_headless_rhi", overrides={"featureSwitches": {"enableRhi": True}})
    _, neg_headless_out = run("pkg01_neg_headless_rhi", sys.executable, "-B", CLI, "export",
                         "--project", bad_headless_proj, "--target", "headless", "--profile", "headless",
                         "--out", out / "neg_headless_out", expect_fail=True)
    require("contradictory_feature_switch" in neg_headless_out, f"PKG-01 headless+RHI negative mismatch: {neg_headless_out}")

    bad_debug_proj = write_sample_project(out / "neg_debug_strip", overrides={
        "scenes": [{"path": "scenes/arena.scene", "components": ["Sprite2D", "DebugDrawGizmo"]}],
    })
    _, neg_debug_out = run("pkg01_neg_debug_strip", sys.executable, "-B", CLI, "export",
                        "--project", bad_debug_proj, "--target", "web", "--profile", "release-2d-web-static",
                        "--out", out / "neg_debug_out", expect_fail=True)
    require("stripped_module_referenced" in neg_debug_out and "scenes/arena.scene" in neg_debug_out,
            f"PKG-01 stripped debug component negative mismatch: {neg_debug_out}")

    # PKG-02 mid-stage interruption negative CLI test: never publishes half-built package!
    mid_fail_out = out / "neg_mid_stage_out"
    if mid_fail_out.exists():
        shutil.rmtree(mid_fail_out)
    run("pkg02_neg_mid_stage", sys.executable, "-B", CLI, "export",
        "--project", sample_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot",
        "--out", mid_fail_out, "--fail-at-stage", "05_plan_generate", expect_fail=True)
    require(not mid_fail_out.exists(), "PKG-02 mid-stage failure leaked unpublished output directory")

    # PKG-03 negative CLI test: dev-tool leakage fails validate!
    leak_copy = out / "neg_dev_leak"
    if leak_copy.exists():
        shutil.rmtree(leak_copy)
    shutil.copytree(exported_dirs["web"], leak_copy)
    lm_path = leak_copy / "build-manifest.json"
    lm = json.loads(lm_path.read_text(encoding="utf-8"))
    lm["linkMapSymbols"].append("nova::debug_draw::DrawLine2D")
    lm_path.write_text(json.dumps(lm, indent=2, sort_keys=True), encoding="utf-8")
    _, neg_leak_out = run("pkg03_neg_dev_leak", sys.executable, "-B", CLI, "validate", "--manifest", lm_path, expect_fail=True)
    require("DEV_TOOL_LEAK" in neg_leak_out, f"PKG-03 dev-tool leakage gate mismatch: {neg_leak_out}")

    # PKG-04 offline reproducibility check across two clean isolated builds
    repro_a = out / "repro_a" / "pkg"
    repro_b = out / "repro_b" / "pkg"
    run("pkg04_repro_a", sys.executable, "-B", CLI, "export",
        "--project", sample_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot", "--out", repro_a)
    run("pkg04_repro_b", sys.executable, "-B", CLI, "export",
        "--project", sample_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot", "--out", repro_b)
    _, diff_out = run("pkg04_diff_build", sys.executable, "-B", CLI, "diff-build",
                      "--base", repro_a / "build-manifest.json", "--new", repro_b / "build-manifest.json")
    diff_json = json.loads(diff_out)
    require(diff_json["identical"], f"PKG-04 reproducibility diff failed: {diff_json}")

    # REL-04 release readiness checklist across all configured targets + missing-license negative target
    no_lic_proj = write_sample_project(out / "neg_no_license", overrides={
        "fontLicenses": [{"name": "UnlicensedFont", "license": "MISSING"}],
    })
    no_lic_out = out / "exports" / "web_missing_license"
    run("rel04_export_missing_license", sys.executable, "-B", CLI, "export",
        "--project", no_lic_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot", "--out", no_lic_out)
    checklist_path = out / "release-checklist.json"
    run("rel04_checklist", sys.executable, "-B", CLI, "checklist",
        "--manifests", *exported_manifests, no_lic_out / "build-manifest.json", "--out", checklist_path)
    checklist = json.loads(checklist_path.read_text(encoding="utf-8"))
    require(checklist["approvedCount"] == 0, f"REL-04 unapproved targets must never have approvedCount>0: {checklist}")
    require(checklist["blockedCount"] >= 1, f"REL-04 missing-license target must be blocked: {checklist}")

    summary = {
        "status": "PASS",
        "headersChecked": len(headers),
        "wasmDeterministic": True,
        "wasmOutputs": det_outputs["wasm"],
        "exportedTargets": [t for t, _ in ALL_EXPORT_TARGETS],
        "reproducibilityNormalizedSha256": diff_json["baseNormalizedSha256"],
        "releaseChecklistSummary": {
            "targetCount": checklist["targetCount"],
            "approvedCount": checklist["approvedCount"],
            "uncertifiedCount": checklist["uncertifiedCount"],
            "blockedCount": checklist["blockedCount"],
        },
        "toolchainVersions": {"em++": emxx_ver.splitlines()[0], "node": node_ver},
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
    print(
        f"PASS TASK-005-10 headers={len(headers)} targets={len(ALL_EXPORT_TARGETS)} "
        f"wasm=deterministic repro_sha={diff_json['baseNormalizedSha256'][:16]} "
        f"checklist_approved={checklist['approvedCount']}/{checklist['targetCount']}"
    )


if __name__ == "__main__":
    main()
