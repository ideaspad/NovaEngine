"""P23 Integration Verification Harness (TD-019, V00, V17).

Runs strictly out-of-tree (default: %TEMP%/nova-swarm-p23) and exercises:
1. Zero-STL static audit (ADR-0012) on P23 C++ sources.
2. C++ compilation & execution of nova_p23_assembly_tests (TD-019 registry, V00 NPAC vectors, V17 limits).
3. Project Builder V00 dual clean deterministic export (explicit empty catalog, zero Spine/anim).
4. Project Builder V00 single-node, 4-node (ab00000000000001), bad-dependency rejection & rebuild recovery.
5. Project Builder TD-019 non-empty shaderPasses export (same blend, two distinct materials, layout digests & tamper rejection).
"""
from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import tempfile
from typing import Any
import zlib

TIMEOUT_TOOL_S = 120
TIMEOUT_BUILD_S = 600
TIMEOUT_RUN_S = 240

REPO_ROOT = Path(__file__).resolve().parents[3]
BUILDER_ROOT = REPO_ROOT / "tools" / "project_builder"
if str(BUILDER_ROOT) not in sys.path:
    sys.path.insert(0, str(BUILDER_ROOT))

from nova_builder.crypto import sha256_hex
from nova_builder.manifest import validate_manifest
from nova_builder.pipeline import PipelineError, run_export_pipeline
from nova_builder import prewarm_v2 as prewarm


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    is_path_junction = getattr(os.path, "isjunction", None)
    if callable(is_path_junction):
        try:
            if is_path_junction(path):
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag) or stat.S_ISLNK(st.st_mode)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")


