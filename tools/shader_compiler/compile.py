"""CLI for single variants, catalog builds, verified loading, and unified v2 NVSH/prewarm packaging."""
import argparse
import json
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
)
from nova_shader.samples import SAMPLE_BUILD_ID, export_handoff_samples
from nova_shader.toolchain import SDK, SLANG, Toolchain


def main():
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

    args = parser.parse_args()
    try:
        if args.action == "probe":
            info = Toolchain.probe(sdk=args.sdk, slang=args.slangc, toolchain_root=args.toolchain_root)
            print(json.dumps({
                "available": info["available"],
                "missing": info["missing"],
                "resolved": {k: (str(v) if v else None) for k, v in info["paths"].items()},
                "dll": str(info["dll"]) if info["dll"] else None,
            }, indent=2))
            return 0

        if args.action in ("validate-v2", "validate-unified"):
            with args.manifest.open("rb") as stream:
                raw = stream.read(MAX_PREWARM_BYTES + 1)
            if not raw or len(raw) > MAX_PREWARM_BYTES:
                raise ShaderError("shader_artifact", "manifest length must be between 1 byte and 4 MiB")
            bundles = None
            if args.package_root is not None:
                pkg_root = args.package_root.resolve()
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
                        if resolved_disk.is_file():
                            if resolved_disk.stat().st_size > NVSH_MAX_BYTES:
                                raise ShaderError("shader_artifact", f"NVSH bundle exceeds 64 MiB limit: {bp!r}")
                            bundles[bp] = resolved_disk.read_bytes()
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
            print(json.dumps(summary, indent=2))
            return 0

        if args.output is None:
            parser.error("--output is required for this action")

        if args.action == "export-samples":
            summary = export_handoff_samples(args.output, build_id=args.build_id)
            print(json.dumps(summary, indent=2))
            return 0

        if args.action == "build-unified":
            builtin_doc = parse_strict_json(args.builtin_passes.read_bytes(), require_canonical=False, error_code="shader_schema")
            if not isinstance(builtin_doc, dict) or not isinstance(builtin_doc.get("shaderPasses"), list):
                raise ShaderError("shader_schema", "builtin-passes JSON must contain a 'shaderPasses' array")
            builtin_specs = validate_pass_specs_list(builtin_doc["shaderPasses"], source="builtin")
            loaded_fragments = []
            for bf in args.builtin_fragment:
                loaded_fragments.append(load_module_fragment(bf, default_source="builtin", allow_builtin_source=True))
            for mf in args.fragment:
                loaded_fragments.append(load_module_fragment(mf, default_source="project", allow_builtin_source=False))
            project_specs = []
            if args.project_passes is not None:
                project_doc = parse_strict_json(args.project_passes.read_bytes(), require_canonical=False, error_code="shader_schema")
                validate_project_config_no_legacy(project_doc)
                raw_proj_passes = project_doc.get("shaderPasses", [])
                project_specs = validate_pass_specs_list(raw_proj_passes, source="project")
            tools = Toolchain(args.sdk, args.slangc, args.toolchain_root)
            result = compile_unified_v3_package(
                output_dir=args.output,
                target=args.target,
                backend_type=args.backend,
                build_id=args.build_id,
                builtin_specs=builtin_specs,
                builtin_root=args.builtin_root,
                fragments=loaded_fragments,
                project_specs=project_specs,
                project_root=args.project_root,
                tools=tools,
                bundle_name=args.bundle_name,
            )
            omit = {"manifest", "manifestRaw", "bundleRaw"}
            print(json.dumps({k: v for k, v in result.items() if k not in omit}, indent=2))
            return 0

        if args.action == "build-v2":
            builtin_doc = parse_strict_json(args.builtin_passes.read_bytes(), require_canonical=False, error_code="shader_schema")
            if not isinstance(builtin_doc, dict) or not isinstance(builtin_doc.get("shaderPasses"), list):
                raise ShaderError("shader_schema", "builtin-passes JSON must contain a 'shaderPasses' array")
            builtin_specs = validate_pass_specs_list(builtin_doc["shaderPasses"], source="builtin")
            project_specs = []
            if args.project_passes is not None:
                project_doc = parse_strict_json(args.project_passes.read_bytes(), require_canonical=False, error_code="shader_schema")
                validate_project_config_no_legacy(project_doc)
                raw_proj_passes = project_doc.get("shaderPasses", [])
                project_specs = validate_pass_specs_list(raw_proj_passes, source="project")
            tools = Toolchain(args.sdk, args.slangc, args.toolchain_root)
            result = compile_unified_v2_package(
                output_dir=args.output,
                target=args.target,
                backend_type=args.backend,
                build_id=args.build_id,
                builtin_specs=builtin_specs,
                builtin_root=args.builtin_root,
                project_specs=project_specs,
                project_root=args.project_root,
                tools=tools,
                bundle_name=args.bundle_name,
            )
            print(json.dumps({k: v for k, v in result.items() if k != "manifest"}, indent=2))
            return 0

        if args.action == "bind":
            products = [bind_variant(args.output, args.shader_id, args.variant_key, args.reflection_sha256,
                                     root=args.root)]
        else:
            requests = catalog() if args.action == "catalog" else [
                Request(args.shader_id, args.source, args.entry, args.stage, tuple(args.D),
                        tuple(args.profile or PROFILES), args.surface)]
            products = Compiler(args.output, args.root, Toolchain(args.sdk, args.slangc, args.toolchain_root)).build(
                requests, replace=args.action == "catalog")
        print(json.dumps([dict(p.record, cacheHit=p.cache_hit) for p in products], indent=2))
    except (ShaderError, OSError, json.JSONDecodeError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
