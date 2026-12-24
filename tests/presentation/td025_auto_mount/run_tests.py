"""Wave 2 TD-025 + TD-019 Auto-Mount & Custom Project Material Pipeline Verification Runner.

Runs strictly out-of-tree (default: F:/NovaChecks/swarm-70e1620/p23-assets-auto/td025_run) and exercises:
1. ADR-0012 zero-STL static audit on all owned C++ files.
2. Live Slang compilation of two distinct custom Alpha project materials (`project.tint_a`, `project.tint_b`)
   via tools/project_builder (emitting real pso_prewarm.json v2 + .nvsh + exact layout SHA-256 digests).
3. Native MSVC x64 (/W4 /WX) build of nova_vfx_cook_cli + nova_td025_auto_mount_tests, real 4-node NEF1
   NPAC v1 cooking via tools/asset_baker/baker.py, and 5-dimension E2E execution (HOST_NULL_DEVICE).
4. Optional Emscripten WASM + Node.js build & execution with private EM_CACHE seeded from NOVA_EM_CACHE_SEED
   (HOST_NULL_DEVICE).
"""
from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import json
import math
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import time
from typing import Any
import zlib

REPO_ROOT = Path(__file__).resolve().parents[3]
BUILDER_ROOT = REPO_ROOT / "tools" / "project_builder"
if str(BUILDER_ROOT) not in sys.path:
    sys.path.insert(0, str(BUILDER_ROOT))

from nova_builder.manifest import validate_manifest
from nova_builder.pipeline import run_export_pipeline
from nova_builder import prewarm_v2 as prewarm

STL_FORBIDDEN_RE = re.compile(
    r"(?:#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|forward_list|array|span|memory|functional|algorithm|numeric|"
    r"iterator|iostream|sstream|fstream|iomanip|regex|filesystem|optional|variant|any|tuple|"
    r"chrono|thread|mutex|shared_mutex|condition_variable|future)\s*>|"
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|forward_list|unique_ptr|shared_ptr|weak_ptr|function|optional|"
    r"variant|any|tuple|array|span|chrono)\b)"
)

DEFAULT_BAKER_TIMEOUT_S = 180.0
DEFAULT_BUILD_TIMEOUT_S = 600.0
DEFAULT_TEST_TIMEOUT_S = 120.0
_BATCH_UNSAFE_CHARS = set('"&|^<>%!\r\n')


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


def _reject_reparse_ancestors(path: Path, label: str = "--output") -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"{label} must not be or traverse a symlink/junction: {ancestor}")


def _norm_path(path: Path) -> Path:
    return Path(os.path.normcase(os.path.normpath(str(path))))