def validate_output_dir(raw_output: str | Path, repo_root: Path = REPO_ROOT) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    if os.name == "nt":
        _, rest = os.path.splitdrive(text)
        if ":" in rest:
            raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")
    elif ":" in text:
        raise ValueError(f"--output contains invalid colon: {raw_output}")

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw.parts
    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except OSError:
                cur_st = None
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output or ancestor exists and is not a directory: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_root_path(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")
    _reject_reparse_ancestors(abs_path)

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    lexical_repo = Path(os.path.abspath(str(repo_root)))
    resolved_repo = repo_root.resolve()
    roots = [resolved_repo]
    if lexical_repo != resolved_repo:
        roots.append(lexical_repo)
    if (resolved_repo.parent / ".git").exists():
        roots.append(resolved_repo.parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be strictly outside repository ({root}): {candidate}")
    return resolved


def _run_cmd(
    cmd: list[str],
    *,
    timeout: int,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
) -> subprocess.CompletedProcess[str]:
    run_env = dict(os.environ if env is None else env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    return subprocess.run(
        cmd,
        cwd=str(cwd) if cwd is not None else None,
        env=run_env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        shell=False,
        timeout=timeout,
    )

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
        REPO_ROOT / "engine/runtime_2d/presentation/ui_slot/live_visual_slot.hpp",
        REPO_ROOT / "engine/rendering/core/render_pipeline.cpp",
        REPO_ROOT / "tests/presentation/integration/runtime_spine_fixture.hpp",
        REPO_ROOT / "tests/presentation/integration/test_runtime_spine.cpp",
        REPO_ROOT / "tests/presentation/integration/test_runtime_spine_app.cpp",
        REPO_ROOT / "tests/presentation/td030_offscreen_blur/test_td030_offscreen_blur.cpp",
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
            step_timeout = TIMEOUT_BUILD_S if step_name in ("configure", "build") else TIMEOUT_RUN_S
            try:
                proc = _run_cmd(cmd, timeout=step_timeout)
            except subprocess.TimeoutExpired:
                return {"status": "FAIL", "step": step_name, "reason": f"timeout after {step_timeout}s"}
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
        try:
            proc = _run_cmd(["cmd.exe", "/d", "/c", str(run_bat)], timeout=TIMEOUT_BUILD_S)
        except subprocess.TimeoutExpired:
            return {"status": "FAIL", "step": "msvc_vcvars", "reason": f"timeout after {TIMEOUT_BUILD_S}s"}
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
        slang_root / "bin",
        slang_root / "vk" / "Bin",
        slang_root / "slang" / "bin",
        slang_root / "vulkan-sdk" / "Bin",
        Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1\Bin"),
    ]
    for env_tool in ("NOVA_SLANGC", "SLANGC"):
        raw_tool = os.environ.get(env_tool, "").strip()
        if raw_tool:
            p_tool = Path(raw_tool)
            if p_tool.is_file():
                extra_bins.insert(0, p_tool.parent)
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


def _detect_rmlui_dir(explicit: Path | None = None) -> Path | None:
    candidates: list[Path] = []
    if explicit is not None:
        candidates.append(explicit)
    env_rml = os.environ.get("RMLUI_SOURCE_DIR", "").strip()
    if env_rml:
        candidates.append(Path(env_rml))
    candidates.extend([
        Path(r"C:\AA\.temp\NovaEngine\deps\rmlui-58c75153"),
        Path.home() / ".nova_toolchains" / "deps" / "rmlui-58c75153",
    ])
    for cand in candidates:
        if (cand / "CMakeLists.txt").is_file():
            return cand
    return None


def _detect_spine_vendor_dir(explicit: Path | None = None) -> Path | None:
    candidates: list[Path] = []
    if explicit is not None:
        candidates.append(explicit)
    env_spine = os.environ.get("NOVA_SPINE_VENDOR_DIR", "").strip()
    if env_spine:
        candidates.append(Path(env_spine))
    candidates.append(Path(r"C:\nv41sdk\vendor\spine-runtimes-4.2"))
    for cand in candidates:
        if (cand / "spine-cpp").is_dir():
            return cand
    return None


def run_live_runtime_e2e(
    out_dir: Path,
    *,
    clean: bool = False,
    rmlui_dir: Path | None = None,
) -> dict[str, Any]:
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

    rmlui_flag = ""
    detected_rmlui = _detect_rmlui_dir(rmlui_dir)
    if detected_rmlui is not None:
        rmlui_flag = f' -DRMLUI_SOURCE_DIR="{detected_rmlui.as_posix()}"'

    # 1. Build both native P12 nova_vfx_cook_cli and live nova_p23_live_runtime_e2e (with real RmlUi 6.1).
    build_bat = out_dir / "build_p23_live_e2e.cmd"
    lines = ["@echo off"]
    if not shutil.which("cl") and vcvars is not None:
        lines.extend([f'call "{vcvars}" >nul', "if errorlevel 1 exit /b 1"])
    if need_configure:
        lines.extend([
            f'"{cmake_exe}" -S "{src_dir}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release '
            f'-DNOVA_BUILD_P23_LIVE_RUNTIME_E2E=ON -DNOVA_BUILD_VFX_HOST_TOOLS=ON{rmlui_flag}',
            "if errorlevel 1 exit /b 2",
        ])
    lines.extend([
        f'"{cmake_exe}" --build "{build_dir}" --target nova_vfx_cook_cli nova_p23_live_runtime_e2e --parallel 4',
        "if errorlevel 1 exit /b 3",
    ])
    build_bat.write_text("\r\n".join(lines) + "\r\n", encoding="ascii")
    try:
        bproc = _run_cmd(["cmd.exe", "/d", "/c", str(build_bat)], timeout=TIMEOUT_BUILD_S)
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "live_e2e_build", "reason": f"timeout after {TIMEOUT_BUILD_S}s"}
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
    try:
        r_reg = _run_cmd(
            [sys.executable, "-B", str(baker_cli), "register-batch", str(src_npac), str(reg_file)],
            cwd=work, env=env, timeout=TIMEOUT_TOOL_S,
        )
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "baker_register", "reason": f"timeout after {TIMEOUT_TOOL_S}s"}
    if r_reg.returncode != 0:
        return {"status": "FAIL", "step": "baker_register", "output": (r_reg.stdout + r_reg.stderr)[-4000:]}

    cook_cmd = [
        sys.executable, "-B", str(baker_cli), "cook-presentation",
        str(src_npac), "--output", str(out_npac), "--cache", str(cache_npac),
        "--profile", "web_webgl2", "--root", "ab00000000000001",
        "--effect-compiler", str(cook_cli), "--effect-compiler-protocol", "p12_cli",
    ]
    try:
        r_cook = _run_cmd(cook_cmd, cwd=work, env=env, timeout=TIMEOUT_TOOL_S)
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "baker_cook_4node", "reason": f"timeout after {TIMEOUT_TOOL_S}s"}
    if r_cook.returncode != 0:
        return {"status": "FAIL", "step": "baker_cook_4node", "output": (r_cook.stdout + r_cook.stderr)[-4000:]}

    cat_path = out_npac / "catalog.npac"
    pay_path = out_npac / "payloads.nbl"
    if not cat_path.is_file() or not pay_path.is_file():
        return {"status": "FAIL", "step": "locate_npac", "catalogExists": cat_path.is_file(), "payloadExists": pay_path.is_file()}

    mixed = work / "mixed"
    mixed.mkdir()
    mixed_args = list(cook_cmd)
    mixed_args[mixed_args.index("--output") + 1] = str(mixed)
    mixed_args.extend(["--root", slow["assetGuid"]])
    try:
        mixed_cook = _run_cmd(mixed_args, cwd=work, env=env, timeout=TIMEOUT_TOOL_S)
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "baker_cook_mixed", "reason": f"timeout after {TIMEOUT_TOOL_S}s"}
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
    debt_args = list(cook_cmd)
    debt_args[debt_args.index("cook-presentation") + 1] = str(debt_source)
    debt_args[debt_args.index("--output") + 1] = str(debt)
    debt_args[debt_args.index("--cache") + 1] = str(work / "debt_cache")
    try:
        debt_cook = _run_cmd(debt_args, cwd=work, env=env, timeout=TIMEOUT_TOOL_S)
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "baker_cook_debt", "reason": f"timeout after {TIMEOUT_TOOL_S}s"}
    if debt_cook.returncode:
        return {"status": "FAIL", "step": "baker_cook_debt", "output": (debt_cook.stdout + debt_cook.stderr)[-4000:]}

    # 3. Execute live Runtime2DApp + RmlUi <nova-view> + cooked 4-node NEF1 E2E binary!
    try:
        eproc = _run_cmd(
            [str(e2e_exe), str(cat_path), str(pay_path), str(mixed / "catalog.npac"), str(mixed / "payloads.nbl"),
             str(debt / "catalog.npac"), str(debt / "payloads.nbl")],
            cwd=work, timeout=TIMEOUT_RUN_S,
        )
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "live_e2e_run", "reason": f"timeout after {TIMEOUT_RUN_S}s"}
    if (eproc.returncode != 0 or "PASS nova_p23_live_runtime_e2e" not in eproc.stdout
            or eproc.stdout.count("P23 exact frame=1024 ") != 1
            or "CORE40_50_E2E_SOAK " not in eproc.stdout
            or "delta12=0" not in eproc.stdout):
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


