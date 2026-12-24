"""Compile the verified Runtime2D bootstrap into a platform-specific static package."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re

from .action_map import project_input_code
from .atlas_tiles import parse_atlas_tiles
from .path_safety import safe_join, validate_identifier
from .prewarm import validate_pso_prewarm_v2
from .web_runtime import generate_runtime2d_nano_aot_cpp
from .locale_graph import locale_assets, validate_locale_graph


_BACKENDS = {("android", "GLES3"): "WebGL2", ("android", "Vulkan"): "Vulkan",
             ("windows", "D3D12"): "D3D12", ("ios", "Metal"): "Metal"}


def _digest(data):
    return hashlib.sha256(data).hexdigest()


def _stable_namespace(source, program):
    """The pinned Nano generator numbers one private namespace per host run."""
    names = re.findall(rb"(?m)^namespace (_anon_[0-9]+) \{$", source)
    if len(names) != 1:
        raise ValueError("Unexpected Standalone private namespace layout")
    old = names[0]
    uses = (b"namespace " + old + b" {", b"} // namespace " + old, b"using namespace " + old + b";")
    lines = source.splitlines()
    if source.count(old) != 3 or any(lines.count(line) != 1 for line in uses):
        raise ValueError("Unrecognized Standalone namespace use")
    new = b"nova_aot_" + program.encode("ascii")
    if new in source:
        raise ValueError("Standalone namespace collision")
    return source.replace(old, new)


def _render(path, variables):
    return re.sub(r"\{\{([A-Z0-9_]+)\}\}", lambda m: variables[m[1]], path.read_text("utf-8"))


def _read_checked(root, rel, digest, size=None):
    path = safe_join(root, rel, label="native package input")
    length = path.stat().st_size
    if not 0 < length <= 64 * 1024 * 1024 or (size is not None and length != size):
        raise ValueError(f"Invalid native asset size: {rel}")
    data = path.read_bytes()
    if len(data) != length or _digest(data) != digest:
        raise ValueError(f"Native asset changed: {rel}")
    return data


def _shader_inputs(package, variables, **options):
    target, backend = variables["TARGET"], variables["GPU_BACKEND"]
    if (target, backend) not in _BACKENDS:
        raise ValueError("Invalid native target/backend")
    rel = f"shaders/{target}/{backend}/pso_prewarm.json"
    if variables["PREWARM_V2_PATH"] != rel:
        raise ValueError("Native manifest target mismatch")
    raw = _read_checked(package, rel, variables["PREWARM_V2_SHA256"])
    if target != "ios":
        options = {}
    elif not options.get("expected_min_ios") or not options.get("expected_msl"):
        raise ValueError("Metal requires pinned deployment and MSL versions")
    stages = json.loads(raw)["stages"]
    paths = {stage["bundlePath"] for stage in stages}
    if len(stages) < 4 or len(paths) != 1:
        raise ValueError("Runtime2D requires at least the four builtin stages in one verified NVSH bundle")
    path = safe_join(package, paths.pop(), label="builtin NVSH")
    if not 88 <= path.stat().st_size <= 64 * 1024 * 1024:
        raise ValueError("Invalid native NVSH size")
    nvsh = path.read_bytes()
    validate_pso_prewarm_v2(raw, package_root=package, expected_target=target, expected_backend=backend,
                            expected_build_id=variables["BUILD_ID"], manifest_rel_path=rel, **options)
    if path.read_bytes() != nvsh:
        raise ValueError("Native NVSH changed during validation")
    # Check the exact bytes being embedded, including the internal digest.
    if len(nvsh) < 88 or len(nvsh) > 64 * 1024 * 1024 or nvsh[:4] != b"NVSH" or (
            hashlib.sha256(nvsh[:56] + bytes(32) + nvsh[88:]).digest() != nvsh[56:88]):
        raise ValueError("Invalid native NVSH digest")
    return raw, nvsh


def _content(package, assets, meta, manifest, bundle, *, presentation=None):
    declarations, prepare, ready, locales, ui_files = [], [], [], [], []
    symbols = {}

    def embed(data):
        if not data:
            raise ValueError("Empty native input")
        digest = _digest(data)
        if digest not in symbols:
            name = f"blob{len(symbols)}"
            symbols[digest] = name
            rows = (",".join(map(str, data[i:i+64])) for i in range(0, len(data), 64))
            declarations.append(f"alignas(8) constexpr uint8_t {name}[] = {{\n" + ",\n".join(rows) + "\n};")
        return symbols[digest]

    def view(data):
        name = embed(data)
        return f"Span<const uint8_t>({name}, sizeof({name}))"

    def text(value):
        if not value or "\0" in value:
            raise ValueError("Invalid native project string")
        return f"Text({embed(value.encode('utf-8'))})"

    def read(key):
        entry = assets[key]
        return _read_checked(package, entry["path"], entry["sha256"], entry["sizeBytes"])

    def check(call):
        ready.append(f"if (!Check({call})) {{ return false; }}")

    level = meta["initialLevelId"]
    if type(level) is not int or not 1 <= level <= 1_000_000:
        raise ValueError("Native level ID invalid")
    prepare.extend([f"config.shaderManifestV2 = {view(manifest)};", f"config.builtinNvsh = {view(bundle)};",
                    f"config.initialLevelId = {level}u;", f"config.initialSceneName = {text(meta['initialSceneName'])};"])
    for key, member in (("uiRml", "rmlOverrideUtf8"), ("uiRcss", "rcssOverrideUtf8"),
                        ("localeZhHans", "zhHansCsvOverride"), ("localeEnUs", "enUsCsvOverride"),
                        ("localeZhHant", "zhHantCsvOverride")):
        if key in assets or key in ("uiRml", "uiRcss"):
            prepare.append(f"config.{member} = Text({embed(read(key))});")
    if "spritePng" in assets:
        prepare.append(f"config.externalSpritePngBytes = {view(read('spritePng'))};")
    input_code = project_input_code(package, assets, meta, "config")
    if input_code:
        prepare.append(input_code)
    edges = meta.get("localeFallbacks", [])
    validate_locale_graph((tag for _, tag in locale_assets(assets)), meta["initialLocale"], edges)
    for key in sorted(assets):
        kind, _, path = key.partition(":")
        if kind in ("rml", "rcss"):
            # Match the script window's fixed UTF-8 path and the runtime memory file contract.
            if (not path.endswith("." + kind) or len(path.encode("utf-8")) >= 128
                    or any(ord(c) < 32 or c in "\\:" for c in path)
                    or any(part in ("", ".", "..") for part in path.split("/"))):
                raise ValueError("Invalid native UI path")
            ui_files.append(f"{{{text(path)}, {text(read(key).decode('utf-8'))}}}")
        elif kind == "locale":
            locales.append(f"{{{text(path)}, Text({embed(read(key))})}}")
    # Initial script reset can push a window and load its stylesheet synchronously.
    if ui_files:
        declarations.append("const InitialProjectUiFile projectUiFiles[] = {\n    "
                            + ",\n    ".join(ui_files) + "\n};")
        prepare.append(f"config.initialProjectUiFiles = {{projectUiFiles, {len(ui_files)}u}};")
    else:
        prepare.append("config.initialProjectUiFiles = {};")
    # Runtime2D freezes the fallback graph inside Initialize. New nodes cannot
    # be registered from Ready, even if the active locale is a built-in one.
    if locales:
        declarations.append("const InitialLocaleCsv localeTables[] = {" + ", ".join(locales) + "};")
        prepare.append(f"config.initialLocaleTables = {{localeTables, {len(locales)}u}};")
    else:
        prepare.append("config.initialLocaleTables = {};")
    if edges:
        rows = [f"{{{text(edge['from'])}, {text(edge['to'])}}}" for edge in edges]
        declarations.append("const ProjectLocaleFallback localeFallbacks[] = {" + ", ".join(rows) + "};")
        prepare.append(f"config.localeFallbacks = {{localeFallbacks, {len(rows)}u}};")
    else:
        prepare.append("config.localeFallbacks = {};")
    prepare.append(f"config.initialLocale = {text(meta['initialLocale'])};")
    if "atlasManifestJson" in meta:
        atlas = json.loads(read("json:" + meta["atlasManifestJson"]))
        seen = set()
        initial = []
        if (not isinstance(atlas, dict) or type(atlas.get("schemaVersion")) is not int
                or atlas["schemaVersion"] != 1 or not isinstance(atlas.get("textures"), list)
                or not 1 <= len(atlas["textures"]) <= 64):
            raise ValueError("Invalid native atlas")
        for tex in atlas["textures"]:
            if not isinstance(tex, dict) or not isinstance(tex.get("path"), str):
                raise ValueError("Invalid native atlas texture")
            uid, w, h = tex.get("textureAssetId"), tex.get("width"), tex.get("height")
            premul = tex.get("premultiplied", False)
            if (type(uid) is not int or not 0 < uid < 2**53 or uid in seen or type(premul) is not bool or
                    any(type(v) is not int or not 0 < v <= 4096 for v in (w, h))):
                raise ValueError("Invalid native atlas texture")
            seen.add(uid)
            png = read("png:" + tex["path"])
            if (len(png) > 32 * 1024 * 1024 or not png.startswith(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR")
                    or png[16:24] != w.to_bytes(4, "big") + h.to_bytes(4, "big")):
                raise ValueError("Invalid atlas PNG or changed dimensions")
            tiles = parse_atlas_tiles(tex)
            tail = ""
            if tiles:
                name = f"projectAtlasTiles{uid}"
                rows = ["{" + ", ".join(f"{v}u" for v in tile) + "}" for tile in tiles]
                declarations.append(f"const ProjectAtlasTile {name}[] = {{\n    " + ",\n    ".join(rows) + "\n};")
                tail = f", Span<const ProjectAtlasTile>({name}, {len(tiles)}u)"
            initial.append(f"{{{uid}ULL, {w}u, {h}u, {str(premul).lower()}, {view(png)}, {text(tex['path'])}{tail}}}")
        # Initialize resolves sprite references during script reset, before Ready.
        # Borrow the embedded PNG blobs without retaining a second decoded copy.
        declarations.append("const InitialProjectTexturePng projectTextures[] = {\n    "
                            + ",\n    ".join(initial) + "\n};")
        prepare.append(f"config.initialProjectTextures = {{projectTextures, {len(initial)}u}};")
    else:
        prepare.append("config.initialProjectTextures = {};")
    if "vfxJson" in assets:
        check(f"app.LoadVfxEmitterJson(Text({embed(read('vfxJson'))}))")
    # Windows mounts from the external manifest in windows_manifest_wiring.cpp.
    # Embedded mobile packages must mount the same verified data in Ready().
    v = presentation or {}
    require_vendor = v.get("PRESENTATION_SPINE_REQUIRED") == "1" or v.get("PRESENTATION_SPINE_OFFICIAL") == "1"
    if require_vendor and (v.get("PRESENTATION_ACTIVE") != "1" or v.get("PRESENTATION_SPINE_ENABLED") != "1"
                           or not v.get("PRESENTATION_CATALOG_PATH") or v.get("PRESENTATION_EXPLICIT_EMPTY") != "0"):
        raise ValueError("Official Spine requires an enabled nonempty presentation catalog")
    if v.get("TARGET") in ("android", "ios") and v.get("PRESENTATION_ACTIVE") == "1":
        mode = v["PRESENTATION_EFFECT_MODE"]
        if mode not in ("Auto", "CpuOnly", "ForceGpu"):
            raise ValueError("Invalid native presentation effect mode")
        has_catalog = bool(v["PRESENTATION_CATALOG_PATH"])
        empty = v["PRESENTATION_EXPLICIT_EMPTY"] == "1"
        compute = v["PRESENTATION_COMPUTE_ENABLED"] == "1"
        if compute and v["GPU_BACKEND"] not in ("Vulkan", "Metal"):
            raise ValueError("Unsupported native Compute backend")
        if empty and not has_catalog:
            raise ValueError("Explicit-empty presentation requires an NPAC catalog")
        ready.extend([
            "PresentationAutoMountRequest request{};",
            f"request.mountCatalog = {str(has_catalog).lower()};",
            f"request.explicitEmptyCatalog = {str(empty).lower()};",
            f"request.enableSpine = {str(v['PRESENTATION_SPINE_ENABLED'] == '1').lower()};",
            f"request.requireOfficialSpineVendor = {str(require_vendor).lower()};",
            f"request.enableCompute = {str(compute).lower()};",
            f"request.defaultEffectMode = PresentationEffectMode::{mode};",
            f"request.expectedApiSchemaSha256Hex = {text(v['API_SCHEMA_SHA256'])};",
            f"request.expectedShaderPackageSha256Hex = {text(_digest(manifest))};",
        ])
        if has_catalog:
            catalog = _read_checked(package, v["PRESENTATION_CATALOG_PATH"], v["PRESENTATION_CATALOG_SHA256"])
            ready.append(f"request.catalogBytes = {view(catalog)};")
            if empty:
                path = safe_join(package, v["PRESENTATION_PAYLOAD_PATH"], label="empty native payload")
                if path.stat().st_size or v["PRESENTATION_PAYLOAD_SHA256"] != _digest(b""):
                    raise ValueError("Explicit-empty presentation has nonempty payload")
            else:
                payload = _read_checked(package, v["PRESENTATION_PAYLOAD_PATH"], v["PRESENTATION_PAYLOAD_SHA256"])
                ready.append(f"request.payloadBytes = {view(payload)};")
        if v["PRESENTATION_PROJECT_MATERIALS"] == "1":
            ready.extend([f"request.shaderManifestV2Bytes = {view(manifest)};",
                          f"request.singleShaderBundleBytes = {view(bundle)};"])
        check("app.AutoMountPresentationPackage(request)")
    return {"STATIC_CONTENT": "\n".join(declarations), "PREPARE_CONTENT": "\n    ".join(prepare),
            "REGISTER_CONTENT": "\n    ".join(ready)}


def generate_native_package(stage_parent, package, script_bytes, dep_paths, templates_root, env, run, logs,
                            template_vars, runtime2d_assets, runtime2d_meta, *,
                            expected_min_ios=None, expected_msl=None):
    """Generate private build inputs only. No compiler or source is copied to the game directory."""
    v = dict(template_vars)
    validate_identifier(v["GAME_ID"], label="gameId")
    validate_identifier(v["BUILD_ID"], label="buildId")
    if (not script_bytes or _digest(script_bytes) != v["AOT_PROGRAM_HASH"] or
            not re.fullmatch(r"[A-Za-z0-9._:/-]+", v["AOT_PROGRAM_ID"]) or
            not re.fullmatch(r"[0-9a-f]{64}", v["API_SCHEMA_SHA256"]) or
            runtime2d_meta.get("simulationMode") != "script-driven" or "script" in runtime2d_assets):
        raise ValueError("Runtime2D requires a matching static script and API schema")
    manifest, bundle = _shader_inputs(package, v, expected_min_ios=expected_min_ios, expected_msl=expected_msl)
    v["DEVICE_BACKEND"] = _BACKENDS[v["TARGET"], v["GPU_BACKEND"]]
    v.update(_content(package, runtime2d_assets, runtime2d_meta, manifest, bundle, presentation=v))
    private = Path(stage_parent) / "native-aot"
    private.mkdir()
    info = generate_runtime2d_nano_aot_cpp(private, script_bytes, dep_paths, templates_root, env, run, logs)
    out = info["genDir"]
    # Path-bearing vendor backups belong to the private compiler staging area.
    # Only the selected portable C++ API participates in the signed build inputs.
    for suffix in ("h", "cpp"):
        backup = out / ("nova_project_rules.das." + suffix + ".original")
        backup.rename(private / backup.name)
    source = out / "nova_project_rules.das.cpp"
    stable = _stable_namespace(source.read_bytes(), v["AOT_PROGRAM_HASH"])
    source.write_bytes(stable)
    info.update(generatedCppBytes=len(stable), generatedCppSha256=_digest(stable))
    for name in ("runtime2d_nano_aot_host.hpp", "runtime2d_nano_aot_host.cpp", "native_package.cpp"):
        src = templates_root / ("native" if name == "native_package.cpp" else "web") / (name + ".tmpl")
        rendered_text = _render(src, v)
        if name == "native_package.cpp" and runtime2d_meta.get("actionMapJson"):
            if "RuntimeInputMappingPolicy::ExplicitRequired" not in rendered_text:
                raise ValueError("Rendered native_package.cpp silently dropped compiled project input map")
        (out / name).write_bytes(rendered_text.encode("utf-8"))
    record = {"target": v["TARGET"], "backend": v["GPU_BACKEND"], "buildId": v["BUILD_ID"],
              "prewarm": _digest(manifest), "nvsh": _digest(bundle), "program": _digest(script_bytes),
              "files": {p.name: _digest(p.read_bytes()) for p in sorted(out.iterdir()) if p.is_file()}}
    if runtime2d_meta.get("actionMapJson"):
        record["actionMapSha256"] = runtime2d_meta["actionMapSha256"]
        if runtime2d_meta.get("actionMapCompiledSha256"):
            record["actionMapCompiledSha256"] = runtime2d_meta["actionMapCompiledSha256"]
        if runtime2d_meta.get("inputConfig") is not None:
            record["inputConfig"] = runtime2d_meta["inputConfig"]
    (out / "native_package.json").write_text(json.dumps(record, sort_keys=True, separators=(",", ":")), "utf-8")
    return info
