#!/usr/bin/env python3
"""Offline Slang shader compiler for engine/runtime_2d.

Compiles quad2d_inst.slang and mesh2d_vert.slang to:
  - generated/vulkan/runtime2d_shaders.hpp (SPIR-V 1.3 validated by spirv-val)
  - generated/webgl2/runtime2d_shaders.hpp (GLSL ES 3.00 via spirv-cross)
Supports --check mode for deterministic parity verification,
--validate-manifests for offline manifest/fragment validation, and
--emit-unified for unified v3 container compilation.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
SHADER_COMPILER_DIR = REPO_ROOT / "tools" / "shader_compiler"

_IS_WIN = sys.platform == "win32"
_EXE = ".exe" if _IS_WIN else ""
_MAX_MANIFEST_BYTES = 16 * 1024 * 1024
_TOOL_TIMEOUT_SECONDS = 60.0
_C_IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_GLSL_RAW_DELIM = "NOVA_GLSL"

# Dynamic defaults (never hardcode host-local directories).
SDK: Path | None = None
SLANGC: Path | None = None

STAGES = (
    ("quad2d_inst.slang", "vertexMain", "vertex", "kQuadVs"),
    ("quad2d_inst.slang", "fragmentMain", "fragment", "kQuadFs"),
    ("mesh2d_vert.slang", "vertexMain", "vertex", "kMeshVs"),
    ("mesh2d_vert.slang", "fragmentMain", "fragment", "kMeshFs"),
)


def _has_forbidden_chars(text: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text)


def _validate_text(value: str, label: str, *, allow_empty: bool = False) -> str:
    if not isinstance(value, str):
        raise ValueError(f"{label} must be a string")
    if not allow_empty and not value:
        raise ValueError(f"{label} must be non-empty")
    if _has_forbidden_chars(value):
        raise ValueError(f"{label} contains forbidden control or surrogate characters")
    return value


def _validate_path_arg(value: Path | str | None, label: str) -> Path | None:
    if value is None:
        return None
    if not isinstance(value, (str, os.PathLike)):
        raise ValueError(f"{label} must be a path")
    raw = os.fspath(value)
    if not isinstance(raw, str) or not raw.strip() or _has_forbidden_chars(raw):
        raise ValueError(f"{label} contains empty or forbidden path characters")
    return Path(raw)


def _check_no_symlink_components(base: Path, target: Path, label: str) -> None:
    base_resolved = base.resolve()
    rel = target.relative_to(base)
    cur = base_resolved
    for part in rel.parts:
        cur = cur / part
        if cur.is_symlink():
            raise ValueError(f"{label} traverses symlink: {rel.as_posix()}")
    if target.is_symlink():
        raise ValueError(f"{label} must not be a symlink: {rel.as_posix()}")


def _read_bounded_file(path: Path, max_bytes: int, label: str) -> bytes:
    validated = _validate_path_arg(path, label)
    if validated is None:
        raise ValueError(f"{label} is required")
    if validated.is_symlink():
        raise ValueError(f"{label} must not be a symlink: {validated.name}")
    if not validated.is_file():
        raise FileNotFoundError(f"{label} not found or not a regular file: {validated.name}")
    st = validated.stat()
    if st.st_size > max_bytes:
        raise ValueError(f"{label} exceeds {max_bytes} byte limit: {validated.name}")
    with validated.open("rb") as stream:
        raw = stream.read(max_bytes + 1)
    if len(raw) > max_bytes:
        raise ValueError(f"{label} exceeds {max_bytes} byte limit: {validated.name}")
    return raw


def _write_text_atomic(base: Path, target: Path, content: str, label: str) -> None:
    _check_no_symlink_components(base, target, label)
    if target.exists() and not target.is_file():
        raise ValueError(f"{label} exists and is not a regular file")
    target.parent.mkdir(parents=True, exist_ok=True)
    _check_no_symlink_components(base, target.parent, f"{label} parent")
    resolved_parent = target.parent.resolve()
    if not resolved_parent.is_relative_to(base.resolve()):
        raise ValueError(f"{label} escapes base directory")
    tmp_fd, tmp_name = tempfile.mkstemp(prefix=f".{target.name}.", suffix=".tmp", dir=resolved_parent)
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(tmp_fd, "wb") as stream:
            stream.write(content.replace("\r\n", "\n").encode("utf-8"))
        os.replace(tmp_path, target)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


def _sanitize_error_text(text: str, extra_roots: tuple[Path, ...] = ()) -> str:
    msg = text.replace("\\", "/")
    flags = re.IGNORECASE if _IS_WIN else 0
    roots = [REPO_ROOT, HERE, *extra_roots]
    unique: dict[str, Path] = {}
    for p in roots:
        if p is None:
            continue
        try:
            rp = p.resolve()
        except OSError:
            rp = p
        posix = rp.as_posix()
        unique[posix.lower() if _IS_WIN else posix] = rp
    for p in sorted(unique.values(), key=lambda item: len(item.as_posix()), reverse=True):
        posix = p.as_posix()
        msg = re.sub(re.escape(posix + "/"), "", msg, flags=flags)
        msg = re.sub(re.escape(posix), p.name, msg, flags=flags)
    return msg


def _which_abs(tool: str) -> Path | None:
    env_path = os.environ.get("PATH", "")
    if not env_path:
        return None
    exe = tool + _EXE
    for entry in env_path.split(os.pathsep):
        raw = entry.strip()
        if not raw or _has_forbidden_chars(raw):
            continue
        p = Path(raw)
        if not p.is_absolute():
            continue
        cand = p / exe
        try:
            if cand.is_file() and (_IS_WIN or os.access(cand, os.X_OK)):
                return cand.resolve()
        except OSError:
            continue
    return None


def resolve_shader_tools(
    *,
    sdk: Path | None = None,
    slangc: Path | None = None,
    toolchain_root: Path | None = None,
) -> tuple[Path, Path, Path]:
    """Resolve (slangc, spirv-val, spirv-cross) without hardcoded host paths; fail closed if missing."""
    sdk_arg = _validate_path_arg(sdk if sdk is not None else SDK, "--sdk")
    slang_arg = _validate_path_arg(slangc if slangc is not None else SLANGC, "--slangc")
    tc_arg = _validate_path_arg(toolchain_root, "--toolchain-root")

    env_slang = (
        os.environ.get("NOVA_SLANGC")
        or os.environ.get("NOVA_SLANG")
        or os.environ.get("SLANGC")
    )
    slang_override = slang_arg or (_validate_path_arg(env_slang, "NOVA_SLANGC") if env_slang else None)

    ns = _import_nova_shader()
    found = ns["discover_toolchain"](sdk=sdk_arg, slang=slang_override, toolchain_root=tc_arg)
    paths = found["paths"]
    slang_path = paths.get("slangc")
    val_path = paths.get("spirv-val")
    cross_path = paths.get("spirv-cross")

    # Also allow standalone spirv-val / spirv-cross from explicit SDK dir or PATH even if glslangValidator/DLL is absent.
    if slang_path is None:
        slang_path = _which_abs("slangc")
    if val_path is None:
        val_path = _which_abs("spirv-val")
    if cross_path is None:
        cross_path = _which_abs("spirv-cross")

    missing = []
    if slang_path is None or not slang_path.is_file():
        missing.append("slangc" + _EXE)
    if val_path is None or not val_path.is_file():
        missing.append("spirv-val" + _EXE)
    if cross_path is None or not cross_path.is_file():
        missing.append("spirv-cross" + _EXE)
    if missing or slang_path is None or val_path is None or cross_path is None:
        raise FileNotFoundError(
            f"required shader tool(s) missing ({', '.join(missing)}); "
            "configure --sdk/--slangc/--toolchain-root or set VULKAN_SDK, NOVA_SLANGC, or NOVA_TOOLCHAIN_ROOT"
        )
    return slang_path, val_path, cross_path


def run_checked(cmd: list[str], *, timeout: float = _TOOL_TIMEOUT_SECONDS, extra_roots: tuple[Path, ...] = ()) -> str:
    if not cmd:
        raise ValueError("empty command")
    clean_cmd: list[str] = []
    for arg in cmd:
        if not isinstance(arg, str) or any(ch in arg for ch in ("\x00", "\r", "\n")):
            raise ValueError("command argument contains forbidden control characters")
        clean_cmd.append(arg)
    try:
        res = subprocess.run(
            clean_cmd,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            shell=False,
            stdin=subprocess.DEVNULL,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired as exc:
        raise RuntimeError(f"command timed out after {timeout}s: {Path(clean_cmd[0]).name}") from exc
    except OSError as exc:
        raise RuntimeError(f"command invocation failed ({Path(clean_cmd[0]).name}): {exc.strerror or type(exc).__name__}") from exc
    if res.returncode != 0:
        detail = _sanitize_error_text(
            f"command failed ({res.returncode}): {Path(clean_cmd[0]).name}\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}",
            extra_roots=extra_roots,
        )
        raise RuntimeError(detail[:4000])
    return res.stdout


def format_spirv_array(name: str, data: bytes) -> str:
    if not _C_IDENT_RE.fullmatch(name):
        raise ValueError(f"invalid C++ symbol identifier: {name!r}")
    if not isinstance(data, (bytes, bytearray)) or not data or len(data) % 4 != 0:
        raise ValueError(f"SPIR-V payload for {name} must be non-empty 4-byte-aligned bytes")
    lines = [f"inline constexpr uint8_t {name}Spv[] = {{"]
    for i in range(0, len(data), 16):
        chunk = ", ".join(f"0x{b:02x}u" for b in data[i : i + 16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append(f"inline constexpr size_t {name}SpvSize = sizeof({name}Spv);")
    return "\n".join(lines)


def sanitize_glsl_es300(glsl: str, stage: str) -> str:
    if not isinstance(glsl, str) or "\x00" in glsl:
        raise ValueError("GLSL ES 3.00 source must be a NUL-free string")
    if stage not in ("vertex", "fragment"):
        raise ValueError(f"unsupported GLSL ES 3.00 stage: {stage!r}")
    # Ensure clean GLSL ES 3.00 output compatible with WebGL2Device sampler/UBO reflection.
    text = glsl.replace("\r\n", "\n").strip() + "\n"
    if stage == "vertex":
        # Strip explicit layout(binding = ...) on uniform blocks if emitted by spirv-cross.
        text = re.sub(r"layout\s*\(\s*binding\s*=\s*\d+\s*,\s*std140\s*\)", "layout(std140)", text)
        text = re.sub(r"layout\s*\(\s*std140\s*,\s*binding\s*=\s*\d+\s*\)", "layout(std140)", text)
    if stage == "fragment":
        text = re.sub(r"layout\s*\(\s*binding\s*=\s*\d+\s*\)\s*", "", text)
    # Compact only directive-free SPIRV-Cross output after the version line.
    # Keep original formatting if removing whitespace could join two operators.
    version, _, body = text.partition("\n")
    if (version != "#version 300 es" or any(token in body for token in ("#", "//", "/*", "\\"))
            or re.search(r"[<>!=*&|+/%^-]\s+[=<>*&|/]", body)):
        return text
    body = " ".join(body.split())
    body = re.sub(r"\s*([{}();,=<>?:*&|])\s*", r"\1", body)
    return version + "\n" + body + "\n"


def format_glsl_literal(name: str, text: str) -> str:
    if not _C_IDENT_RE.fullmatch(name):
        raise ValueError(f"invalid C++ symbol identifier: {name!r}")
    if not isinstance(text, str) or "\x00" in text:
        raise ValueError(f"GLSL literal for {name} contains NUL byte")
    if f"){_GLSL_RAW_DELIM}\"" in text or f"){_GLSL_RAW_DELIM}" in text:
        raise ValueError(f"GLSL literal for {name} contains raw string delimiter {_GLSL_RAW_DELIM!r}")
    return f'inline constexpr const char* {name}Glsl = R"{_GLSL_RAW_DELIM}({text}){_GLSL_RAW_DELIM}";'


def build_headers(
    *,
    sdk: Path | None = None,
    slangc: Path | None = None,
    toolchain_root: Path | None = None,
) -> tuple[str, str]:
    slang_bin, val_bin, cross_bin = resolve_shader_tools(
        sdk=sdk,
        slangc=slangc,
        toolchain_root=toolchain_root,
    )

    vk_parts = [
        "#pragma once",
        "",
        "// Auto-generated by engine/runtime_2d/shaders/compile_shaders.py (SPIR-V 1.3).",
        "// Do not hand-edit; edit *.slang sources and re-run compile_shaders.py.",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "namespace nova::runtime2d::shaders {",
        "",
    ]
    gl_parts = [
        "#pragma once",
        "",
        "// Auto-generated by engine/runtime_2d/shaders/compile_shaders.py (GLSL ES 3.00).",
        "// Do not hand-edit; edit *.slang sources and re-run compile_shaders.py.",
        "",
        "namespace nova::runtime2d::shaders {",
        "",
    ]

    with tempfile.TemporaryDirectory(prefix="nova_r2d_shaders_") as tmp:
        tmp_dir = Path(tmp)
        extra_roots = (tmp_dir, slang_bin.parent, val_bin.parent, cross_bin.parent)
        for src_name, entry, stage, sym in STAGES:
            src_path = HERE / src_name
            _check_no_symlink_components(HERE, src_path, src_name)
            if not src_path.is_file():
                raise FileNotFoundError(f"missing shader source: {src_name}")
            vk_spv = tmp_dir / f"{sym}_vk.spv"
            gl_spv = tmp_dir / f"{sym}_gl.spv"
            gl_out = tmp_dir / f"{sym}.glsl"

            # 1. Vulkan SPIR-V 1.3 (native uint4/uint vertex inputs matching MakeInstance2DVertexLayout)
            run_checked(
                [
                    str(slang_bin),
                    str(src_path),
                    "-target",
                    "spirv",
                    "-profile",
                    "spirv_1_3",
                    "-entry",
                    entry,
                    "-stage",
                    stage,
                    "-fvk-use-entrypoint-name",
                    "-o",
                    str(vk_spv),
                ],
                extra_roots=extra_roots,
            )
            # ADR-0028: the same SPIR-V 1.3 payload runs on Vulkan 1.1 and newer.
            vk_bytes = vk_spv.read_bytes()
            if vk_bytes[:8] != bytes.fromhex("0302230700030100"):
                raise RuntimeError(f"{src_name}:{entry} did not emit SPIR-V 1.3")
            run_checked([str(val_bin), "--target-env", "vulkan1.1", str(vk_spv)], extra_roots=extra_roots)
            vk_parts.append(format_spirv_array(sym, vk_bytes))
            vk_parts.append("")

            # 2. WebGL2 SPIR-V -> GLSL ES 3.00 (uvec4/uint inputs bound by WebGL2 glVertexAttribIPointer)
            run_checked(
                [
                    str(slang_bin),
                    str(src_path),
                    "-target",
                    "spirv",
                    "-profile",
                    "spirv_1_3",
                    "-entry",
                    entry,
                    "-stage",
                    stage,
                    "-o",
                    str(gl_spv),
                ],
                extra_roots=extra_roots,
            )
            run_checked([str(val_bin), "--target-env", "vulkan1.3", str(gl_spv)], extra_roots=extra_roots)
            # Use clean --es --version 300 with matched varying names across VS/FS for WebGL2.
            cross_cmd = [
                str(cross_bin),
                str(gl_spv),
                "--es",
                "--version",
                "300",
                "--remove-unused-variables",
                "--output",
                str(gl_out),
            ]
            if stage == "vertex":
                cross_cmd.extend(
                    [
                        "--rename-interface-variable",
                        "out",
                        "0",
                        "novaV0",
                        "--rename-interface-variable",
                        "out",
                        "1",
                        "novaV1",
                    ]
                )
            else:
                cross_cmd.extend(
                    [
                        "--rename-interface-variable",
                        "in",
                        "0",
                        "novaV0",
                        "--rename-interface-variable",
                        "in",
                        "1",
                        "novaV1",
                    ]
                )
            if sym in ("kQuadVs", "kQuadFs"):
                cross_cmd.extend(["--rename-interface-variable", "out" if stage == "vertex" else "in", "2", "novaV2"])
            run_checked(cross_cmd, extra_roots=extra_roots)
            glsl = sanitize_glsl_es300(gl_out.read_text(encoding="utf-8"), stage)
            gl_parts.append(format_glsl_literal(sym, glsl))
            gl_parts.append("")

    vk_parts.append("} // namespace nova::runtime2d::shaders")
    vk_parts.append("")
    gl_parts.append("} // namespace nova::runtime2d::shaders")
    gl_parts.append("")
    return "\n".join(vk_parts), "\n".join(gl_parts)


def _import_nova_shader():
    sys.dont_write_bytecode = True
    sc_str = str(SHADER_COMPILER_DIR)
    if sc_str not in sys.path:
        sys.path.insert(0, sc_str)
    from nova_shader.fragments import (
        compile_unified_v3_package,
        load_module_fragment,
        merge_shader_fragments,
    )
    from nova_shader.package_v2 import (
        validate_pass_specs_list,
        validate_project_config_no_legacy,
    )
    from nova_shader.request import ShaderError, parse_strict_json, validate_rel_path
    from nova_shader.toolchain import Toolchain, discover_toolchain

    return {
        "compile_unified_v3_package": compile_unified_v3_package,
        "load_module_fragment": load_module_fragment,
        "merge_shader_fragments": merge_shader_fragments,
        "validate_pass_specs_list": validate_pass_specs_list,
        "validate_project_config_no_legacy": validate_project_config_no_legacy,
        "parse_strict_json": parse_strict_json,
        "validate_rel_path": validate_rel_path,
        "ShaderError": ShaderError,
        "Toolchain": Toolchain,
        "discover_toolchain": discover_toolchain,
    }


def load_builtin_and_presentation_manifests(
    *,
    extra_fragments: list[Path] | tuple[Path, ...] = (),
    project_passes_path: Path | None = None,
    project_root: Path | None = None,
    include_presentation: bool = True,
):
    """Validate and merge builtin_shader_passes.json + presentation_shader_passes.json + module fragments."""
    ns = _import_nova_shader()
    builtin_path = HERE / "builtin_shader_passes.json"
    _check_no_symlink_components(HERE, builtin_path, "builtin_shader_passes.json")
    builtin_doc = ns["parse_strict_json"](
        _read_bounded_file(builtin_path, _MAX_MANIFEST_BYTES, "builtin_shader_passes.json"),
        require_canonical=False,
        error_code="shader_schema",
    )
    if not isinstance(builtin_doc, dict) or not isinstance(builtin_doc.get("shaderPasses"), list):
        raise ValueError("builtin_shader_passes.json must contain a 'shaderPasses' array")
    builtin_specs = ns["validate_pass_specs_list"](builtin_doc["shaderPasses"], source="builtin")

    fragments = []
    pres_path = HERE / "presentation_shader_passes.json"
    if include_presentation and pres_path.exists():
        _check_no_symlink_components(HERE, pres_path, "presentation_shader_passes.json")
        if not pres_path.is_file():
            raise ValueError("presentation_shader_passes.json must be a regular file")
        fragments.append(ns["load_module_fragment"](pres_path, default_source="builtin", allow_builtin_source=True))
    for idx, frag_path in enumerate(extra_fragments):
        validated_frag = _validate_path_arg(frag_path, f"--fragment[{idx}]")
        if validated_frag is None:
            raise ValueError(f"--fragment[{idx}] is required")
        if validated_frag.is_symlink():
            raise ValueError(f"--fragment[{idx}] must not be a symlink: {validated_frag.name}")
        if not validated_frag.is_file():
            raise FileNotFoundError(f"--fragment[{idx}] not found or not a regular file: {validated_frag.name}")
        fragments.append(ns["load_module_fragment"](validated_frag, default_source="project", allow_builtin_source=False))

    validated_project_root = _validate_path_arg(project_root, "--project-root")
    if validated_project_root is not None:
        if validated_project_root.is_symlink() or not validated_project_root.is_dir():
            raise ValueError("--project-root must be an existing non-symlink directory")

    project_specs = []
    if project_passes_path is not None:
        validated_proj = _validate_path_arg(project_passes_path, "--project-passes")
        if validated_proj is None:
            raise ValueError("--project-passes is required")
        proj_doc = ns["parse_strict_json"](
            _read_bounded_file(validated_proj, _MAX_MANIFEST_BYTES, "--project-passes"),
            require_canonical=False,
            error_code="shader_schema",
        )
        ns["validate_project_config_no_legacy"](proj_doc)
        project_specs = ns["validate_pass_specs_list"](proj_doc.get("shaderPasses", []), source="project")

    merged = ns["merge_shader_fragments"](
        builtin_specs=builtin_specs,
        builtin_root=HERE,
        fragments=fragments,
        project_specs=project_specs,
        project_root=validated_project_root,
    )
    return builtin_specs, fragments, project_specs, merged


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Compile or verify engine/runtime_2d Slang shaders and module fragments")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="Verify generated headers match .slang sources")
    mode.add_argument("--validate-manifests", action="store_true",
                      help="Validate builtin, presentation, and module shader fragment manifests without requiring SDK")
    mode.add_argument("--emit-unified", action="store_true",
                      help="Compile builtin + presentation + module fragments + project passes into unified v3 container")
    parser.add_argument("--sdk", type=Path, default=None, help="Vulkan SDK Bin directory (optional; uses VULKAN_SDK / PATH)")
    parser.add_argument("--slangc", type=Path, default=None, help="Path to slangc executable (optional; uses NOVA_SLANGC / PATH)")
    parser.add_argument("--toolchain-root", type=Path, default=None, help="Optional root directory containing vulkan-sdk / slang")
    parser.add_argument("--fragment", action="append", default=[], type=Path,
                        help="External module shader fragment JSON (e.g. P17 analytic / P19 compute; repeatable)")
    parser.add_argument("--project-passes", type=Path, default=None, help="Optional project JSON with shaderPasses")
    parser.add_argument("--project-root", type=Path, default=None, help="Source root for project shaderPasses")
    parser.add_argument("--target", choices=["web", "android", "windows", "ios"], default=None)
    parser.add_argument("--backend", choices=["WebGL2", "GLES3", "Vulkan", "D3D12", "Metal"], default=None)
    parser.add_argument("--build-id", default=None)
    parser.add_argument("--output", type=Path, default=None, help="Out-of-tree output directory for --emit-unified")
    parser.add_argument("--bundle-name", default="shaders.nvsh")
    parser.add_argument("--no-presentation-builtins", action="store_true",
                        help="Exclude presentation_shader_passes.json when validating/emitting")
    args = parser.parse_args(argv)

    try:
        sdk_arg = _validate_path_arg(args.sdk, "--sdk")
        slangc_arg = _validate_path_arg(args.slangc, "--slangc")
        tc_root_arg = _validate_path_arg(args.toolchain_root, "--toolchain-root")
        _validate_text(args.bundle_name, "--bundle-name")

        if args.validate_manifests:
            builtin_specs, fragments, project_specs, merged = load_builtin_and_presentation_manifests(
                extra_fragments=args.fragment,
                project_passes_path=args.project_passes,
                project_root=args.project_root,
                include_presentation=not args.no_presentation_builtins,
            )
            print(json.dumps({
                "ok": True,
                "builtinPasses": len(builtin_specs),
                "fragments": [f.module_id for f in fragments],
                "projectPasses": len(project_specs),
                "totalGraphicsPasses": len(merged.graphics_items),
                "totalComputePasses": len(merged.compute_items),
            }, indent=2, sort_keys=True))
            return 0

        if args.emit_unified:
            if not (args.target and args.backend and args.build_id is not None and args.output is not None):
                parser.error("--emit-unified requires --target, --backend, --build-id, and --output")
            build_id = _validate_text(args.build_id, "--build-id")
            out_dir = _validate_path_arg(args.output, "--output")
            if out_dir is None:
                raise ValueError("--output is required")
            if out_dir.is_symlink() or (out_dir.exists() and not out_dir.is_dir()):
                raise ValueError("--output must be a non-symlink directory")
            if out_dir.resolve().is_relative_to(REPO_ROOT):
                raise ValueError("--output must be outside the repository tree")

            ns = _import_nova_shader()
            ns["validate_rel_path"](args.bundle_name, "--bundle-name", error_code="shader_artifact")
            if "/" in args.bundle_name or not args.bundle_name.endswith(".nvsh") or len(args.bundle_name) <= 5:
                raise ValueError("--bundle-name must be a flat <name>.nvsh filename")

            builtin_specs, fragments, project_specs, _merged = load_builtin_and_presentation_manifests(
                extra_fragments=args.fragment,
                project_passes_path=args.project_passes,
                project_root=args.project_root,
                include_presentation=not args.no_presentation_builtins,
            )
            tools = ns["Toolchain"](sdk=sdk_arg, slang=slangc_arg, toolchain_root=tc_root_arg)
            res = ns["compile_unified_v3_package"](
                output_dir=out_dir,
                target=args.target,
                backend_type=args.backend,
                build_id=build_id,
                builtin_specs=builtin_specs,
                builtin_root=HERE,
                fragments=fragments,
                project_specs=project_specs,
                project_root=args.project_root,
                tools=tools,
                bundle_name=args.bundle_name,
            )
            omit = {"manifest", "manifestRaw", "bundleRaw"}
            print(json.dumps({k: v for k, v in res.items() if k not in omit}, indent=2, sort_keys=True))
            return 0

        vk_header, gl_header = build_headers(sdk=sdk_arg, slangc=slangc_arg, toolchain_root=tc_root_arg)
        vk_path = HERE / "generated/vulkan/runtime2d_shaders.hpp"
        gl_path = HERE / "generated/webgl2/runtime2d_shaders.hpp"

        if args.check:
            _check_no_symlink_components(HERE, vk_path, "generated vulkan header")
            _check_no_symlink_components(HERE, gl_path, "generated webgl2 header")
            if not vk_path.is_file() or vk_path.read_text(encoding="utf-8").replace("\r\n", "\n") != vk_header:
                print(f"MISMATCH: {vk_path.relative_to(REPO_ROOT).as_posix()}", file=sys.stderr)
                return 1
            if not gl_path.is_file() or gl_path.read_text(encoding="utf-8").replace("\r\n", "\n") != gl_header:
                print(f"MISMATCH: {gl_path.relative_to(REPO_ROOT).as_posix()}", file=sys.stderr)
                return 1
            print("OK: engine/runtime_2d shaders match offline generated headers")
            return 0

        _write_text_atomic(HERE, vk_path, vk_header, "generated vulkan header")
        _write_text_atomic(HERE, gl_path, gl_header, "generated webgl2 header")
        print(
            f"Wrote {vk_path.relative_to(REPO_ROOT).as_posix()} ({len(vk_header)} bytes) "
            f"and {gl_path.relative_to(REPO_ROOT).as_posix()} ({len(gl_header)} bytes)"
        )
        return 0
    except (ValueError, OSError, RuntimeError, json.JSONDecodeError, UnicodeError) as exc:
        print(exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