def run_combined_spine_td030_regression(
    out_dir: Path,
    *,
    clean: bool = False,
    rmlui_dir: Path | None = None,
    spine_vendor_dir: Path | None = None,
) -> dict[str, Any]:
    """Run combined Sprite+Spine+UI+VFX+TD-030+device-recovery regression (CORE-40 & CORE-50)."""
    vcvars = _find_vcvars64()
    cmake_exe = shutil.which("cmake")
    ninja_exe = shutil.which("ninja")
    if not cmake_exe or not ninja_exe:
        return {"status": "BLOCKED", "reason": "cmake or ninja missing from PATH"}
    if not (os.name == "nt" and (shutil.which("cl") or vcvars is not None)):
        return {"status": "BLOCKED", "reason": "No C++ host compiler (cl) found on PATH or vcvars64.bat"}

    detected_rmlui = _detect_rmlui_dir(rmlui_dir)
    detected_spine = _detect_spine_vendor_dir(spine_vendor_dir)
    rmlui_flag = f' -DRMLUI_SOURCE_DIR="{detected_rmlui.as_posix()}"' if detected_rmlui is not None else ""

    # 1. Build & execute nova_td030_offscreen_blur_tests (5/5 TD-030/020 + CORE-50 rebind 0B slope & modal guard).
    td030_src = REPO_ROOT / "tests/presentation/td030_offscreen_blur"
    td030_build = out_dir / "td030_build"
    if clean and td030_build.exists():
        shutil.rmtree(td030_build)
    td030_need_cfg = not (td030_build / "build.ninja").is_file()
    spine_flags = ""
    if detected_spine is not None:
        spine_flags = f' -DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR="{detected_spine.as_posix()}"'
    td030_bat = out_dir / "run_td030_combined.cmd"
    td030_lines = ["@echo off"]
    if not shutil.which("cl") and vcvars is not None:
        td030_lines.extend([f'call "{vcvars}" >nul', "if errorlevel 1 exit /b 1"])
    if td030_need_cfg:
        td030_lines.extend([
            f'"{cmake_exe}" -S "{td030_src}" -B "{td030_build}" -G Ninja -DCMAKE_BUILD_TYPE=Release'
            f'{rmlui_flag}{spine_flags}',
            "if errorlevel 1 exit /b 2",
        ])
    td030_lines.extend([
        f'"{cmake_exe}" --build "{td030_build}" --target nova_td030_offscreen_blur_tests --parallel 4',
        "if errorlevel 1 exit /b 3",
    ])
    td030_bat.write_text("\r\n".join(td030_lines) + "\r\n", encoding="ascii")
    try:
        tb = _run_cmd(["cmd.exe", "/d", "/c", str(td030_bat)], timeout=TIMEOUT_BUILD_S)
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "td030_build", "reason": f"timeout after {TIMEOUT_BUILD_S}s"}
    if tb.returncode != 0:
        return {"status": "FAIL", "step": "td030_build", "returncode": tb.returncode,
                "output": (tb.stdout + tb.stderr)[-4000:]}
    td030_exe = td030_build / "nova_td030_offscreen_blur_tests.exe"
    if not td030_exe.is_file():
        matches = list(td030_build.rglob("nova_td030_offscreen_blur_tests.exe"))
        td030_exe = matches[0] if matches else td030_exe
    try:
        tr = _run_cmd([str(td030_exe)], cwd=out_dir, timeout=TIMEOUT_RUN_S)
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "td030_run", "reason": f"timeout after {TIMEOUT_RUN_S}s"}
    if (tr.returncode != 0 or "PASS nova_td030_offscreen_blur_tests" not in tr.stdout
            or "CORE50_REBIND_SLOPE " not in tr.stdout or "delta18=0" not in tr.stdout
            or "modalBlocked=1" not in tr.stdout):
        return {"status": "FAIL", "step": "td030_run", "returncode": tr.returncode,
                "output": (tr.stdout + tr.stderr)[-4000:]}

    result: dict[str, Any] = {
        "status": "PASS",
        "td030Output": tr.stdout.strip(),
        "spineEnabled": detected_spine is not None,
    }
    if detected_spine is None:
        result["spineAppStatus"] = "SKIPPED_NO_SPINE_VENDOR"
        return result

    # 2. Official Spine 4.2 combined regression: nova_runtime_spine_app_tests (Sprite+Spine+UI+VFX+Rebind 0B slope).
    r2d_src = REPO_ROOT / "engine/runtime_2d"
    spine_build = out_dir / "spine_app_build"
    if clean and spine_build.exists():
        shutil.rmtree(spine_build)
    spine_need_cfg = not (spine_build / "build.ninja").is_file()
    spine_bat = out_dir / "run_spine_combined.cmd"
    spine_lines = ["@echo off"]
    if not shutil.which("cl") and vcvars is not None:
        spine_lines.extend([f'call "{vcvars}" >nul', "if errorlevel 1 exit /b 1"])
    if spine_need_cfg:
        spine_lines.extend([
            f'"{cmake_exe}" -S "{r2d_src}" -B "{spine_build}" -G Ninja -DCMAKE_BUILD_TYPE=Release '
            f'-DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON '
            f'-DNOVA_BUILD_RUNTIME_2D_GPU_VERIFY=OFF -DNOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE=OFF '
            f'-DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR="{detected_spine.as_posix()}"{rmlui_flag}',
            "if errorlevel 1 exit /b 2",
        ])
    spine_lines.extend([
        f'"{cmake_exe}" --build "{spine_build}" --target nova_runtime_spine_app_tests --parallel 4',
        "if errorlevel 1 exit /b 3",
    ])
    spine_bat.write_text("\r\n".join(spine_lines) + "\r\n", encoding="ascii")
    try:
        sb = _run_cmd(["cmd.exe", "/d", "/c", str(spine_bat)], timeout=TIMEOUT_BUILD_S)
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "spine_app_build", "reason": f"timeout after {TIMEOUT_BUILD_S}s"}
    if sb.returncode != 0:
        return {"status": "FAIL", "step": "spine_app_build", "returncode": sb.returncode,
                "output": (sb.stdout + sb.stderr)[-4000:]}
    spine_exe = spine_build / "nova_runtime_spine_app_tests.exe"
    if not spine_exe.is_file():
        matches = list(spine_build.rglob("nova_runtime_spine_app_tests.exe"))
        spine_exe = matches[0] if matches else spine_exe
    try:
        sr = _run_cmd([str(spine_exe)], cwd=out_dir, timeout=TIMEOUT_RUN_S)
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "spine_app_run", "reason": f"timeout after {TIMEOUT_RUN_S}s"}
    if (sr.returncode != 0 or "PASS P23 Spine Runtime2DApp (NullDevice)" not in sr.stdout
            or "PASS CORE40/50 Spine+UI+Offscreen+Modal+Rebind" not in sr.stdout
            or "delta8=0" not in sr.stdout):
        return {"status": "FAIL", "step": "spine_app_run", "returncode": sr.returncode,
                "output": (sr.stdout + sr.stderr)[-4000:]}
    result["spineAppStatus"] = "PASS"
    result["spineAppOutput"] = sr.stdout.strip()
    return result


