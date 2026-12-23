"""P23 Integration Verification Harness (TD-019, V00, V17).

Runs strictly out-of-tree (default: %TEMP%/nova-swarm-p23) and exercises:
1. Zero-STL static audit (ADR-0012) on P23 C++ sources.
2. C++ compilation & execution of nova_p23_assembly_tests (TD-019 registry, V00 NPAC vectors, V17 limits).
3. Project Builder V00 dual clean deterministic export (explicit empty catalog, zero Spine/anim).
4. Project Builder V00 single-node, 4-node (ab00000000000001), bad-dependency rejection & rebuild recovery.
5. Project Builder TD-019 non-empty shaderPasses export (same blend, two distinct materials, layout digests & tamper rejection).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Any
import zlib

REPO_ROOT = Path(__file__).resolve().parents[3]
BUILDER_ROOT = REPO_ROOT / "tools" / "project_builder"
if str(BUILDER_ROOT) not in sys.path:
    sys.path.insert(0, str(BUILDER_ROOT))

from nova_builder.crypto import sha256_hex
from nova_builder.manifest import validate_manifest
from nova_builder.pipeline import PipelineError, run_export_pipeline
from nova_builder import prewarm_v2 as prewarm

# Only the isolated vendor implementation may include official Spine headers.
SPINE_VENDOR_INCLUDE_RE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"][ \t]*spine[/\\]', re.I | re.M)

STL_FORBIDDEN_RE = re.compile(
    r"(?:#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|memory|functional|algorithm|iterator|iostream|sstream|fstream|"
    r"regex|filesystem|optional|variant|any|tuple|array)\s*>|"
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|tuple|array)\b)"
)

MINIMAL_DAS = """options gen2
require nova_runtime2d

[export]
def on_reset(var ctx: Runtime2DStepCtx) {
    set_field(ctx, 1l, 0l)
}

