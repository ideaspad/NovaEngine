"""CLI for single variants, catalog builds, verified loading, and unified v2/v3 NVSH/prewarm packaging."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys

sys.dont_write_bytecode = True
from nova_shader.catalog import catalog
from nova_shader.compiler import Compiler, bind_variant
from nova_shader.container import validate_unified_v3
from nova_shader.fragments import compile_unified_v3_package, load_module_fragment
from nova_shader.nvsh import NVSH_MAX_BYTES
from nova_shader.package_v2 import (
    MAX_PREWARM_BYTES,
    compile_unified_v2_package,
    validate_pass_specs_list,
    validate_prewarm_v2,
    validate_project_config_no_legacy,
)
from nova_shader.request import (
    PROFILES,
    ROOT,
    Request,
    ShaderError,
    parse_strict_json,
    validate_rel_path,
    validate_utf8_name,
)
from nova_shader.samples import SAMPLE_BUILD_ID, export_handoff_samples
from nova_shader.toolchain import SDK, SLANG, Toolchain

_MAX_PASS_SPEC_BYTES = 16 * 1024 * 1024


def _has_forbidden_path_chars(raw: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in raw)


def _validate_cli_path(value: Path | str | None, field: str, *, error_code: str = "shader_artifact") -> Path | None:
    if value is None:
        return None
    if not isinstance(value, (str, os.PathLike)):
        raise ShaderError(error_code, f"{field} must be a path")
    raw = os.fspath(value)
    if not isinstance(raw, str) or not raw.strip() or _has_forbidden_path_chars(raw):
        raise ShaderError(error_code, f"{field} is empty or contains forbidden characters")
    return Path(raw)


def _validate_existing_dir(value: Path | str, field: str, *, error_code: str = "shader_artifact") -> Path:
    path = _validate_cli_path(value, field, error_code=error_code)
    if path is None:
        raise ShaderError(error_code, f"{field} is required")
    if path.is_symlink():
        raise ShaderError(error_code, f"{field} must not be a symlink")
    if not path.is_dir():
        raise ShaderError(error_code, f"{field} must be an existing directory")
    return path.resolve()


def _validate_output_dir(value: Path | str, field: str = "--output", *, error_code: str = "shader_artifact") -> Path:
    path = _validate_cli_path(value, field, error_code=error_code)
    if path is None:
        raise ShaderError(error_code, f"{field} is required")
    if path.is_symlink():
        raise ShaderError(error_code, f"{field} must not be a symlink")
    if path.exists() and not path.is_dir():
        raise ShaderError(error_code, f"{field} exists and is not a directory")
    return path


def _read_bounded_regular_file(
    value: Path | str,
    max_bytes: int,
    field: str,
    *,
    error_code: str = "shader_artifact",
    require_non_empty: bool = False,
) -> bytes:
    path = _validate_cli_path(value, field, error_code=error_code)
    if path is None:
        raise ShaderError(error_code, f"{field} is required")
    if path.is_symlink():
        raise ShaderError(error_code, f"{field} must not be a symlink")
    if not path.is_file():
        raise ShaderError(error_code, f"{field} not found or not a regular file")
    st = path.stat()
    if st.st_size > max_bytes:
        raise ShaderError(error_code, f"{field} exceeds {max_bytes} byte limit")
    with path.open("rb") as stream:
        raw = stream.read(max_bytes + 1)
    if len(raw) > max_bytes or (require_non_empty and not raw):
        raise ShaderError(error_code, f"{field} length must be between {1 if require_non_empty else 0} and {max_bytes} bytes")
    return raw


def _validate_bundle_name(bundle_name: str) -> str:
    validate_rel_path(bundle_name, "--bundle-name", error_code="shader_artifact")
    if "/" in bundle_name or not bundle_name.endswith(".nvsh") or len(bundle_name) <= 5:
        raise ShaderError("shader_artifact", f"--bundle-name must be a flat <name>.nvsh filename, got {bundle_name!r}")
    return bundle_name


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=None)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--sdk", type=Path, default=SDK, help="Vulkan SDK Bin directory (optional; uses VULKAN_SDK / PATH)")
    parser.add_argument("--slangc", type=Path, default=SLANG, help="Path to slangc executable (optional; uses NOVA_SLANGC / PATH)")
    parser.add_argument("--toolchain-root", type=Path, default=None, help="Optional root directory containing vulkan-sdk / slang")
    sub = parser.add_subparsers(dest="action", required=True)

    sub.add_parser("probe", help="Report shader toolchain availability without failing")
    sub.add_parser("catalog", help="Build full fixture catalog (legacy v1 index)")

    build = sub.add_parser("build", help="Compile a single shader variant (legacy v1 index)")
    build.add_argument("--shader-id", required=True)
    build.add_argument("--source", required=True)
    build.add_argument("--entry", default="")
    build.add_argument("--stage", default="")
    build.add_argument("-D", action="append", default=[])
    build.add_argument("--profile", action="append")
    build.add_argument("--surface", default="direct", choices=["direct", "fbo"])

    bind = sub.add_parser("bind", help="Verify and bind a compiled variant from variant_index.json")
    bind.add_argument("shader_id")
    bind.add_argument("variant_key")
    bind.add_argument("reflection_sha256")

    build_v2 = sub.add_parser("build-v2", help="Compile builtin and project passes into target NVSH and pso_prewarm.json v2")
    build_v2.add_argument("--target", required=True, choices=["web", "android", "windows", "ios"])
    build_v2.add_argument("--backend", required=True, choices=["WebGL2", "GLES3", "Vulkan", "D3D12", "Metal"])
    build_v2.add_argument("--build-id", required=True)
    build_v2.add_argument("--builtin-passes", required=True, type=Path, help="JSON file with {\"shaderPasses\": [...]}")
    build_v2.add_argument("--builtin-root", required=True, type=Path)
    build_v2.add_argument("--project-passes", type=Path, default=None, help="Optional project JSON with {\"shaderPasses\": [...]}")
    build_v2.add_argument("--project-root", type=Path, default=None)
    build_v2.add_argument("--bundle-name", default="shaders.nvsh")

    val_v2 = sub.add_parser("validate-v2", help="Validate pso_prewarm.json v2 and referenced NVSH v1 or Metal v2 bundles")
    val_v2.add_argument("--manifest", required=True, type=Path)
    val_v2.add_argument("--package-root", type=Path, default=None)
    val_v2.add_argument("--expected-target", default=None)
    val_v2.add_argument("--expected-backend", default=None)
    val_v2.add_argument("--expected-build-id", default=None)

    exp_samples = sub.add_parser("export-samples", help="Export reproducible positive & negative v2 package samples + SHA-256")
    exp_samples.add_argument("--build-id", default=SAMPLE_BUILD_ID)

    build_u3 = sub.add_parser(
        "build-unified",
        help="Compile builtin passes, module fragments (P17/P19), and project shaderPasses into a unified v3 container",
    )
    build_u3.add_argument("--target", required=True, choices=["web", "android", "windows", "ios"])
    build_u3.add_argument("--backend", required=True, choices=["WebGL2", "GLES3", "Vulkan", "D3D12", "Metal"])
    build_u3.add_argument("--build-id", required=True)
    build_u3.add_argument("--builtin-passes", required=True, type=Path, help="JSON file with {\"shaderPasses\": [...]}")
    build_u3.add_argument("--builtin-root", required=True, type=Path)
    build_u3.add_argument("--fragment", action="append", default=[], type=Path,
                          help="Optional module shader fragment JSON (repeatable; e.g. P17 analytic or P19 compute)")
    build_u3.add_argument("--builtin-fragment", action="append", default=[], type=Path,
                          help="Optional trusted builtin shader fragment JSON (repeatable)")
    build_u3.add_argument("--project-passes", type=Path, default=None, help="Optional project JSON with {\"shaderPasses\": [...]}")
    build_u3.add_argument("--project-root", type=Path, default=None)
    build_u3.add_argument("--bundle-name", default="shaders.nvsh")

    val_u3 = sub.add_parser("validate-unified", help="Validate unified schemaVersion=3 manifest and referenced NVSH bundles")
    val_u3.add_argument("--manifest", required=True, type=Path)
    val_u3.add_argument("--package-root", type=Path, default=None)
    val_u3.add_argument("--expected-target", default=None)
    val_u3.add_argument("--expected-backend", default=None)
    val_u3.add_argument("--expected-build-id", default=None)

    args = parser.parse_args(argv)
    try:
        sdk_path = _validate_cli_path(args.sdk, "--sdk", error_code="toolchain")
        slangc_path = _validate_cli_path(args.slangc, "--slangc", error_code="toolchain")
        tc_root_path = _validate_cli_path(args.toolchain_root, "--toolchain-root", error_code="toolchain")

        if args.action == "probe":
            info = Toolchain.probe(sdk=sdk_path, slang=slangc_path, toolchain_root=tc_root_path)
            print(json.dumps({
                "available": info["available"],
                "missing": info["missing"],
                "resolved": {k: (str(v) if v else None) for k, v in info["paths"].items()},
                "dll": str(info["dll"]) if info["dll"] else None,
            }, indent=2, sort_keys=True))
            return 0

        if args.action in ("validate-v2", "validate-unified"):
            if args.expected_target is not None:
                validate_utf8_name(args.expected_target, "--expected-target", error_code="shader_target")
            if args.expected_backend is not None:
                validate_utf8_name(args.expected_backend, "--expected-backend", error_code="shader_target")
            if args.expected_build_id is not None:
                validate_utf8_name(args.expected_build_id, "--expected-build-id", error_code="shader_schema")

            raw = _read_bounded_regular_file(
                args.manifest,
                MAX_PREWARM_BYTES,
                "--manifest",
                error_code="shader_artifact",
                require_non_empty=True,
            )
            bundles = None
            if args.package_root is not None:
                pkg_root = _validate_existing_dir(args.package_root, "--package-root", error_code="shader_artifact")
                parsed_preview = parse_strict_json(raw, require_canonical=True, error_code="shader_schema")
                if not isinstance(parsed_preview, dict):
                    raise ShaderError("shader_schema", "manifest root must be a JSON object")
                raw_stages = parsed_preview.get("stages")
                if isinstance(raw_stages, list):
                    bundles = {}
                    for idx, st in enumerate(raw_stages):
                        if not isinstance(st, dict):
                            continue
                        bp = st.get("bundlePath")
                        if not isinstance(bp, str):
                            continue
                        validate_rel_path(bp, f"stages[{idx}].bundlePath", error_code="shader_artifact")
                        if bp in bundles:
                            continue
                        disk = pkg_root / bp
                        # Reject symlinks or any resolved path escaping pkg_root before reading (SHADER_PACKAGE.md §1).
                        cur = pkg_root
                        for part in bp.split("/"):
                            cur = cur / part
                            if cur.is_symlink():
                                raise ShaderError("shader_artifact", f"bundlePath traverses symlink: {bp!r}")
                        resolved_disk = disk.resolve()
                        if not resolved_disk.is_relative_to(pkg_root):
                            raise ShaderError("shader_artifact", f"bundlePath escapes package root: {bp!r}")
                        if resolved_disk.exists():
                            if not resolved_disk.is_file():
                                raise ShaderError("shader_artifact", f"bundlePath is not a regular file: {bp!r}")
                            if resolved_disk.stat().st_size > NVSH_MAX_BYTES:
                                raise ShaderError("shader_artifact", f"NVSH bundle exceeds 64 MiB limit: {bp!r}")
                            with resolved_disk.open("rb") as bstream:
                                bdata = bstream.read(NVSH_MAX_BYTES + 1)
                            if len(bdata) > NVSH_MAX_BYTES:
                                raise ShaderError("shader_artifact", f"NVSH bundle exceeds 64 MiB limit: {bp!r}")
                            bundles[bp] = bdata
            validator = validate_unified_v3 if args.action == "validate-unified" else validate_prewarm_v2
            validated = validator(
                raw,
                expected_target=args.expected_target,
                expected_backend=args.expected_backend,
                expected_build_id=args.expected_build_id,
                bundle_bytes_by_path=bundles,
            )
            summary = {
                "ok": True,
                "schemaVersion": validated["schemaVersion"],
                "target": validated["target"],
                "backendType": validated["backendType"],
                "buildId": validated["buildId"],
                "stages": len(validated["stages"]),
                "programs": len(validated["programs"]),
                "pipelines": len(validated["pipelines"]),
                "uses": len(validated["uses"]),
            }
            if args.action == "validate-unified":
                summary["computePipelines"] = len(validated["computePipelines"])
                summary["computeUses"] = len(validated["computeUses"])
            print(json.dumps(summary, indent=2, sort_keys=True))
            return 0

        if args.output is None:
            parser.error("--output is required for this action")
        output_dir = _validate_output_dir(args.output, "--output", error_code="shader_artifact")

        if args.action == "export-samples":
            validate_utf8_name(args.build_id, "--build-id", error_code="shader_schema")
            summary = export_handoff_samples(output_dir, build_id=args.build_id)
            print(json.dumps(summary, indent=2, sort_keys=True))
            return 0

        if args.action == "build-unified":
            validate_utf8_name(args.build_id, "--build-id", error_code="shader_schema")
            bundle_name = _validate_bundle_name(args.bundle_name)
            builtin_root = _validate_existing_dir(args.builtin_root, "--builtin-root", error_code="shader_artifact")
            project_root = (
                _validate_existing_dir(args.project_root, "--project-root", error_code="shader_artifact")
                if args.project_root is not None
                else None
            )
            builtin_raw = _read_bounded_regular_file(
                args.builtin_passes, _MAX_PASS_SPEC_BYTES, "--builtin-passes", error_code="shader_artifact"
            )
            builtin_doc = parse_strict_json(builtin_raw, require_canonical=False, error_code="shader_schema")
            if not isinstance(builtin_doc, dict) or not isinstance(builtin_doc.get("shaderPasses"), list):
                raise ShaderError("shader_schema", "builtin-passes JSON must contain a 'shaderPasses' array")
            builtin_specs = validate_pass_specs_list(builtin_doc["shaderPasses"], source="builtin")
            loaded_fragments = []
            for idx, bf in enumerate(args.builtin_fragment):
                bf_path = _validate_cli_path(bf, f"--builtin-fragment[{idx}]", error_code="shader_artifact")
                if bf_path is None or bf_path.is_symlink() or not bf_path.is_file():
                    raise ShaderError("shader_artifact", f"--builtin-fragment[{idx}] must be a non-symlink regular file")
                loaded_fragments.append(load_module_fragment(bf_path, default_source="builtin", allow_builtin_source=True))
            for idx, mf in enumerate(args.fragment):
                mf_path = _validate_cli_path(mf, f"--fragment[{idx}]", error_code="shader_artifact")
                if mf_path is None or mf_path.is_symlink() or not mf_path.is_file():
                    raise ShaderError("shader_artifact", f"--fragment[{idx}] must be a non-symlink regular file")
                loaded_fragments.append(load_module_fragment(mf_path, default_source="project", allow_builtin_source=False))
            project_specs = []
            if args.project_passes is not None:
                proj_raw = _read_bounded_regular_file(
                    args.project_passes, _MAX_PASS_SPEC_BYTES, "--project-passes", error_code="shader_artifact"
                )
                project_doc = parse_strict_json(proj_raw, require_canonical=False, error_code="shader_schema")
                validate_project_config_no_legacy(project_doc)
                raw_proj_passes = project_doc.get("shaderPasses", [])
                project_specs = validate_pass_specs_list(raw_proj_passes, source="project")
            tools = Toolchain(sdk_path, slangc_path, tc_root_path)
            result = compile_unified_v3_package(
                output_dir=output_dir,
                target=args.target,
                backend_type=args.backend,
                build_id=args.build_id,
                builtin_specs=builtin_specs,
                builtin_root=builtin_root,
                fragments=loaded_fragments,
                project_specs=project_specs,
                project_root=project_root,
                tools=tools,
                bundle_name=bundle_name,
            )
            omit = {"manifest", "manifestRaw", "bundleRaw"}
            print(json.dumps({k: v for k, v in result.items() if k not in omit}, indent=2, sort_keys=True))
            return 0

        if args.action == "build-v2":
            validate_utf8_name(args.build_id, "--build-id", error_code="shader_schema")
            bundle_name = _validate_bundle_name(args.bundle_name)
            builtin_root = _validate_existing_dir(args.builtin_root, "--builtin-root", error_code="shader_artifact")
            project_root = (
                _validate_existing_dir(args.project_root, "--project-root", error_code="shader_artifact")
                if args.project_root is not None
                else None
            )
            builtin_raw = _read_bounded_regular_file(
                args.builtin_passes, _MAX_PASS_SPEC_BYTES, "--builtin-passes", error_code="shader_artifact"
            )
            builtin_doc = parse_strict_json(builtin_raw, require_canonical=False, error_code="shader_schema")
            if not isinstance(builtin_doc, dict) or not isinstance(builtin_doc.get("shaderPasses"), list):
                raise ShaderError("shader_schema", "builtin-passes JSON must contain a 'shaderPasses' array")
            builtin_specs = validate_pass_specs_list(builtin_doc["shaderPasses"], source="builtin")
            project_specs = []
            if args.project_passes is not None:
                proj_raw = _read_bounded_regular_file(
                    args.project_passes, _MAX_PASS_SPEC_BYTES, "--project-passes", error_code="shader_artifact"
                )
                project_doc = parse_strict_json(proj_raw, require_canonical=False, error_code="shader_schema")
                validate_project_config_no_legacy(project_doc)
                raw_proj_passes = project_doc.get("shaderPasses", [])
                project_specs = validate_pass_specs_list(raw_proj_passes, source="project")
            tools = Toolchain(sdk_path, slangc_path, tc_root_path)
            result = compile_unified_v2_package(
                output_dir=output_dir,
                target=args.target,
                backend_type=args.backend,
                build_id=args.build_id,
                builtin_specs=builtin_specs,
                builtin_root=builtin_root,
                project_specs=project_specs,
                project_root=project_root,
                tools=tools,
                bundle_name=bundle_name,
            )
            print(json.dumps({k: v for k, v in result.items() if k != "manifest"}, indent=2, sort_keys=True))
            return 0

        root_dir = _validate_existing_dir(args.root, "--root", error_code="path")
        if args.action == "bind":
            validate_utf8_name(args.shader_id, "shader_id", error_code="id")
            validate_utf8_name(args.variant_key, "variant_key", error_code="stale")
            validate_utf8_name(args.reflection_sha256, "reflection_sha256", allow_empty=True, error_code="stale")
            products = [bind_variant(output_dir, args.shader_id, args.variant_key, args.reflection_sha256,
                                     root=root_dir)]
        else:
            if args.action == "build":
                validate_utf8_name(args.shader_id, "--shader-id", error_code="id")
                validate_utf8_name(args.source, "--source", error_code="path")
                validate_utf8_name(args.entry, "--entry", allow_empty=True, error_code="entry")
                validate_utf8_name(args.stage, "--stage", allow_empty=True, error_code="stage")
                for idx, define in enumerate(args.D):
                    validate_utf8_name(define, f"-D[{idx}]", error_code="define")
                for idx, prof in enumerate(args.profile or ()):
                    validate_utf8_name(prof, f"--profile[{idx}]", error_code="profile")
            requests = catalog() if args.action == "catalog" else [
                Request(args.shader_id, args.source, args.entry, args.stage, tuple(args.D),
                        tuple(args.profile or PROFILES), args.surface)]
            products = Compiler(output_dir, root_dir, Toolchain(sdk_path, slangc_path, tc_root_path)).build(
                requests, replace=args.action == "catalog")
        print(json.dumps([dict(p.record, cacheHit=p.cache_hit) for p in products], indent=2, sort_keys=True))
    except (ShaderError, OSError, ValueError, UnicodeError, json.JSONDecodeError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