def _paths_overlap(a: Path, b: Path) -> bool:
    na = _norm_path(a)
    nb = _norm_path(b)
    return na.is_relative_to(nb) or nb.is_relative_to(na)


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
        _reject_reparse_ancestors(cwd, "--output (cwd)")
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
    _reject_reparse_ancestors(abs_path, "--output")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (roots[0].parent / ".git").exists():
        roots.append(roots[0].parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if _paths_overlap(candidate, root):
                raise ValueError(f"--output must be strictly outside repository ({root}): {candidate}")
    return resolved


def _safe_rmtree(target: Path, allowed_root: Path) -> None:
    if not target.exists() and not _is_reparse_point(target):
        return
    norm_root = _norm_path(allowed_root.resolve())
    norm_target = _norm_path(Path(os.path.abspath(str(target))))
    if norm_target == norm_root or not norm_target.is_relative_to(norm_root):
        raise ValueError(f"Refusing to remove path outside output dir: {target}")
    if _is_reparse_point(target):
        raise ValueError(f"Refusing to remove symlink/junction: {target}")
    for root_str, dirs, files in os.walk(target, topdown=True, followlinks=False):
        root_p = Path(root_str)
        for name in (*dirs, *files):
            child = root_p / name
            if _is_reparse_point(child):
                raise ValueError(f"Refusing to traverse symlink/junction during cleanup: {child}")
    shutil.rmtree(target)


def _unique_json_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for k, v in pairs:
        if k in out:
            raise ValueError(f"Duplicate JSON object key: {k!r}")
        out[k] = v
    return out


def _reject_nonfinite_json(token: str) -> Any:
    raise ValueError(f"Non-finite JSON constant rejected: {token!r}")


def _loads_strict_json(text: str) -> Any:
    return json.loads(
        text,
        object_pairs_hook=_unique_json_object,
        parse_constant=_reject_nonfinite_json,
    )


def _dumps_strict_json(obj: Any, *, indent: int | None = None, sort_keys: bool = False,
                       separators: tuple[str, str] | None = None) -> str:
    return json.dumps(obj, indent=indent, sort_keys=sort_keys, separators=separators, allow_nan=False)


def _validate_batch_path(path: Path, label: str) -> str:
    text = str(path)
    if not text or any(ch in _BATCH_UNSAFE_CHARS for ch in text):
        raise ValueError(f"Unsafe batch metacharacter in {label}: {text!r}")
    return text


def _run_subprocess(
    cmd: list[str],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    timeout: float = DEFAULT_TEST_TIMEOUT_S,
) -> dict[str, Any]:
    if not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be finite and positive, got {timeout!r}")
    child_env = dict(os.environ if env is None else env)
    child_env["PYTHONDONTWRITEBYTECODE"] = "1"
    child_env.setdefault("PYTHONUTF8", "1")
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(cwd) if cwd is not None else None,
            env=child_env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            shell=False,
            timeout=timeout,
            check=False,
        )
        return {
            "returncode": proc.returncode,
            "stdout": proc.stdout or "",
            "stderr": proc.stderr or "",
            "timedOut": False,
        }
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout.decode("utf-8", errors="replace") if isinstance(exc.stdout, bytes) else (exc.stdout or "")
        err = exc.stderr.decode("utf-8", errors="replace") if isinstance(exc.stderr, bytes) else (exc.stderr or "")
        return {
            "returncode": -1,
            "stdout": out,
            "stderr": err + f"\n[TIMEOUT after {timeout}s]",
            "timedOut": True,
        }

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
<head><title>TD025 Auto Mount</title><link type="text/rcss" href="hud.rcss"/></head>
<body><div id="root">TD025</div></body>
</rml>
"""

MINIMAL_RCSS = """body { font-family: "Microsoft YaHei"; font-size: 16px; width: 100%; height: 100%; }
#root { display: block; width: 120px; height: 32px; }
"""


def _make_solid_png(width: int, height: int, rgba: tuple[int, int, int, int]) -> bytes:
    def _chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw_rows = b"".join(b"\x00" + bytes(rgba) * width for _ in range(height))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", zlib.compress(raw_rows, 9)) + _chunk(b"IEND", b"")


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


def check_zero_stl() -> dict[str, Any]:
    targets = [
        REPO_ROOT / "engine/runtime_2d/runtime_app.hpp",
        REPO_ROOT / "engine/runtime_2d/runtime_app_internal.hpp",
        REPO_ROOT / "engine/runtime_2d/runtime_app_ui_assets.cpp",
        REPO_ROOT / "tests/presentation/td025_auto_mount/test_td025_auto_mount.cpp",
    ]
    violations: list[dict[str, Any]] = []
    for path in targets:
        if not path.is_file():
            violations.append({"file": path.relative_to(REPO_ROOT).as_posix(), "match": "MISSING_FILE"})
            continue
        text = path.read_text(encoding="utf-8")
        for m in STL_FORBIDDEN_RE.finditer(text):
            violations.append({"file": path.relative_to(REPO_ROOT).as_posix(), "match": m.group(0)})
    return {"status": "PASS" if not violations else "FAIL", "checkedFiles": len(targets), "violations": violations}


def export_slang_project_shader_package(out_dir: Path) -> dict[str, Any]:
    work = out_dir / "slang_project_pkg"
    _safe_rmtree(work, out_dir)
    work.mkdir(parents=True, exist_ok=True)

    env_path = os.environ.get("PATH", "")
    extra_bins = [
        Path(r"C:\nv41slang\bin"),
        Path(r"C:\nv41slang\vk\Bin"),
        Path(r"C:\nv41slang\slang\bin"),
        Path(r"C:\nv41slang\vulkan-sdk\Bin"),
        Path(r"F:\NovaChecks\relay1217\shader_tool\vulkan-sdk-1.4.363.1\Bin"),
    ]
    present_bins = [str(p) for p in extra_bins if p.is_dir()]
    if present_bins:
        env_path = os.pathsep.join([*present_bins, env_path])
    slangc_bin = shutil.which("slangc", path=env_path)
    if not slangc_bin:
        return {"status": "FAIL", "reason": "slangc not found on PATH or C:\\nv41slang"}

    quad_slang = (REPO_ROOT / "engine/runtime_2d/shaders/quad2d_inst.slang").read_text(encoding="utf-8")
    alpha_state = _loads_strict_json(_dumps_strict_json(prewarm.read_builtin_passes()[0]["state"]))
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

    proj = work / "proj"
    proj.mkdir(parents=True, exist_ok=True)
    for rel, content in (
        ("scripts/rules.das", MINIMAL_DAS),
        ("ui/hud.rml", MINIMAL_RML),
        ("ui/hud.rcss", MINIMAL_RCSS),
        ("locales/zh-Hans.csv", "key,text,args,note\nhud.title,TD025,,HUD\n"),
        ("locales/en-US.csv", "key,text,args,note\nhud.title,TD025,,HUD\n"),
        ("shaders/custom_quad.slang", quad_slang),
    ):
        dst = proj / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content, encoding="utf-8", newline="\n")

    cfg = {
        "projectName": "TD025AutoMountProject",
        "gameId": "td025_auto_mount",
        "runtimeMode": "runtime-2d",
        "simulationMode": "script-driven",
        "channel": "td025-auto-mount",
        "entryScript": "scripts/rules.das",
        "uiRml": "ui/hud.rml",
        "uiRcss": "ui/hud.rcss",
        "locales": {"zh-Hans": "locales/zh-Hans.csv", "en-US": "locales/en-US.csv"},
        "runtime2d": {
            "initialLevelId": 1,
            "initialSceneName": "arena",
            "initialLocale": "en-US",
            "width": 640,
            "height": 384,
        },
        "shaderPasses": shader_passes,
        "requiredProjectFiles": [
            "scripts/rules.das",
            "ui/hud.rml",
            "ui/hud.rcss",
            "locales/zh-Hans.csv",
            "locales/en-US.csv",
            "shaders/custom_quad.slang",
        ],
        "thirdPartyLicenses": [{"name": "nova_foundation", "license": "MIT (Godot Engine)"}],
        "fontLicenses": [{"name": "SystemCJK", "license": "OS-Provided"}],
    }
    (proj / "nova.project.json").write_text(_dumps_strict_json(cfg, indent=2), encoding="utf-8", newline="\n")

    dist_dir = work / "dist"
    env_keys = ("PATH", "NOVA_SLANG", "NOVA_SLANGC", "SLANGC", "NOVA_SPIRV_CROSS", "NOVA_SPIRV_VAL")
    saved_env = {k: os.environ.get(k) for k in env_keys}
    t0 = time.perf_counter()
    try:
        os.environ["PATH"] = env_path
        os.environ.setdefault("NOVA_SLANG", slangc_bin)
        os.environ.setdefault("NOVA_SLANGC", slangc_bin)
        os.environ.setdefault("SLANGC", slangc_bin)
        spirv_cross = shutil.which("spirv-cross", path=env_path)
        if spirv_cross:
            os.environ.setdefault("NOVA_SPIRV_CROSS", spirv_cross)
        spirv_val = shutil.which("spirv-val", path=env_path)
        if spirv_val:
            os.environ.setdefault("NOVA_SPIRV_VAL", spirv_val)
        res = run_export_pipeline(
            project_dir=proj,
            target="web",
            profile="release-2d-web-source",
            out_dir=dist_dir,
            templates_root=REPO_ROOT / "templates",
        )
    finally:
        for k, v in saved_env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
    slang_ms = (time.perf_counter() - t0) * 1000.0

    if not res.get("ok"):
        return {"status": "FAIL", "step": "export_pipeline", "detail": res}
    mpath = dist_dir / "build-manifest.json"
    val = validate_manifest(mpath)
    if not val.get("ok"):
        return {"status": "FAIL", "step": "validate_manifest", "detail": val}
    manifest = _loads_strict_json(mpath.read_text(encoding="utf-8"))
    mats = manifest.get("projectShaderMaterials", [])
    if len(mats) != 2:
        return {"status": "FAIL", "step": "projectShaderMaterials", "count": len(mats)}
    prewarm_rel = manifest["prewarmManifest"]["path"]
    prewarm_path = dist_dir / prewarm_rel
    prewarm_obj = _loads_strict_json(prewarm_path.read_text(encoding="utf-8"))
    nvsh_rel = prewarm_obj["stages"][0]["bundlePath"]
    nvsh_path = dist_dir / nvsh_rel
    if not nvsh_path.is_file():
        return {"status": "FAIL", "step": "locate_nvsh", "nvshPath": str(nvsh_path)}

    # Write exact manifest digest lines for C++ E2E consumption (14 lines: 7 per material).
    digests_path = work / "material_digests.txt"
    lines: list[str] = []
    for m in mats:
        lines.extend([
            m["materialId"],
            m["passId"],
            m["vsLayoutSha256"],
            m["fsLayoutSha256"],
            m["materialLayoutSha256"],
            m["mappingSha256"],
            m["vertexLayoutSha256"],
        ])
    digests_path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")

    return {
        "status": "PASS",
        "slangExportMs": round(slang_ms, 2),
        "prewarmPath": str(prewarm_path),
        "nvshPath": str(nvsh_path),
        "digestsPath": str(digests_path),
        "materialIds": [m["materialId"] for m in mats],
        "sameBlendDigest": mats[0]["colorTargetsSha256"] == mats[1]["colorTargetsSha256"],
        "distinctPipelineKeys": mats[0]["pipelineKey"] != mats[1]["pipelineKey"],
    }


def cook_four_node_npac(out_dir: Path, cook_cli: Path) -> dict[str, Any]:
    work = out_dir / "npac_work"
    _safe_rmtree(work, out_dir)
    src_npac = work / "src"
    out_npac = work / "out"
    cache_npac = work / "cache"
    for d in (src_npac, out_npac, cache_npac):
        d.mkdir(parents=True, exist_ok=True)

    four_json = (REPO_ROOT / "tests/presentation/contracts/fixtures/effect_four_node_v2.json").read_text(encoding="utf-8")
    mat_add = _dumps_strict_json({
        "schema": 1, "asset": "ab00000000000101", "materialId": "vfx.add",
        "passId": "add.quad", "blend": "Additive", "fields": [],
    }, sort_keys=True, separators=(",", ":"))
    mat_pma = _dumps_strict_json({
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
    ]
    reg_file = work / "register_batch.json"
    reg_file.write_text(_dumps_strict_json(reg_specs, sort_keys=True, separators=(",", ":")), encoding="utf-8")

    baker_cli = REPO_ROOT / "tools/asset_baker/baker.py"
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", PYTHONUTF8="1")
    r_reg = _run_subprocess(
        [sys.executable, "-B", str(baker_cli), "register-batch", str(src_npac), str(reg_file)],
        cwd=work, env=env, timeout=DEFAULT_BAKER_TIMEOUT_S,
    )
    if r_reg["returncode"] != 0:
        return {
            "status": "FAIL",
            "step": "baker_register",
            "timedOut": r_reg["timedOut"],
            "output": (r_reg["stdout"] + r_reg["stderr"])[-2000:],
        }

    r_cook = _run_subprocess(
        [
            sys.executable, "-B", str(baker_cli), "cook-presentation",
            str(src_npac), "--output", str(out_npac), "--cache", str(cache_npac),
            "--profile", "web_webgl2", "--root", "ab00000000000001",
            "--effect-compiler", str(cook_cli), "--effect-compiler-protocol", "p12_cli",
        ],
        cwd=work, env=env, timeout=DEFAULT_BAKER_TIMEOUT_S,
    )
    if r_cook["returncode"] != 0:
        return {
            "status": "FAIL",
            "step": "baker_cook_presentation",
            "timedOut": r_cook["timedOut"],
            "output": (r_cook["stdout"] + r_cook["stderr"])[-2000:],
        }

    catalog_path = out_npac / "catalog.npac"
    payload_path = out_npac / "payloads.nbl"
    if not (catalog_path.is_file() and payload_path.is_file()):
        return {
            "status": "FAIL",
            "step": "locate_npac_outputs",
            "catalogExists": catalog_path.is_file(),
            "payloadExists": payload_path.is_file(),
        }
    return {
        "status": "PASS",
        "catalogPath": str(catalog_path),
        "payloadPath": str(payload_path),
        "catalogBytes": catalog_path.stat().st_size,
        "payloadBytes": payload_path.stat().st_size,
    }


def _find_binary(build_dir: Path, filename: str) -> Path | None:
    for cand in (build_dir / "bin" / filename, build_dir / filename):
        if cand.is_file():
            return cand
    matches = list(build_dir.rglob(filename))
    return matches[0] if matches else None


def run_msvc_native(out_dir: Path, pkg_info: dict[str, Any], *, clean: bool = False) -> dict[str, Any]:
    build_dir = out_dir / "msvc_build"
    if clean:
        _safe_rmtree(build_dir, out_dir)
    src_dir = REPO_ROOT / "tests/presentation/td025_auto_mount"
    cmake_exe = shutil.which("cmake")
    ninja_exe = shutil.which("ninja")
    vcvars = _find_vcvars64()
    if not cmake_exe or not ninja_exe:
        return {"status": "BLOCKED", "reason": "cmake or ninja missing"}
    if not shutil.which("cl") and vcvars is None:
        return {"status": "BLOCKED", "reason": "MSVC cl / vcvars64.bat missing"}

    need_cfg = not (build_dir / "build.ninja").is_file()
    cmd_bat = out_dir / "build_td025_msvc.cmd"
    cmake_str = _validate_batch_path(Path(cmake_exe), "cmake")
    src_str = _validate_batch_path(src_dir, "src_dir")
    build_str = _validate_batch_path(build_dir, "build_dir")
    lines = ["@echo off"]
    if not shutil.which("cl") and vcvars is not None:
        vcvars_str = _validate_batch_path(vcvars, "vcvars64.bat")
        lines.extend([f'call "{vcvars_str}" >nul', "if errorlevel 1 exit /b 1"])
    if need_cfg:
        lines.extend([
            f'"{cmake_str}" -S "{src_str}" -B "{build_str}" -G Ninja -DCMAKE_BUILD_TYPE=Release',
            "if errorlevel 1 exit /b 2",
        ])
    lines.extend([
        f'"{cmake_str}" --build "{build_str}" --target nova_vfx_cook_cli nova_td025_auto_mount_tests --parallel 4',
        "if errorlevel 1 exit /b 3",
    ])
    cmd_bat.write_text("\r\n".join(lines) + "\r\n", encoding="ascii")

    t_build0 = time.perf_counter()
    bproc = _run_subprocess(["cmd.exe", "/d", "/c", str(cmd_bat)], cwd=out_dir, timeout=DEFAULT_BUILD_TIMEOUT_S)
    build_ms = (time.perf_counter() - t_build0) * 1000.0
    if bproc["returncode"] != 0:
        return {
            "status": "FAIL",
            "step": "msvc_build",
            "returncode": bproc["returncode"],
            "timedOut": bproc["timedOut"],
            "output": (bproc["stdout"] + bproc["stderr"])[-4000:],
        }

    cook_cli = _find_binary(build_dir, "nova_vfx_cook_cli.exe")
    test_exe = _find_binary(build_dir, "nova_td025_auto_mount_tests.exe")
    if cook_cli is None or test_exe is None:
        return {"status": "FAIL", "step": "locate_msvc_bins", "cookCli": str(cook_cli), "testExe": str(test_exe)}

    npac_info = cook_four_node_npac(out_dir, cook_cli)
    if npac_info["status"] != "PASS":
        return npac_info

    t_run0 = time.perf_counter()
    rproc = _run_subprocess(
        [
            str(test_exe),
            pkg_info["prewarmPath"],
            pkg_info["nvshPath"],
            pkg_info["digestsPath"],
            npac_info["catalogPath"],
            npac_info["payloadPath"],
        ],
        cwd=out_dir,
        timeout=DEFAULT_TEST_TIMEOUT_S,
    )
    run_ms = (time.perf_counter() - t_run0) * 1000.0
    if rproc["returncode"] != 0 or "PASS nova_td025_auto_mount_tests" not in rproc["stdout"]:
        return {
            "status": "FAIL",
            "step": "msvc_run",
            "returncode": rproc["returncode"],
            "timedOut": rproc["timedOut"],
            "stdout": rproc["stdout"][-2000:],
            "stderr": rproc["stderr"][-2000:],
        }

    return {
        "status": "PASS",
        "executionTier": "HOST_NULL_DEVICE",
        "buildMs": round(build_ms, 2),
        "runMs": round(run_ms, 2),
        "npac": npac_info,
        "output": rproc["stdout"].strip(),
    }


def run_wasm_node(out_dir: Path, pkg_info: dict[str, Any], npac_info: dict[str, Any], *, clean: bool = False) -> dict[str, Any]:
    emcmake = shutil.which("emcmake")
    node_exe = shutil.which("node")
    cmake_exe = shutil.which("cmake")
    if not emcmake or not node_exe or not cmake_exe:
        return {"status": "SKIPPED_NO_EMSCRIPTEN", "reason": "emcmake/node/cmake not on PATH"}

    build_dir = out_dir / "wasm_build"
    if clean:
        _safe_rmtree(build_dir, out_dir)
    em_cache = out_dir / "em_cache"
    seed_dir = os.environ.get("NOVA_EM_CACHE_SEED", "").strip()
    if not em_cache.exists() and seed_dir:
        seed_path = Path(seed_dir)
        if seed_path.is_dir():
            _reject_reparse_ancestors(seed_path, "NOVA_EM_CACHE_SEED")
            shutil.copytree(seed_path, em_cache, symlinks=False)
    em_cache.mkdir(parents=True, exist_ok=True)

    env = dict(os.environ, EM_CACHE=str(em_cache), PYTHONDONTWRITEBYTECODE="1")
    src_dir = REPO_ROOT / "tests/presentation/td025_auto_mount"
    t_build0 = time.perf_counter()
    if not (build_dir / "build.ninja").is_file():
        cproc = _run_subprocess(
            [emcmake, cmake_exe, "-S", str(src_dir), "-B", str(build_dir), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"],
            cwd=out_dir, env=env, timeout=DEFAULT_BUILD_TIMEOUT_S,
        )
        if cproc["returncode"] != 0:
            return {
                "status": "FAIL",
                "step": "wasm_configure",
                "returncode": cproc["returncode"],
                "timedOut": cproc["timedOut"],
                "output": (cproc["stdout"] + cproc["stderr"])[-4000:],
            }
    bproc = _run_subprocess(
        [cmake_exe, "--build", str(build_dir), "--target", "nova_td025_auto_mount_tests", "--parallel", "4"],
        cwd=out_dir, env=env, timeout=DEFAULT_BUILD_TIMEOUT_S,
    )
    build_ms = (time.perf_counter() - t_build0) * 1000.0
    if bproc["returncode"] != 0:
        return {
            "status": "FAIL",
            "step": "wasm_build",
            "returncode": bproc["returncode"],
            "timedOut": bproc["timedOut"],
            "output": (bproc["stdout"] + bproc["stderr"])[-4000:],
        }

    test_js = _find_binary(build_dir, "nova_td025_auto_mount_tests.js")
    if test_js is None:
        return {"status": "FAIL", "step": "locate_wasm_js"}

    t_run0 = time.perf_counter()
    rproc = _run_subprocess(
        [
            node_exe,
            str(test_js),
            pkg_info["prewarmPath"],
            pkg_info["nvshPath"],
            pkg_info["digestsPath"],
            npac_info["catalogPath"],
            npac_info["payloadPath"],
        ],
        cwd=out_dir, env=env, timeout=DEFAULT_TEST_TIMEOUT_S,
    )
    run_ms = (time.perf_counter() - t_run0) * 1000.0
    if rproc["returncode"] != 0 or "PASS nova_td025_auto_mount_tests" not in rproc["stdout"]:
        return {
            "status": "FAIL",
            "step": "wasm_run",
            "returncode": rproc["returncode"],
            "timedOut": rproc["timedOut"],
            "stdout": rproc["stdout"][-2000:],
            "stderr": rproc["stderr"][-2000:],
        }

    return {
        "status": "PASS",
        "executionTier": "HOST_NULL_DEVICE_WASM",
        "buildMs": round(build_ms, 2),
        "runMs": round(run_ms, 2),
        "output": rproc["stdout"].strip(),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Wave 2 TD-025 + TD-019 Auto-Mount Verification Runner")
    parser.add_argument("--output", default=r"F:\NovaChecks\swarm-70e1620\p23-assets-auto\td025_run")
    parser.add_argument("--with-wasm", action="store_true", help="Also build and run Emscripten WASM + Node test")
    parser.add_argument("--clean", action="store_true", help="Force clean CMake builds")
    args = parser.parse_args()

    try:
        out_dir = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out_dir.mkdir(parents=True, exist_ok=True)

    report: dict[str, Any] = {
        "suite": "td025_auto_mount",
        "physicalDeviceVerified": False,
        "executionNote": "Host NullDevice (native MSVC x64 + optional Emscripten WASM Node.js); never counted as physical GPU pass.",
        "checks": {},
    }

    report["checks"]["zeroStl"] = check_zero_stl()
    pkg = export_slang_project_shader_package(out_dir)
    report["checks"]["liveSlangProjectPackage"] = pkg
    if pkg["status"] == "PASS":
        msvc_res = run_msvc_native(out_dir, pkg, clean=args.clean)
        report["checks"]["msvcNative5Dim"] = msvc_res
        if args.with_wasm and msvc_res.get("status") == "PASS":
            report["checks"]["wasmNode5Dim"] = run_wasm_node(out_dir, pkg, msvc_res["npac"], clean=args.clean)

    failed = [k for k, v in report["checks"].items() if v.get("status") not in ("PASS", "SKIPPED_NO_EMSCRIPTEN")]
    report["overall"] = "PASS" if not failed else "FAIL"
    report["failedChecks"] = failed

    report_json = _dumps_strict_json(report, indent=2)
    report_path = out_dir / "td025_auto_mount_report.json"
    report_path.write_text(report_json + "\n", encoding="utf-8", newline="\n")
    print(report_json)
    return 0 if report["overall"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