[export]
def on_step(var ctx: Runtime2DStepCtx) {
    var count = get_field(ctx, 1l, 0l) + 1l
    set_field(ctx, 1l, count)
}
"""

MINIMAL_RML = """<rml>
<head><title>P23 V00 Integration</title><link type="text/rcss" href="hud.rcss"/></head>
<body><div id="root">P23</div></body>
</rml>
"""

MINIMAL_RCSS = """body { font-family: "Microsoft YaHei"; font-size: 16px; width: 100%; height: 100%; }
#root { display: block; width: 120px; height: 32px; }
"""

MINIMAL_ZH_CSV = "key,text,args,note\nhud.title,表现集成测试,,HUD\n"
MINIMAL_EN_CSV = "key,text,args,note\nhud.title,Presentation Integration,,HUD\n"


def _snapshot_tree(root: Path, *, ignore_names: set[str] | None = None) -> dict[str, str]:
    ignore = ignore_names or set()
    return {
        p.relative_to(root).as_posix(): sha256_hex(p.read_bytes())
        for p in sorted(root.rglob("*"))
        if p.is_file() and p.name not in ignore
    }


def _make_base_project(root: Path, *, overrides: dict[str, Any] | None = None,
                       extra_files: dict[str, str | bytes] | None = None) -> Path:
    root.mkdir(parents=True, exist_ok=True)
    for rel, content in (
        ("scripts/rules.das", MINIMAL_DAS),
        ("ui/hud.rml", MINIMAL_RML),
        ("ui/hud.rcss", MINIMAL_RCSS),
        ("locales/zh-Hans.csv", MINIMAL_ZH_CSV),
        ("locales/en-US.csv", MINIMAL_EN_CSV),
    ):
        dst = root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content, encoding="utf-8", newline="\n")
    req_files = [
        "scripts/rules.das",
        "ui/hud.rml",
        "ui/hud.rcss",
        "locales/zh-Hans.csv",
        "locales/en-US.csv",
    ]
    for rel, payload in (extra_files or {}).items():
        dst = root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(payload, bytes):
            dst.write_bytes(payload)
        else:
            dst.write_text(payload, encoding="utf-8", newline="\n")
        req_files.append(rel)
    cfg: dict[str, Any] = {
        "projectName": "P23V00Project",
        "gameId": "p23_v00_project",
        "runtimeMode": "runtime-2d",
        "simulationMode": "script-driven",
        "channel": "p23-integration",
        "entryScript": "scripts/rules.das",
        "uiRml": "ui/hud.rml",
        "uiRcss": "ui/hud.rcss",
        "locales": {"zh-Hans": "locales/zh-Hans.csv", "en-US": "locales/en-US.csv"},
        "runtime2d": {
            "initialLevelId": 1,
            "initialSceneName": "stage_01",
            "initialLocale": "zh-Hans",
            "width": 640,
            "height": 384,
        },
        "requiredProjectFiles": req_files,
        "thirdPartyLicenses": [{"name": "nova_foundation", "license": "MIT (Godot Engine)"}],
        "fontLicenses": [{"name": "SystemCJK", "license": "OS-Provided"}],
    }
    if overrides:
        cfg.update(overrides)
    (root / "nova.project.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8", newline="\n")
    return root


def check_zero_stl() -> dict[str, Any]:
    targets = [
        REPO_ROOT / "engine/runtime_2d/presentation/assembly/material_pipeline_registry.hpp",
        REPO_ROOT / "engine/runtime_2d/presentation/assembly/material_pipeline_registry.cpp",
        REPO_ROOT / "engine/runtime_2d/presentation/assembly/presentation_assembly.hpp",
        REPO_ROOT / "engine/runtime_2d/presentation/assembly/presentation_assembly.cpp",
        REPO_ROOT / "engine/runtime_2d/presentation/assembly/runtime_presentation_bridge.hpp",
        REPO_ROOT / "tests/presentation/integration/test_presentation_assembly.cpp",
        REPO_ROOT / "tests/presentation/integration/test_runtime_presentation_e2e.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_app_internal.hpp",
        REPO_ROOT / "engine/runtime_2d/runtime_app_ui_assets.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_app_sim.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_script_world.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_presentation_commands.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_ui_transaction.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_vfx_transaction.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_project_textures.cpp",
        REPO_ROOT / "engine/runtime_2d/runtime_transform.hpp",
        REPO_ROOT / "engine/runtime_2d/runtime_app_render.cpp",
        REPO_ROOT / "engine/runtime_2d/presentation/spine/runtime_spine.hpp",
        REPO_ROOT / "engine/runtime_2d/presentation/spine/runtime_spine.cpp",
        REPO_ROOT / "engine/runtime_2d/presentation/spine/runtime_spine_host.hpp",
        REPO_ROOT / "engine/runtime_2d/presentation/spine/runtime_spine_layers.inl",
        REPO_ROOT / "engine/bridges/spine_2d/spine_2d_p03_adapter.hpp",
        REPO_ROOT / "engine/bridges/spine_2d/spine_2d_private_adapter.hpp",
        REPO_ROOT / "engine/extension/spine/spine_private_bridge.hpp",
        REPO_ROOT / "tests/presentation/integration/runtime_spine_fixture.hpp",
        REPO_ROOT / "tests/presentation/integration/test_runtime_spine.cpp",
        REPO_ROOT / "tests/presentation/integration/test_runtime_spine_app.cpp",
    ]
    violations: list[dict[str, Any]] = []
    for path in targets:
        text = path.read_text(encoding="utf-8")
        for forbidden in (STL_FORBIDDEN_RE, SPINE_VENDOR_INCLUDE_RE):
            for m in forbidden.finditer(text):
                violations.append({"file": path.relative_to(REPO_ROOT).as_posix(), "match": m.group(0)})
    return {"status": "PASS" if not violations else "FAIL", "checkedFiles": len(targets), "violations": violations}


def _find_vcvars64() -> Path | None:
    candidates: list[Path] = []
    env_vcvars = os.environ.get("VCVARS64_BAT", "").strip()
    if env_vcvars:
        candidates.append(Path(env_vcvars))
    candidates.extend([
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"D:\BuildTools\VS2022\VC\Auxiliary\Build\vcvars64.bat"),
    ])
    for prog_dir in (r"C:\Program Files", r"C:\Program Files (x86)"):
        for edition in ("BuildTools", "Community", "Professional", "Enterprise"):
            candidates.append(
                Path(prog_dir) / "Microsoft Visual Studio" / "2022" / edition / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
            )
    for cand in candidates:
        if cand.is_file():
            return cand
    return None


def run_cpp_assembly_tests(out_dir: Path, *, clean: bool = False) -> dict[str, Any]:
    build_dir = out_dir / "cpp_build"
    if clean and build_dir.exists():
        shutil.rmtree(build_dir)
    src_dir = REPO_ROOT / "tests/presentation/integration"
    need_configure = not (build_dir / "build.ninja").is_file()

    # Prefer MSVC via vcvars64.bat on Windows if cl is not already on PATH.
    vcvars = _find_vcvars64()
    cmake_exe = shutil.which("cmake")
    ninja_exe = shutil.which("ninja")
    if not cmake_exe or not ninja_exe:
        return {"status": "BLOCKED", "reason": "cmake or ninja missing from PATH"}

    if shutil.which("cl"):
        steps = []
        if need_configure:
            steps.append(("configure", [cmake_exe, "-S", str(src_dir), "-B", str(build_dir), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"]))
        steps.append(("build", [cmake_exe, "--build", str(build_dir), "--parallel", "4"]))
        steps.append(("run", [str(build_dir / "nova_p23_assembly_tests.exe")]))
        proc = None
        for step_name, cmd in steps:
            proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
            if proc.returncode != 0:
                return {"status": "FAIL", "step": step_name, "returncode": proc.returncode,
                        "output": (proc.stdout + proc.stderr)[-4000:]}
        assert proc is not None
        if "PASS nova_p23_assembly_tests" not in proc.stdout:
            return {"status": "FAIL", "step": "assert_marker", "output": proc.stdout[-4000:]}
        return {"status": "PASS", "compiler": "cl", "output": proc.stdout.strip()}

    if os.name == "nt" and vcvars is not None:
        run_bat = out_dir / "run_p23_msvc.cmd"
        lines = [
            "@echo off",
            f'call "{vcvars}" >nul',
            "if errorlevel 1 exit /b 1",
        ]
        if need_configure:
            lines.extend([
                f'"{cmake_exe}" -S "{src_dir}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release',
                "if errorlevel 1 exit /b 2",
            ])
        lines.extend([
            f'"{cmake_exe}" --build "{build_dir}" --parallel 4',
            "if errorlevel 1 exit /b 3",
            f'"{build_dir / "nova_p23_assembly_tests.exe"}"',
            "if errorlevel 1 exit /b 4",
        ])
        run_bat.write_text("\r\n".join(lines) + "\r\n", encoding="ascii")
        proc = subprocess.run(["cmd.exe", "/d", "/c", str(run_bat)], capture_output=True, text=True, check=False)
        if proc.returncode != 0 or "PASS nova_p23_assembly_tests" not in proc.stdout:
            return {"status": "FAIL", "step": "msvc_vcvars", "returncode": proc.returncode,
                    "output": (proc.stdout + proc.stderr)[-4000:]}
        return {"status": "PASS", "compiler": "msvc_vcvars64", "output": proc.stdout.strip()}

    return {"status": "BLOCKED", "reason": "No C++ host compiler (cl) found on PATH or vcvars64.bat"}


def run_v00_exports(out_dir: Path) -> dict[str, Any]:
    work = out_dir / "v00_exports"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True, exist_ok=True)
    contracts_dir = REPO_ROOT / "tests/presentation/contracts/fixtures"
    templates_root = REPO_ROOT / "templates"

    # 1. Explicit empty catalog exported TWICE cleanly via P09 cook-presentation -> deterministic identical digests,
    #    exact 32B empty NPAC SHA-256 matching P00/P01/P09 golden vector, zero Spine/anim.
    proj_empty = _make_base_project(
        work / "proj_empty",
        overrides={"presentationCatalog": {"enabled": False, "explicitEmpty": True}},
    )
    out1 = work / "empty_run1"
    out2 = work / "empty_run2"
    r1 = run_export_pipeline(project_dir=proj_empty, target="web", profile="release-2d-web-source",
                             out_dir=out1, templates_root=templates_root)
    r2 = run_export_pipeline(project_dir=proj_empty, target="web", profile="release-2d-web-source",
                             out_dir=out2, templates_root=templates_root)
    assert r1["ok"] and r2["ok"]
    m1 = validate_manifest(out1 / "build-manifest.json")
    m2 = validate_manifest(out2 / "build-manifest.json")
    assert m1["ok"] and m2["ok"], (m1, m2)
    snap1 = _snapshot_tree(out1, ignore_names={"build-manifest.json"})
    snap2 = _snapshot_tree(out2, ignore_names={"build-manifest.json"})
    assert snap1 == snap2, "V00 dual clean build produced non-deterministic artifacts"
    manifest1 = json.loads((out1 / "build-manifest.json").read_text(encoding="utf-8"))
    assert "spine" not in " ".join(manifest1["enabledModules"]).lower()
    assert manifest1["buildId"] == json.loads((out2 / "build-manifest.json").read_text(encoding="utf-8"))["buildId"]
    pres_cat = manifest1.get("presentationCatalog", {})
    assert pres_cat.get("explicitEmpty") is True
    assert pres_cat.get("spineEnabled") is False
    assert pres_cat.get("computeEnabled") is False
    assert pres_cat.get("catalogBytes") == 32
    assert pres_cat.get("catalogSha256") == "a59dd15094e5085e1ab7aefb492ddc9f8c18be2b76d53a441b002f980e2dcfd7", pres_cat

    # 2. P00 schema-2 sources are legal JSON dependencies. The Effect cooker exercises
    # their compiled catalog paths separately. Neither is a schema-1 startup emitter.
    def check_effect_dependency(project: Path, dest: Path, rel: str) -> None:
        result = run_export_pipeline(project_dir=project, target="web", profile="release-2d-web-source",
                                     out_dir=dest, templates_root=templates_root)
        assert result["ok"] and validate_manifest(dest / "build-manifest.json")["ok"]
        boot = json.loads((dest / "content/bootstrap.pak").read_text(encoding="utf-8"))
        assets = boot["deliveryAssets"]
        assert "vfxJson" not in assets
        source = (project / rel).read_bytes()
        assert assets[f"json:{rel}"] == {"path": f"content/{rel}", "sizeBytes": len(source),
                                       "sha256": hashlib.sha256(source).hexdigest()}
        assert (dest / "content" / rel).read_bytes() == source
        before = _snapshot_tree(dest)
        cfg = project / "nova.project.json"
        original = cfg.read_bytes()
        try:
            cfg.write_text(json.dumps({**json.loads(original), "vfxJson": rel}), encoding="utf-8", newline="\n")
            run_export_pipeline(project_dir=project, target="web", profile="release-2d-web-source",
                                out_dir=dest, templates_root=templates_root)
            raise AssertionError(f"Expected schema 2 in vfxJson to fail: {rel}")
        except PipelineError as exc:
            assert exc.code == "invalid_runtime2d_assets" and "schema 1 emitter" in str(exc), str(exc)
        finally:
            cfg.write_bytes(original)
        assert _snapshot_tree(dest) == before, "Misplaced effect changed the prior package"

    single_json = (contracts_dir / "effect_single_node_v2.json").read_text(encoding="utf-8")
    four_json = (contracts_dir / "effect_four_node_v2.json").read_text(encoding="utf-8")
    proj_single = _make_base_project(work / "proj_single", extra_files={"data/effect_single.json": single_json})
    proj_four = _make_base_project(work / "proj_four", extra_files={"data/effect_four.json": four_json})
    out_four = work / "out_four"
    check_effect_dependency(proj_single, work / "out_single", "data/effect_single.json")
    check_effect_dependency(proj_four, out_four, "data/effect_four.json")

    # 3. Bad dependency (missing last dependency) -> rejected fail-closed; restore & rebuild succeeds!
    (proj_four / "data/effect_four.json").unlink()
    before_bad = _snapshot_tree(out_four)
    bad_dep_code = ""
    try:
        run_export_pipeline(project_dir=proj_four, target="web", profile="release-2d-web-source",
                            out_dir=out_four, templates_root=templates_root)
        raise AssertionError("Expected missing_project_dependency failure")
    except PipelineError as exc:
        bad_dep_code = exc.code
    assert bad_dep_code == "missing_project_dependency", bad_dep_code
    assert _snapshot_tree(out_four) == before_bad, "Failed export mutated previous output!"

    # Fix missing dependency and rebuild cleanly.
    (proj_four / "data/effect_four.json").write_text(four_json, encoding="utf-8", newline="\n")
    rf_recover = run_export_pipeline(project_dir=proj_four, target="web", profile="release-2d-web-source",
                                     out_dir=out_four, templates_root=templates_root)
    assert rf_recover["ok"] and validate_manifest(out_four / "build-manifest.json")["ok"]

    # 4. Retired animation field & malformed JSON rejected fail-closed.
    proj_ret = _make_base_project(work / "proj_retired", overrides={"animJson": "data/legacy.json"})
    ret_code = ""
    try:
        run_export_pipeline(project_dir=proj_ret, target="web", profile="release-2d-web-source",
                            out_dir=work / "out_retired", templates_root=templates_root)
        raise AssertionError("Expected retired animation field rejection")
    except PipelineError as exc:
        ret_code = exc.code
    assert "anim" in ret_code or "retired" in ret_code, ret_code

    return {
        "status": "PASS",
        "emptyBuildId": manifest1["buildId"],
        "emptyArtifactCount": len(snap1),
        "emptyDeterministicMatch": True,
        "singleNodeOk": True,
        "fourNodeOk": True,
        "misplacedSchema2Rejected": 2,
        "badDepRejectedCode": bad_dep_code,
        "badDepRecoveryOk": True,
        "retiredAnimRejectedCode": ret_code,
    }


def run_td019_live_slang_check(out_dir: Path) -> dict[str, Any]:
    """Verify TD-019 end-to-end with real Slang compilation if slangc/spirv-cross are available."""
    work = out_dir / "td019_slang"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True, exist_ok=True)

    # Check if C:\nv41slang\env.ps1 tools exist or are on PATH.
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    slang_root = Path(r"C:\nv41slang")
    extra_bins = [
        slang_root / "slang" / "bin",
        slang_root / "vulkan-sdk" / "Bin",
        Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1\Bin"),
    ]
    present_bins = [str(p) for p in extra_bins if p.is_dir()]
    if present_bins:
        env["PATH"] = os.pathsep.join([*present_bins, env.get("PATH", "")])
    if not shutil.which("slangc", path=env["PATH"]):
        return {"status": "SKIPPED_NO_SLANGC", "reason": "slangc not available in PATH or C:\\nv41slang"}

    # Copy quad2d_inst.slang into a project and define two distinct project Alpha materials!
    quad_slang = (REPO_ROOT / "engine/runtime_2d/shaders/quad2d_inst.slang").read_text(encoding="utf-8")
    alpha_state = json.loads(json.dumps(prewarm.read_builtin_passes()[0]["state"]))
    shader_passes = [
        {
            "materialId": "project.tint_a",
            "passId": "main",
            "vertex": ["Project.TintA.vertex", "shaders/custom_quad.slang", "vertexMain"],
            "fragment": ["Project.TintA.fragment", "shaders/custom_quad.slang", "fragmentMain"],
            "defines": [["PROJECT_TINT_ID", "1"]],
            "slotCounts": [4],
            "orientations": ["Direct"],
            "usage": [["scene", "arena"]],
            "state": alpha_state,
        },
        {
            "materialId": "project.tint_b",
            "passId": "main",
            "vertex": ["Project.TintB.vertex", "shaders/custom_quad.slang", "vertexMain"],
            "fragment": ["Project.TintB.fragment", "shaders/custom_quad.slang", "fragmentMain"],
            "defines": [["PROJECT_TINT_ID", "2"]],
            "slotCounts": [4],
            "orientations": ["Direct"],
            "usage": [["scene", "arena"]],
            "state": alpha_state,
        },
    ]
    proj = _make_base_project(
        work / "proj_td019",
        overrides={"shaderPasses": shader_passes},
        extra_files={"shaders/custom_quad.slang": quad_slang},
    )
    out_pkg = work / "dist_td019"
    old_path = os.environ.get("PATH", "")
    try:
        os.environ["PATH"] = env["PATH"]
        res = run_export_pipeline(
            project_dir=proj,
            target="web",
            profile="release-2d-web-source",
            out_dir=out_pkg,
            templates_root=REPO_ROOT / "templates",
        )
    finally:
        os.environ["PATH"] = old_path

    assert res["ok"]
    mpath = out_pkg / "build-manifest.json"
    val = validate_manifest(mpath)
    assert val["ok"], val
    manifest = json.loads(mpath.read_text(encoding="utf-8"))
    mats = manifest.get("projectShaderMaterials", [])
    assert len(mats) == 2, mats
    assert mats[0]["colorTargetsSha256"] == mats[1]["colorTargetsSha256"]
    assert mats[0]["pipelineKey"] != mats[1]["pipelineKey"]

    # Tamper projectShaderMaterials layout digest -> validate_manifest MUST fail closed!
    orig = mpath.read_bytes()
    tampered = json.loads(orig.decode("utf-8"))
    tampered["projectShaderMaterials"][0]["fsLayoutSha256"] = "0" * 64
    mpath.write_text(json.dumps(tampered), encoding="utf-8")
    tampered_val = validate_manifest(mpath)
    mpath.write_bytes(orig)
    assert not tampered_val["ok"] and any("projectShaderMaterials" in e for e in tampered_val["errors"]), tampered_val

    return {
        "status": "PASS",
        "projectMaterialCount": len(mats),
        "distinctPipelineKeys": [m["pipelineKey"] for m in mats],
        "sameBlendDigest": mats[0]["colorTargetsSha256"],
        "tamperRejected": True,
    }


def _make_solid_png(width: int, height: int, rgba: tuple[int, int, int, int]) -> bytes:
    def _chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw_rows = b"".join(b"\x00" + bytes(rgba) * width for _ in range(height))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", zlib.compress(raw_rows, 9)) + _chunk(b"IEND", b"")


def run_live_runtime_e2e(out_dir: Path, *, clean: bool = False) -> dict[str, Any]:
    """Build P12 nova_vfx_cook_cli + live Runtime2DApp E2E, cook 4-node NEF1 NPAC via P09 baker, and execute E2E."""
    build_dir = out_dir / "live_e2e_build"
    if clean and build_dir.exists():
        shutil.rmtree(build_dir)
    src_dir = REPO_ROOT / "tests/presentation/integration"
    need_configure = not (build_dir / "build.ninja").is_file()
    vcvars = _find_vcvars64()
    cmake_exe = shutil.which("cmake")
    ninja_exe = shutil.which("ninja")
    if not cmake_exe or not ninja_exe:
        return {"status": "BLOCKED", "reason": "cmake or ninja missing from PATH"}
    if not (os.name == "nt" and (shutil.which("cl") or vcvars is not None)):
        return {"status": "BLOCKED", "reason": "No C++ host compiler (cl) found on PATH or vcvars64.bat"}

    # 1. Build both native P12 nova_vfx_cook_cli and live nova_p23_live_runtime_e2e (with real RmlUi 6.1).
    build_bat = out_dir / "build_p23_live_e2e.cmd"
    lines = ["@echo off"]
    if not shutil.which("cl") and vcvars is not None:
        lines.extend([f'call "{vcvars}" >nul', "if errorlevel 1 exit /b 1"])
    if need_configure:
        lines.extend([
            f'"{cmake_exe}" -S "{src_dir}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release '
            f'-DNOVA_BUILD_P23_LIVE_RUNTIME_E2E=ON -DNOVA_BUILD_VFX_HOST_TOOLS=ON',
            "if errorlevel 1 exit /b 2",
        ])
    lines.extend([
        f'"{cmake_exe}" --build "{build_dir}" --target nova_vfx_cook_cli nova_p23_live_runtime_e2e --parallel 4',
        "if errorlevel 1 exit /b 3",
    ])
    build_bat.write_text("\r\n".join(lines) + "\r\n", encoding="ascii")
    bproc = subprocess.run(["cmd.exe", "/d", "/c", str(build_bat)], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", check=False)
    if bproc.returncode != 0:
        return {
            "status": "FAIL",
            "step": "live_e2e_build",
            "returncode": bproc.returncode,
            "output": (bproc.stdout + bproc.stderr)[-4000:],
        }

    def _find_bin(name: str) -> Path | None:
        for cand in (build_dir / "bin" / name, build_dir / name, build_dir / "_r2d" / "engine" / "vfx" / name):
            if cand.is_file():
                return cand
        matches = list(build_dir.rglob(name))
        return matches[0] if matches else None

    cook_cli = _find_bin("nova_vfx_cook_cli.exe")
    e2e_exe = _find_bin("nova_p23_live_runtime_e2e.exe")
    if cook_cli is None or e2e_exe is None:
        return {"status": "FAIL", "step": "locate_binaries", "cookCli": str(cook_cli), "e2eExe": str(e2e_exe)}

    # 2. Cook a real 7-entry 4-node NEF1 (ab00000000000001) NPAC bundle via P09 baker + native P12 cook CLI.
    work = out_dir / "live_e2e_npac"
    if work.exists():
        shutil.rmtree(work)
    src_npac = work / "src"
    out_npac = work / "out"
    cache_npac = work / "cache"
    src_npac.mkdir(parents=True, exist_ok=True)
    out_npac.mkdir(parents=True, exist_ok=True)
    cache_npac.mkdir(parents=True, exist_ok=True)

    contracts_dir = REPO_ROOT / "tests/presentation/contracts/fixtures"
    four_json = (contracts_dir / "effect_four_node_v2.json").read_text(encoding="utf-8")
    # TD-029 keeps the original 120 Hz fixture. A second, longer 60 Hz
    # play is still live at 1 s, and can run beside it in the same catalog.
    slow = json.loads(four_json)
    slow["assetGuid"] = "ab00000000000002"
    slow["stepHz"] = 60
    slow["emitters"][0]["lifetime"] = 1.5
    mat_add = json.dumps({
        "schema": 1, "asset": "ab00000000000101", "materialId": "vfx.add",
        "passId": "add.quad", "blend": "Additive", "fields": [],
    }, sort_keys=True, separators=(",", ":"))
    mat_pma = json.dumps({
        "schema": 1, "asset": "ab00000000000102", "materialId": "vfx.pma",
        "passId": "pma.quad_trail", "blend": "Premul", "fields": [],
    }, sort_keys=True, separators=(",", ":"))
    files_to_stage: dict[str, str | bytes] = {
        "assets/tex_halo.png": _make_solid_png(4, 4, (255, 255, 255, 255)),
        "assets/tex_smoke.png": _make_solid_png(4, 4, (180, 180, 180, 200)),
        "assets/tex_spark.png": _make_solid_png(4, 4, (255, 200, 50, 255)),
        "assets/tex_trail.png": _make_solid_png(4, 4, (50, 200, 255, 255)),
        "assets/mat_add.mat.json": mat_add,
        "assets/mat_pma.mat.json": mat_pma,
        "assets/slash.effect.json": four_json,
        "assets/slash_60.effect.json": json.dumps(slow, separators=(",", ":")),
    }
    for rel, raw in files_to_stage.items():
        dst = src_npac / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(raw, bytes):
            dst.write_bytes(raw)
        else:
            dst.write_text(raw, encoding="utf-8", newline="\n")

    reg_specs = [
        {"path": "assets/tex_halo.png", "kind": "Texture", "guid": "ab00000000000201"},
        {"path": "assets/tex_smoke.png", "kind": "Texture", "guid": "ab00000000000202"},
        {"path": "assets/tex_spark.png", "kind": "Texture", "guid": "ab00000000000203"},
        {"path": "assets/tex_trail.png", "kind": "Texture", "guid": "ab00000000000204"},
        {"path": "assets/mat_add.mat.json", "kind": "Material", "guid": "ab00000000000101"},
        {"path": "assets/mat_pma.mat.json", "kind": "Material", "guid": "ab00000000000102"},
        {"path": "assets/slash.effect.json", "kind": "Effect", "guid": "ab00000000000001"},
        {"path": "assets/slash_60.effect.json", "kind": "Effect", "guid": "ab00000000000002"},
    ]
    reg_file = work / "register_batch.json"
    reg_file.write_text(json.dumps(reg_specs, sort_keys=True, separators=(",", ":")), encoding="utf-8")

    baker_cli = REPO_ROOT / "tools/asset_baker/baker.py"
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", PYTHONUTF8="1")
    r_reg = subprocess.run(
        [sys.executable, "-B", str(baker_cli), "register-batch", str(src_npac), str(reg_file)],
        cwd=str(work), env=env, capture_output=True, text=True, check=False,
    )
    if r_reg.returncode != 0:
        return {"status": "FAIL", "step": "baker_register", "output": (r_reg.stdout + r_reg.stderr)[-4000:]}

    r_cook = subprocess.run(
        [
            sys.executable, "-B", str(baker_cli), "cook-presentation",
            str(src_npac), "--output", str(out_npac), "--cache", str(cache_npac),
            "--profile", "web_webgl2", "--root", "ab00000000000001",
            "--effect-compiler", str(cook_cli), "--effect-compiler-protocol", "p12_cli",
        ],
        cwd=str(work), env=env, capture_output=True, text=True, check=False,
    )
    if r_cook.returncode != 0:
        return {"status": "FAIL", "step": "baker_cook_4node", "output": (r_cook.stdout + r_cook.stderr)[-4000:]}

    cat_path = out_npac / "catalog.npac"
    pay_path = out_npac / "payloads.nbl"
    if not cat_path.is_file() or not pay_path.is_file():
        return {"status": "FAIL", "step": "locate_npac", "catalogExists": cat_path.is_file(), "payloadExists": pay_path.is_file()}

    mixed = work / "mixed"
    mixed.mkdir()
    mixed_args = list(r_cook.args)
    mixed_args[mixed_args.index("--output") + 1] = str(mixed)
    mixed_args.extend(["--root", slow["assetGuid"]])
    mixed_cook = subprocess.run(mixed_args, cwd=str(work), env=env, capture_output=True, text=True, check=False)
    if mixed_cook.returncode:
        return {"status": "FAIL", "step": "baker_cook_mixed", "output": (mixed_cook.stdout + mixed_cook.stderr)[-4000:]}

    # This extra pair belongs only to this entry point. Keep the original and mixed
    # fixtures unchanged so other callers can continue running with 0, 2 or 4 arguments.
    debt_source = work / "debt_source"
    shutil.copytree(src_npac, debt_source)
    long_effect = json.loads(four_json)
    long_effect["emitters"][0]["lifetime"] = 30.0
    (debt_source / "assets/slash.effect.json").write_text(
        json.dumps(long_effect, separators=(",", ":")), encoding="utf-8", newline="\n"
    )
    debt = work / "debt"
    debt.mkdir()
    debt_args = list(r_cook.args)
    debt_args[debt_args.index("cook-presentation") + 1] = str(debt_source)
    debt_args[debt_args.index("--output") + 1] = str(debt)
    debt_args[debt_args.index("--cache") + 1] = str(work / "debt_cache")
    debt_cook = subprocess.run(debt_args, cwd=str(work), env=env, capture_output=True, text=True, check=False)
    if debt_cook.returncode:
        return {"status": "FAIL", "step": "baker_cook_debt", "output": (debt_cook.stdout + debt_cook.stderr)[-4000:]}

    # 3. Execute live Runtime2DApp + RmlUi <nova-view> + cooked 4-node NEF1 E2E binary!
    eproc = subprocess.run(
        [str(e2e_exe), str(cat_path), str(pay_path), str(mixed / "catalog.npac"), str(mixed / "payloads.nbl"),
         str(debt / "catalog.npac"), str(debt / "payloads.nbl")],
        cwd=str(work), capture_output=True, text=True, check=False,
    )
    if (eproc.returncode != 0 or "PASS nova_p23_live_runtime_e2e" not in eproc.stdout
            or eproc.stdout.count("P23 exact frame=1024 ") != 1):
        return {
            "status": "FAIL",
            "step": "live_e2e_run",
            "returncode": eproc.returncode,
            "output": (eproc.stdout + eproc.stderr)[-4000:],
        }
    return {
        "status": "PASS",
        "catalogBytes": len(cat_path.read_bytes()),
        "payloadBytes": len(pay_path.read_bytes()),
        "cookCli": cook_cli.name,
        "output": eproc.stdout.strip(),
    }


def run_p21_op_table_parity() -> dict[str, Any]:
    script = REPO_ROOT / "tools/binding_generator/presentation_ops.py"
    if not script.is_file():
        return {"status": "FAIL", "error": f"missing {script}"}
    proc = subprocess.run(
        [sys.executable, "-B", str(script), "--verify-repo", str(REPO_ROOT)],
        cwd=str(REPO_ROOT),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    return {
        "status": "PASS" if proc.returncode == 0 else "FAIL",
        "returncode": proc.returncode,
        "stdout": proc.stdout.strip(),
        "stderr": proc.stderr.strip(),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output",
        type=Path,
        default=Path(os.environ.get("TEMP", tempfile.gettempdir())) / "nova-swarm-p23",
    )
    parser.add_argument("--cpp-only", action="store_true", help="Run zero-STL audit and C++ assembly tests only")
    parser.add_argument("--clean", action="store_true", help="Clean C++ build directory before configuring")
    parser.add_argument(
        "--require-slangc",
        action="store_true",
        help="Fail instead of skipping when slangc is unavailable for TD-019 live Slang verification",
    )
    args = parser.parse_args(argv)
    out_dir = args.output.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    all_keys = (
        "zeroStl",
        "p21OpTableParity",
        "cppAssemblyTests",
        "v00Exports",
        "td019LiveSlang",
        "liveRuntimeE2E",
    )

    report: dict[str, Any] = {
        "suite": "p23_presentation_integration",
        "outputDir": str(out_dir),
        "requireSlangc": bool(args.require_slangc),
        "zeroStl": check_zero_stl(),
        "p21OpTableParity": run_p21_op_table_parity(),
        "cppAssemblyTests": run_cpp_assembly_tests(out_dir, clean=args.clean),
    }
    if not args.cpp_only:
        report["v00Exports"] = run_v00_exports(out_dir)
        report["td019LiveSlang"] = run_td019_live_slang_check(out_dir)
        report["liveRuntimeE2E"] = run_live_runtime_e2e(out_dir, clean=args.clean)
    else:
        for omitted in ("v00Exports", "td019LiveSlang", "liveRuntimeE2E"):
            report[omitted] = {
                "status": "SKIPPED_CPP_ONLY",
                "reason": "omitted by --cpp-only",
            }

    skipped_checks = [
        {
            "check": k,
            "status": str(report[k].get("status", "UNKNOWN")),
            "reason": str(report[k].get("reason", "")),
        }
        for k in all_keys
        if str(report[k].get("status", "")).startswith("SKIPPED_")
    ]
    executed_checks = len(all_keys) - len(skipped_checks)
    passed_checks = sum(1 for k in all_keys if report[k].get("status") == "PASS")
    report["totalChecks"] = len(all_keys)
    report["executedChecks"] = executed_checks
    report["passedChecks"] = passed_checks
    report["skippedChecks"] = skipped_checks
    report["allChecksExecuted"] = len(skipped_checks) == 0

    report_path = out_dir / "p23_integration_report.json"
    report_path.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps(report, indent=2, sort_keys=True))

    allowed_statuses = {"PASS"}
    if not args.require_slangc:
        allowed_statuses.add("SKIPPED_NO_SLANGC")
    if args.cpp_only:
        allowed_statuses.add("SKIPPED_CPP_ONLY")
    failed = [
        k for k in all_keys
        if report[k].get("status") not in allowed_statuses
    ]
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
