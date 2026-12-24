"""Module fragment shader manifest loader, conflict checker, and unified v3 compiler entrypoint.

Allows downstream modules (P17 analytic VFX, P19 compute VFX, presentation extended materials,
and TD-019 project shaderPasses) to contribute graphics and compute shader passes as independent
fragments without modifying engine/runtime_2d/shaders/builtin_shader_passes.json.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
from tempfile import TemporaryDirectory
from typing import Any, Callable

from .container import (
    ComputeSectionHook,
    VALID_COMPUTE_CAPABILITIES,
    VALID_COMPUTE_DRAW_MODES,
    build_compute_pipeline_record_v3,
    build_pipeline_record_v3,
    build_program_record_v3,
    build_stage_record_v3,
    emit_unified_v3_container,
)
from .nvsh import resolve_target_spec
from .package_v2 import (
    VALID_ORIENTATIONS,
    VALID_SLOT_COUNTS,
    VALID_SOURCES,
    VALID_TIERS,
    PackageError,
    _PASS_SPEC_KEYS,
    _STATE_KEYS,
    _check_build_id,
    _check_exact_keys,
    _check_strictly_sorted,
    _stage_sources,
    _utf8_key,
    validate_fixed_state,
    validate_pass_spec,
    validate_pass_specs_list,
    validate_project_config_no_legacy,
)
from .reflection import (
    MAX_WORKGROUP_AXIS,
    MAX_WORKGROUP_INVOCATIONS,
    reflect_to_unified,
    validate_stage_varying_interface,
)
from .request import (
    NAME,
    Request,
    digest,
    parse_strict_json,
    validate_rel_path,
    validate_u32,
    validate_utf8_name,
)

FRAGMENT_VERSION = 1
_MAX_FRAGMENT_FILE_BYTES = 16 * 1024 * 1024
_RESERVED_MODULE_IDS = frozenset({"builtin", "project"})

_FRAGMENT_REQUIRED_KEYS = frozenset({"fragmentVersion", "moduleId", "graphicsPasses", "computePasses"})
_FRAGMENT_ALLOWED_KEYS = _FRAGMENT_REQUIRED_KEYS | frozenset({"source", "sourceRoot"})

_EXTENDED_GRAPHICS_PASS_ALLOWED = _PASS_SPEC_KEYS | frozenset({"purpose", "staticCurveReads"})

_COMPUTE_PASS_REQUIRED_KEYS = frozenset({
    "materialId", "passId", "compute", "defines",
    "workgroupSize", "sharedMemoryBytes", "requiredCapabilities",
    "drawMode", "usage",
})
_COMPUTE_PASS_ALLOWED_KEYS = _COMPUTE_PASS_REQUIRED_KEYS | frozenset({"pairedGraphics", "targetPolicy"})

VALID_TARGET_POLICIES = frozenset({"compute_capable_only", "required"})
VALID_PURPOSES = frozenset({
    "base_quad",
    "base_mesh",
    "stencil_mask",
    "extended_quad_inline",
    "extended_quad_param_page",
    "extended_mesh_tint",
    "analytic_particle",
    "compute_consumer_graphics",
    "custom_project",
})


@dataclass(frozen=True)
class FragmentInput:
    """One validated module shader fragment paired with its source root directory."""
    module_id: str
    source: str  # "builtin" | "project"
    source_root: Path
    graphics_passes: tuple[dict[str, Any], ...]
    compute_passes: tuple[dict[str, Any], ...]


def _validate_graphics_pass_fragment_entry(spec: Any, *, source: str, field: str) -> dict[str, Any]:
    if not isinstance(spec, dict):
        raise PackageError("shader_schema", f"{field} must be a JSON object", field=field)
    unknown = set(spec.keys()) - _EXTENDED_GRAPHICS_PASS_ALLOWED
    if unknown:
        raise PackageError("shader_schema", f"{field} has unknown keys {sorted(unknown)}", field=field)
    missing = _PASS_SPEC_KEYS - set(spec.keys())
    if missing:
        raise PackageError("shader_schema", f"{field} missing required keys {sorted(missing)}", field=field)

    base_only = {k: spec[k] for k in _PASS_SPEC_KEYS}
    validate_pass_spec(base_only, source=source)

    if source == "project":
        for stage_role in ("vertex", "fragment"):
            sid = spec[stage_role][0]
            if sid.startswith("Runtime2D."):
                raise PackageError(
                    "shader_schema",
                    f"{field}.{stage_role}[0] uses reserved 'Runtime2D.' shaderId prefix",
                    field=f"{field}.{stage_role}[0]",
                )

    if "purpose" in spec:
        purpose = validate_utf8_name(spec["purpose"], f"{field}.purpose", error_code="shader_schema")
        if purpose not in VALID_PURPOSES:
            raise PackageError("shader_schema", f"unknown pass purpose {purpose!r}", field=f"{field}.purpose")
    if "staticCurveReads" in spec:
        validate_u32(spec["staticCurveReads"], f"{field}.staticCurveReads", error_code="shader_schema")
    return dict(spec)


def _validate_compute_pass_fragment_entry(spec: Any, *, source: str, field: str) -> dict[str, Any]:
    if not isinstance(spec, dict):
        raise PackageError("shader_schema", f"{field} must be a JSON object", field=field)
    unknown = set(spec.keys()) - _COMPUTE_PASS_ALLOWED_KEYS
    if unknown:
        raise PackageError("shader_schema", f"{field} has unknown keys {sorted(unknown)}", field=field)
    missing = _COMPUTE_PASS_REQUIRED_KEYS - set(spec.keys())
    if missing:
        raise PackageError("shader_schema", f"{field} missing required keys {sorted(missing)}", field=field)

    mat_id = validate_utf8_name(spec["materialId"], f"{field}.materialId", error_code="shader_schema")
    validate_utf8_name(spec["passId"], f"{field}.passId", error_code="shader_schema")
    if source == "project" and mat_id.startswith("Runtime2D."):
        raise PackageError("shader_schema", f"{field}.materialId uses reserved 'Runtime2D.' prefix", field=f"{field}.materialId")

    comp = spec["compute"]
    if not isinstance(comp, list) or len(comp) != 3:
        raise PackageError("shader_schema", f"{field}.compute must be [shaderId, relPath, sourceEntry]", field=f"{field}.compute")
    cs_sid = validate_utf8_name(comp[0], f"{field}.compute[0]", error_code="shader_schema")
    if source == "project" and cs_sid.startswith("Runtime2D."):
        raise PackageError("shader_schema", f"{field}.compute[0] uses reserved 'Runtime2D.' prefix", field=f"{field}.compute[0]")
    validate_rel_path(comp[1], f"{field}.compute[1]", error_code="shader_artifact")
    if comp[1].startswith("-"):
        raise PackageError("shader_artifact", f"{field}.compute[1] must not start with '-'", field=f"{field}.compute[1]")
    cs_entry = validate_utf8_name(comp[2], f"{field}.compute[2]", error_code="shader_schema")
    if not re.fullmatch(NAME, cs_entry):
        raise PackageError("shader_schema", f"{field}.compute[2] must be a valid entry identifier", field=f"{field}.compute[2]")

    defines = spec["defines"]
    if not isinstance(defines, list):
        raise PackageError("shader_schema", f"{field}.defines must be an array", field=f"{field}.defines")
    seen_defs: dict[str, str] = {}
    for idx, pair in enumerate(defines):
        if not isinstance(pair, list) or len(pair) != 2:
            raise PackageError("shader_schema", f"{field}.defines[{idx}] must be [name, value]", field=f"{field}.defines[{idx}]")
        k = validate_utf8_name(pair[0], f"{field}.defines[{idx}][0]", error_code="shader_schema")
        v = validate_utf8_name(pair[1], f"{field}.defines[{idx}][1]", allow_empty=True, error_code="shader_schema")
        if k in seen_defs and seen_defs[k] != v:
            raise PackageError("shader_schema", f"conflicting duplicate define {k!r}", field=f"{field}.defines[{idx}]")
        seen_defs[k] = v

    wg = spec["workgroupSize"]
    if not isinstance(wg, list) or len(wg) != 3:
        raise PackageError("shader_schema", f"{field}.workgroupSize must be [x,y,z]", field=f"{field}.workgroupSize")
    wg_vals = [validate_u32(x, f"{field}.workgroupSize[{i}]", error_code="shader_schema") for i, x in enumerate(wg)]
    if any(x == 0 or x > MAX_WORKGROUP_AXIS for x in wg_vals) or (wg_vals[0] * wg_vals[1] * wg_vals[2]) > MAX_WORKGROUP_INVOCATIONS:
        raise PackageError("shader_pipeline", f"invalid compute workgroupSize {wg_vals!r}", field=f"{field}.workgroupSize")

    shmem = validate_u32(spec["sharedMemoryBytes"], f"{field}.sharedMemoryBytes", error_code="shader_schema")
    if shmem > 65536:
        raise PackageError("shader_pipeline", f"sharedMemoryBytes {shmem} exceeds 65536", field=f"{field}.sharedMemoryBytes")

    caps = spec["requiredCapabilities"]
    if not isinstance(caps, list) or not caps:
        raise PackageError("shader_schema", f"{field}.requiredCapabilities must be a non-empty array", field=f"{field}.requiredCapabilities")
    seen_caps: set[str] = set()
    for idx, cap in enumerate(caps):
        validate_utf8_name(cap, f"{field}.requiredCapabilities[{idx}]", error_code="shader_schema")
        if cap not in VALID_COMPUTE_CAPABILITIES:
            raise PackageError("shader_pipeline", f"unknown compute capability {cap!r}", field=f"{field}.requiredCapabilities[{idx}]")
        if cap in seen_caps:
            raise PackageError("shader_schema", f"duplicate compute capability {cap!r}", field=f"{field}.requiredCapabilities[{idx}]")
        seen_caps.add(cap)
    if "Compute" not in seen_caps:
        raise PackageError("shader_pipeline", f"{field}.requiredCapabilities must include 'Compute'", field=f"{field}.requiredCapabilities")

    draw_mode = spec["drawMode"]
    if draw_mode not in VALID_COMPUTE_DRAW_MODES:
        raise PackageError("shader_schema", f"invalid compute drawMode {draw_mode!r}", field=f"{field}.drawMode")
    if draw_mode == "IndirectIndexed" and "IndirectIndexed" not in seen_caps:
        raise PackageError("shader_pipeline", f"{field} drawMode=IndirectIndexed requires 'IndirectIndexed' capability", field=f"{field}.drawMode")

    usage = spec["usage"]
    if not isinstance(usage, list) or not usage:
        raise PackageError("shader_schema", f"{field}.usage must be a non-empty array of [tier, sceneId]", field=f"{field}.usage")
    seen_usage: set[tuple[str, str]] = set()
    for idx, row in enumerate(usage):
        if not isinstance(row, list) or len(row) != 2:
            raise PackageError("shader_schema", f"{field}.usage[{idx}] must be [tier, sceneId]", field=f"{field}.usage[{idx}]")
        tier, scene_id = row
        if tier not in VALID_TIERS:
            raise PackageError("shader_schema", f"invalid tier {tier!r}", field=f"{field}.usage[{idx}][0]")
        validate_utf8_name(scene_id, f"{field}.usage[{idx}][1]", allow_empty=(tier != "scene"), error_code="shader_schema")
        if tier != "scene" and scene_id != "":
            raise PackageError("shader_schema", f"non-scene tier {tier!r} must have empty sceneId", field=f"{field}.usage[{idx}][1]")
        usage_key = (tier, scene_id)
        if usage_key in seen_usage:
            raise PackageError("shader_schema", f"duplicate compute usage entry {usage_key!r}", field=f"{field}.usage[{idx}]")
        seen_usage.add(usage_key)

    paired = spec.get("pairedGraphics")
    if paired is not None:
        if not isinstance(paired, list) or len(paired) != 2:
            raise PackageError("shader_schema", f"{field}.pairedGraphics must be null or [materialId, passId]", field=f"{field}.pairedGraphics")
        validate_utf8_name(paired[0], f"{field}.pairedGraphics[0]", error_code="shader_schema")
        validate_utf8_name(paired[1], f"{field}.pairedGraphics[1]", error_code="shader_schema")

    policy = spec.get("targetPolicy", "compute_capable_only")
    if policy not in VALID_TARGET_POLICIES:
        raise PackageError("shader_schema", f"invalid targetPolicy {policy!r}", field=f"{field}.targetPolicy")

    out = dict(spec)
    out.setdefault("targetPolicy", "compute_capable_only")
    return out


def validate_module_fragment(
    doc: Any,
    *,
    base_dir: Path,
    default_source: str = "project",
    allow_builtin_source: bool = False,
) -> FragmentInput:
    """Validate one module shader fragment document and resolve its sourceRoot strictly inside base_dir."""
    if not isinstance(doc, dict):
        raise PackageError("shader_schema", "shader module fragment must be a JSON object")
    unknown = set(doc.keys()) - _FRAGMENT_ALLOWED_KEYS
    if unknown:
        raise PackageError("shader_schema", f"fragment has unknown keys {sorted(unknown)}")
    missing = _FRAGMENT_REQUIRED_KEYS - set(doc.keys())
    if missing:
        raise PackageError("shader_schema", f"fragment missing required keys {sorted(missing)}")
    if doc["fragmentVersion"] != FRAGMENT_VERSION or type(doc["fragmentVersion"]) is not int:
        raise PackageError(
            "shader_schema",
            f"unsupported fragmentVersion {doc['fragmentVersion']!r} (expected {FRAGMENT_VERSION})",
            field="fragmentVersion",
        )
    module_id = validate_utf8_name(doc["moduleId"], "moduleId", error_code="shader_schema")
    if module_id in _RESERVED_MODULE_IDS:
        raise PackageError("shader_schema", f"fragment moduleId {module_id!r} is reserved", field="moduleId")
    source = doc.get("source", default_source)
    if source not in VALID_SOURCES:
        raise PackageError("shader_schema", f"invalid fragment source {source!r}", field="source")
    if source == "builtin" and not allow_builtin_source:
        raise PackageError("shader_schema", f"fragment {module_id!r} is not authorized to declare source='builtin'", field="source")

    raw_root = doc.get("sourceRoot", ".")
    if not isinstance(raw_root, str):
        raise PackageError("shader_artifact", "fragment sourceRoot must be a string", field="sourceRoot")
    if raw_root == ".":
        resolved_root = base_dir.resolve()
    else:
        validate_rel_path(raw_root, "sourceRoot", error_code="shader_artifact")
        resolved_root = (base_dir / raw_root).resolve()
        if not resolved_root.is_relative_to(base_dir.resolve()):
            raise PackageError("shader_artifact", f"fragment sourceRoot {raw_root!r} escapes fragment directory", field="sourceRoot")

    if not isinstance(doc["graphicsPasses"], list):
        raise PackageError("shader_schema", "fragment graphicsPasses must be an array", field="graphicsPasses")
    if not isinstance(doc["computePasses"], list):
        raise PackageError("shader_schema", "fragment computePasses must be an array", field="computePasses")

    gfx_passes = tuple(
        _validate_graphics_pass_fragment_entry(p, source=source, field=f"graphicsPasses[{i}]")
        for i, p in enumerate(doc["graphicsPasses"])
    )
    cmp_passes = tuple(
        _validate_compute_pass_fragment_entry(p, source=source, field=f"computePasses[{i}]")
        for i, p in enumerate(doc["computePasses"])
    )
    return FragmentInput(
        module_id=module_id,
        source=source,
        source_root=resolved_root,
        graphics_passes=gfx_passes,
        compute_passes=cmp_passes,
    )


def load_module_fragment(
    path: Path,
    *,
    default_source: str = "project",
    allow_builtin_source: bool = False,
) -> FragmentInput:
    """Load and strictly validate a module fragment JSON file from disk."""
    frag_path = Path(path).resolve()
    try:
        st = frag_path.stat()
        if not frag_path.is_file():
            raise PackageError("shader_artifact", f"shader module fragment {frag_path.name} is not a regular file", path=frag_path.name)
        if st.st_size > _MAX_FRAGMENT_FILE_BYTES:
            raise PackageError("shader_artifact", f"shader module fragment {frag_path.name} exceeds size limit", path=frag_path.name)
        raw = frag_path.read_bytes()
    except PackageError:
        raise
    except OSError as exc:
        raise PackageError("shader_artifact", f"cannot read shader module fragment {frag_path.name}: {exc}", path=frag_path.name) from exc
    doc = parse_strict_json(raw, require_canonical=False, error_code="shader_schema")
    return validate_module_fragment(
        doc,
        base_dir=frag_path.parent,
        default_source=default_source,
        allow_builtin_source=allow_builtin_source,
    )


@dataclass(frozen=True)
class MergedFragments:
    """Conflict-free merged graphics & compute pass plan across builtin, module fragments, and project."""
    graphics_items: tuple[tuple[str, str, Path, dict[str, Any]], ...]  # (module_id, source, src_root, pass_spec)
    compute_items: tuple[tuple[str, str, Path, dict[str, Any]], ...]   # (module_id, source, src_root, compute_spec)


def merge_shader_fragments(
    *,
    builtin_specs: list[dict[str, Any]],
    builtin_root: Path,
    fragments: list[FragmentInput] | tuple[FragmentInput, ...] = (),
    project_specs: list[dict[str, Any]] = (),
    project_root: Path | None = None,
) -> MergedFragments:
    """Merge builtin, module fragments, and project shaderPasses, rejecting any ID or shaderId conflict."""
    validate_pass_specs_list(list(builtin_specs), source="builtin")
    validate_pass_specs_list(list(project_specs), source="project")

    seen_modules: set[str] = set(_RESERVED_MODULE_IDS)
    seen_gfx_pairs: dict[tuple[str, str], str] = {}
    seen_cmp_pairs: dict[tuple[str, str], str] = {}
    # shaderId -> (stage, resolved_src_root, rel_path, source_entry)
    shader_id_owners: dict[str, tuple[str, Path, str, str]] = {}

    graphics_items: list[tuple[str, str, Path, dict[str, Any]]] = []
    compute_items: list[tuple[str, str, Path, dict[str, Any]]] = []

    def _register_shader_id(sid: str, stage: str, src_root: Path, rel_path: str, entry: str, owner_label: str) -> None:
        binding = (stage, src_root.resolve(), rel_path, entry)
        prev = shader_id_owners.get(sid)
        if prev is not None and prev != binding:
            raise PackageError(
                "shader_stage",
                f"shaderId {sid!r} conflict in {owner_label}: bound to ({stage}, {rel_path}:{entry}) "
                f"vs existing ({prev[0]}, {prev[2]}:{prev[3]})",
                key=sid,
            )
        shader_id_owners[sid] = binding

    def _add_graphics(module_id: str, source: str, src_root: Path, spec: dict[str, Any]) -> None:
        pair = (spec["materialId"], spec["passId"])
        if pair in seen_gfx_pairs:
            raise PackageError(
                "shader_schema",
                f"duplicate graphics (materialId, passId)={pair!r} between {seen_gfx_pairs[pair]!r} and {module_id!r}",
                field="graphicsPasses",
            )
        seen_gfx_pairs[pair] = module_id
        v_sid, v_path, v_entry = spec["vertex"]
        f_sid, f_path, f_entry = spec["fragment"]
        _register_shader_id(v_sid, "vertex", src_root, v_path, v_entry, module_id)
        _register_shader_id(f_sid, "fragment", src_root, f_path, f_entry, module_id)
        graphics_items.append((module_id, source, src_root.resolve(), spec))

    def _add_compute(module_id: str, source: str, src_root: Path, spec: dict[str, Any]) -> None:
        pair = (spec["materialId"], spec["passId"])
        if pair in seen_cmp_pairs:
            raise PackageError(
                "shader_schema",
                f"duplicate compute (materialId, passId)={pair!r} between {seen_cmp_pairs[pair]!r} and {module_id!r}",
                field="computePasses",
            )
        seen_cmp_pairs[pair] = module_id
        c_sid, c_path, c_entry = spec["compute"]
        _register_shader_id(c_sid, "compute", src_root, c_path, c_entry, module_id)
        compute_items.append((module_id, source, src_root.resolve(), spec))

    for spec in builtin_specs:
        _add_graphics("builtin", "builtin", builtin_root, spec)

    for frag in fragments:
        if not isinstance(frag, FragmentInput):
            raise PackageError("shader_schema", "fragments entries must be FragmentInput instances", field="fragments")
        validate_utf8_name(frag.module_id, "moduleId", error_code="shader_schema")
        if frag.source not in VALID_SOURCES:
            raise PackageError("shader_schema", f"invalid fragment source {frag.source!r}", field="source")
        if frag.module_id in seen_modules:
            raise PackageError("shader_schema", f"duplicate or reserved shader module fragment id {frag.module_id!r}", field="moduleId")
        seen_modules.add(frag.module_id)
        for idx, gspec in enumerate(frag.graphics_passes):
            valid_g = _validate_graphics_pass_fragment_entry(gspec, source=frag.source, field=f"{frag.module_id}.graphicsPasses[{idx}]")
            _add_graphics(frag.module_id, frag.source, frag.source_root, valid_g)
        for idx, cspec in enumerate(frag.compute_passes):
            valid_c = _validate_compute_pass_fragment_entry(cspec, source=frag.source, field=f"{frag.module_id}.computePasses[{idx}]")
            _add_compute(frag.module_id, frag.source, frag.source_root, valid_c)

    if project_specs:
        if project_root is None:
            raise PackageError("shader_artifact", "project_root is required when project_specs is non-empty")
        for pspec in project_specs:
            _add_graphics("project", "project", project_root, pspec)

    return MergedFragments(
        graphics_items=tuple(graphics_items),
        compute_items=tuple(compute_items),
    )


def _dedup_defines(pairs: list[list[str]]) -> list[list[str]]:
    dedup: dict[str, str] = {}
    for k, v in pairs:
        if k in dedup and dedup[k] != v:
            raise PackageError("shader_schema", f"conflicting duplicate define {k!r}")
        dedup[k] = v
    return [[k, dedup[k]] for k in sorted(dedup, key=_utf8_key)]


# Optional custom stage compiler signature for deterministic offline testing or precompiled backends:
# (src_root, shader_id, rel_src, src_entry, stage, defines, orientation, target, backend_type, bundle_path)
# -> (stage_record_v3, payload_bytes, legacy_product_or_None)
StageCompilerFn = Callable[
    [Path, str, str, str, str, list[list[str]], str, str, str, str],
    tuple[dict[str, Any], bytes, Any],
]


def compile_unified_v3_package(
    *,
    output_dir: Path | None,
    target: str,
    backend_type: str,
    build_id: str,
    builtin_specs: list[dict[str, Any]],
    builtin_root: Path,
    fragments: list[FragmentInput] | tuple[FragmentInput, ...] = (),
    project_specs: list[dict[str, Any]] = (),
    project_root: Path | None = None,
    compute_hooks: list[ComputeSectionHook] | tuple[ComputeSectionHook, ...] = (),
    tools=None,
    stage_compiler: StageCompilerFn | None = None,
    bundle_name: str = "shaders.nvsh",
    require_builtin: bool = True,
    metal_versions: tuple[int, int] | None = None,
) -> dict[str, Any]:
    """Compile builtin + module fragments + project shaderPasses into a single unified v3 container."""
    spec = resolve_target_spec(target, backend_type)
    _check_build_id(build_id)
    validate_rel_path(bundle_name, "bundleName", error_code="shader_artifact")
    if not bundle_name.endswith(".nvsh") or "/" in bundle_name:
        raise PackageError("shader_artifact", f"bundle_name must be a flat *.nvsh filename, got {bundle_name!r}")

    merged = merge_shader_fragments(
        builtin_specs=list(builtin_specs),
        builtin_root=builtin_root,
        fragments=fragments,
        project_specs=list(project_specs),
        project_root=project_root,
    )

    # Check compute target policy before invoking compilers
    active_compute_items = []
    for item in merged.compute_items:
        _mod, _src, _root, cspec = item
        policy = cspec.get("targetPolicy", "compute_capable_only")
        if not spec.supports_compute:
            if policy == "required":
                raise PackageError(
                    "shader_target",
                    f"compute pass ({cspec['materialId']}, {cspec['passId']}) has targetPolicy='required' "
                    f"but ({target}, {backend_type}) does not support compute",
                    target=target,
                    backend_type=backend_type,
                )
            continue
        active_compute_items.append(item)

    rel_bundle_path = f"shaders/{target}/{backend_type}/{bundle_name}"

    stages_by_key: dict[str, dict[str, Any]] = {}
    payloads_by_key: dict[str, bytes] = {}
    products_by_key: dict[str, Any] = {}
    programs_by_key: dict[str, dict[str, Any]] = {}
    pipelines_by_key: dict[str, dict[str, Any]] = {}
    graphics_pipes_by_pair: dict[tuple[str, str], list[str]] = {}
    uses: list[list] = []
    compute_pipelines_by_key: dict[str, dict[str, Any]] = {}
    compute_uses: list[list] = []

    if stage_compiler is None:
        from .compiler import Compiler, _link
        from .toolchain import Toolchain

        active_tools = tools or Toolchain()
        target_compiler = None
        if spec.payload_format == "Dxil":
            from .dxil import DxilCompiler
            target_compiler = DxilCompiler(active_tools)
        elif spec.nvsh_version == 2:
            from .metal import MetalCompiler
            target_compiler = MetalCompiler(active_tools)
            metal_versions = (target_compiler.min_ios, target_compiler.msl_version)

        compilers_by_root: dict[Path, Compiler] = {}
        frozen_by_root: dict[Path, dict[str, str]] = {}
        compiled_cache: dict[tuple[Path, Request], tuple[dict[str, Any], bytes, Any]] = {}

        with TemporaryDirectory(prefix="nova-v3-work-") as work_tmp:
            work_tmp_path = Path(work_tmp)
            link_tmp_path = work_tmp_path / "link"
            link_tmp_path.mkdir()

            def _get_compiler(src_root: Path) -> Compiler:
                resolved = src_root.resolve()
                if resolved not in compilers_by_root:
                    out_dir = work_tmp_path / f"cache_{len(compilers_by_root)}"
                    out_dir.mkdir()
                    compilers_by_root[resolved] = Compiler(out_dir, resolved, active_tools)
                return compilers_by_root[resolved]

            def _live_compile(
                src_root: Path,
                shader_id: str,
                rel_src: str,
                src_entry: str,
                stage: str,
                defines: list[list[str]],
                orientation: str,
                _t: str,
                _b: str,
                bpath: str,
            ) -> tuple[dict[str, Any], bytes, Any]:
                comp = _get_compiler(src_root)
                canon_defs = _dedup_defines(defines)
                surface = "fbo" if (stage == "vertex" and orientation == "OffscreenFbo") else "direct"
                profiles = ("spirv13", "glsl_es300") if (spec.is_essl and stage != "compute") else ("spirv13",)
                def_strs = tuple(f"{k}={v}" for k, v in canon_defs)
                req = Request(shader_id, rel_src, src_entry, stage, def_strs, profiles, surface)
                cache_key = (comp.root, req)
                if cache_key in compiled_cache:
                    return compiled_cache[cache_key]
                prod, = comp.build([req], replace=True)
                inputs = prod.reflection["request"]
                source_tuple, dep_tuples = _stage_sources(inputs, frozen_by_root.setdefault(comp.root, {}))
                frontend = inputs["frontend"]
                v3_req = {
                    "shaderId": shader_id,
                    "source": source_tuple,
                    "sourceEntry": src_entry,
                    "dependencies": dep_tuples,
                    "defines": canon_defs,
                    "tools": active_tools.v2_tools(frontend, include_es=(spec.is_essl and stage != "compute")),
                    "options": active_tools.v2_options(frontend, stage, orientation, is_essl=(spec.is_essl and stage != "compute")),
                }
                v3_refl_full = reflect_to_unified(prod.reflection, target=target, backend_type=backend_type)
                v3_refl = {
                    "layout": v3_refl_full["layout"],
                    "blocks": v3_refl_full["blocks"],
                    "pairs": v3_refl_full["pairs"],
                    "metalBindings": v3_refl_full["metalBindings"],
                }
                payload = prod.es if (spec.is_essl and stage != "compute") else prod.spirv
                entry_point = "main" if (spec.is_essl and stage != "compute") else src_entry
                if target_compiler is not None:
                    with TemporaryDirectory(dir=work_tmp_path) as scratch:
                        payload, entry_point, extra_tools, extra_options = target_compiler.compile_stage(
                            spirv=prod.spirv, stage=stage, source_entry=src_entry, reflection=v3_refl, directory=Path(scratch),
                        )
                    v3_req["tools"] = sorted(v3_req["tools"] + extra_tools)
                    v3_req["options"].extend(extra_options)
                    if metal_versions is not None:
                        codec = Path(__file__).with_name("metal_bundle.py").read_text(encoding="utf-8")
                        v3_req["tools"].append(["nova-metal-bundle", "2", digest(codec.encode())])
                        v3_req["tools"].sort()
                rec = build_stage_record_v3(
                    target=target,
                    backend_type=backend_type,
                    stage=stage,
                    entry_point=entry_point,
                    output_orientation=orientation,
                    bundle_path=bpath,
                    payload=payload,
                    request=v3_req,
                    reflection=v3_refl,
                )
                compiled_cache[cache_key] = (rec, payload, prod)
                return rec, payload, prod

            return _run_v3_assembly(
                output_dir=output_dir,
                target=target,
                backend_type=backend_type,
                build_id=build_id,
                rel_bundle_path=rel_bundle_path,
                bundle_name=bundle_name,
                spec=spec,
                merged_graphics=merged.graphics_items,
                active_compute=active_compute_items,
                stage_fn=_live_compile,
                link_fn=(lambda vs_p, fs_p: _link(active_tools, link_tmp_path, vs_p, fs_p)) if spec.is_essl else None,
                compute_hooks=compute_hooks,
                require_builtin=require_builtin,
                metal_versions=metal_versions,
            )

    return _run_v3_assembly(
        output_dir=output_dir,
        target=target,
        backend_type=backend_type,
        build_id=build_id,
        rel_bundle_path=rel_bundle_path,
        bundle_name=bundle_name,
        spec=spec,
        merged_graphics=merged.graphics_items,
        active_compute=active_compute_items,
        stage_fn=stage_compiler,
        link_fn=None,
        compute_hooks=compute_hooks,
        require_builtin=require_builtin,
        metal_versions=metal_versions,
    )


def _run_v3_assembly(
    *,
    output_dir: Path | None,
    target: str,
    backend_type: str,
    build_id: str,
    rel_bundle_path: str,
    bundle_name: str,
    spec,
    merged_graphics,
    active_compute,
    stage_fn: StageCompilerFn,
    link_fn,
    compute_hooks,
    require_builtin: bool,
    metal_versions: tuple[int, int] | None,
) -> dict[str, Any]:
    stages_by_key: dict[str, dict[str, Any]] = {}
    payloads_by_key: dict[str, bytes] = {}
    products_by_key: dict[str, Any] = {}
    programs_by_key: dict[str, dict[str, Any]] = {}
    pipelines_by_key: dict[str, dict[str, Any]] = {}
    graphics_pipes_by_pair: dict[tuple[str, str], list[str]] = {}
    uses: list[list] = []
    compute_pipelines_by_key: dict[str, dict[str, Any]] = {}
    compute_uses: list[list] = []
    verified_links: set[tuple[str, str]] = set()

    def _record_stage(rec: dict[str, Any], payload: bytes, prod: Any) -> dict[str, Any]:
        vk = rec["variantKey"]
        if vk in stages_by_key:
            if stages_by_key[vk] != rec or payloads_by_key[vk] != payload:
                raise PackageError("shader_stage", f"stage variantKey {vk!r} collision with differing payload/reflection", key=vk)
        else:
            stages_by_key[vk] = rec
            payloads_by_key[vk] = payload
            if prod is not None:
                products_by_key[vk] = prod
        return rec

    for _mod_id, source_kind, src_root, pspec in merged_graphics:
        v_sid, v_path, v_entry = pspec["vertex"]
        f_sid, f_path, f_entry = pspec["fragment"]
        base_defs = _dedup_defines([[k, v] for k, v in pspec["defines"]])
        pair_key = (pspec["materialId"], pspec["passId"])

        for k in pspec["slotCounts"]:
            fs_defs = list(base_defs)
            if k > 0:
                fs_defs.append(["NOVA_TEXTURE_SLOTS", str(k)])
            fs_defs = _dedup_defines(fs_defs)
            fs_rec, fs_pay, fs_prod = stage_fn(
                src_root, f_sid, f_path, f_entry, "fragment", fs_defs, "Direct", target, backend_type, rel_bundle_path,
            )
            fs_stage = _record_stage(fs_rec, fs_pay, fs_prod)
            for orient in pspec["orientations"]:
                vs_rec, vs_pay, vs_prod = stage_fn(
                    src_root, v_sid, v_path, v_entry, "vertex", base_defs, orient, target, backend_type, rel_bundle_path,
                )
                vs_stage = _record_stage(vs_rec, vs_pay, vs_prod)
                pair_id = (vs_stage["variantKey"], fs_stage["variantKey"])
                if pair_id not in verified_links:
                    if pair_id[0] in products_by_key and pair_id[1] in products_by_key:
                        validate_stage_varying_interface(
                            products_by_key[pair_id[0]].reflection,
                            products_by_key[pair_id[1]].reflection,
                        )
                        if link_fn is not None:
                            link_fn(products_by_key[pair_id[0]], products_by_key[pair_id[1]])
                    verified_links.add(pair_id)
                prog = build_program_record_v3(vs_stage, fs_stage, target=target, backend_type=backend_type)
                pk = prog["programKey"]
                if pk in programs_by_key and programs_by_key[pk] != prog:
                    raise PackageError("shader_program", f"programKey {pk!r} collision with differing record", key=pk)
                programs_by_key[pk] = prog
                pipe = build_pipeline_record_v3(prog, pspec["state"])
                pipe_k = pipe["pipelineKey"]
                if pipe_k in pipelines_by_key and pipelines_by_key[pipe_k] != pipe:
                    raise PackageError("shader_pipeline", f"pipelineKey {pipe_k!r} collision with differing record", key=pipe_k)
                pipelines_by_key[pipe_k] = pipe
                graphics_pipes_by_pair.setdefault(pair_key, []).append(pipe["pipelineKey"])
                for tier, scene_id in pspec["usage"]:
                    uses.append([source_kind, pspec["materialId"], pspec["passId"], scene_id, tier, k, pipe["pipelineKey"]])

    for _mod_id, source_kind, src_root, cspec in active_compute:
        c_sid, c_path, c_entry = cspec["compute"]
        base_defs = _dedup_defines([[k, v] for k, v in cspec["defines"]])
        cs_rec, cs_pay, cs_prod = stage_fn(
            src_root, c_sid, c_path, c_entry, "compute", base_defs, "Direct", target, backend_type, rel_bundle_path,
        )
        cs_stage = _record_stage(cs_rec, cs_pay, cs_prod)
        cpipe = build_compute_pipeline_record_v3(
            cs_stage,
            target=target,
            backend_type=backend_type,
            workgroup_size=cspec["workgroupSize"],
            shared_memory_bytes=cspec["sharedMemoryBytes"],
            required_capabilities=cspec["requiredCapabilities"],
        )
        cp_k = cpipe["computePipelineKey"]
        if cp_k in compute_pipelines_by_key and compute_pipelines_by_key[cp_k] != cpipe:
            raise PackageError("shader_pipeline", f"computePipelineKey {cp_k!r} collision with differing record", key=cp_k)
        compute_pipelines_by_key[cp_k] = cpipe

        paired_spec = cspec.get("pairedGraphics")
        paired_keys = [""]
        if paired_spec is not None:
            pkey_pair = (paired_spec[0], paired_spec[1])
            matches = sorted(set(graphics_pipes_by_pair.get(pkey_pair, ())), key=_utf8_key)
            if not matches:
                raise PackageError(
                    "shader_coverage",
                    f"compute pass ({cspec['materialId']}, {cspec['passId']}) pairs with unknown graphics pass {pkey_pair!r}",
                )
            paired_keys = matches
        for pgk in paired_keys:
            for tier, scene_id in cspec["usage"]:
                compute_uses.append([
                    source_kind,
                    cspec["materialId"],
                    cspec["passId"],
                    scene_id,
                    tier,
                    cspec["drawMode"],
                    pgk,
                    cpipe["computePipelineKey"],
                ])

    return emit_unified_v3_container(
        output_dir=output_dir,
        target=target,
        backend_type=backend_type,
        build_id=build_id,
        stages_by_key=stages_by_key,
        payloads_by_key=payloads_by_key,
        programs_by_key=programs_by_key,
        pipelines_by_key=pipelines_by_key,
        uses=uses,
        compute_pipelines_by_key=compute_pipelines_by_key,
        compute_uses=compute_uses,
        compute_hooks=compute_hooks,
        bundle_name=bundle_name,
        require_builtin=require_builtin,
        metal_versions=metal_versions,
    )