def run_p21_op_table_parity() -> dict[str, Any]:
    script = REPO_ROOT / "tools/binding_generator/presentation_ops.py"
    if not script.is_file():
        return {"status": "FAIL", "error": f"missing {script}"}
    try:
        proc = _run_cmd(
            [sys.executable, "-B", str(script), "--verify-repo", str(REPO_ROOT)],
            cwd=REPO_ROOT,
            timeout=TIMEOUT_TOOL_S,
        )
    except subprocess.TimeoutExpired:
        return {"status": "FAIL", "step": "p21_op_table_parity", "reason": f"timeout after {TIMEOUT_TOOL_S}s"}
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
    parser.add_argument("--rmlui-dir", type=Path, default=None, help="Optional RmlUi source directory")
    parser.add_argument("--spine-vendor-dir", type=Path, default=None, help="Optional official Spine 4.2 vendor directory")
    args = parser.parse_args(argv)
    out_dir = validate_output_dir(args.output)
    out_dir.mkdir(parents=True, exist_ok=True)

    all_keys = (
        "zeroStl",
        "p21OpTableParity",
        "cppAssemblyTests",
        "v00Exports",
        "td019LiveSlang",
        "liveRuntimeE2E",
        "combinedSpineTd030",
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
        report["liveRuntimeE2E"] = run_live_runtime_e2e(out_dir, clean=args.clean, rmlui_dir=args.rmlui_dir)
        report["combinedSpineTd030"] = run_combined_spine_td030_regression(
            out_dir,
            clean=args.clean,
            rmlui_dir=args.rmlui_dir,
            spine_vendor_dir=args.spine_vendor_dir,
        )
    else:
        for omitted in ("v00Exports", "td019LiveSlang", "liveRuntimeE2E", "combinedSpineTd030"):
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
