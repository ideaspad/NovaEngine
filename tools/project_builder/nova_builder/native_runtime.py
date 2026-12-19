"""Compile the verified Runtime2D bootstrap into a platform-specific static package."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re

from .path_safety import safe_join, validate_identifier
from .prewarm import validate_pso_prewarm_v2
from .web_runtime import generate_runtime2d_nano_aot_cpp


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


def _content(package, assets, meta, manifest, bundle):
    declarations, prepare, ready, locales = [], [], [], []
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
    for key in sorted(assets):
        kind, _, path = key.partition(":")
        if kind in ("rml", "rcss"):
            check(f"app.RegisterProjectUiFile({text(path)}, Text({embed(read(key))}))")
        elif kind == "locale":
            locales.append(f"{{{text(path)}, Text({embed(read(key))})}}")
    # Runtime2D freezes the fallback graph inside Initialize. New nodes cannot
    # be registered from Ready, even if the active locale is a built-in one.
    if locales:
        declarations.append("const InitialLocaleCsv localeTables[] = {" + ", ".join(locales) + "};")
        prepare.append(f"config.initialLocaleTables = {{localeTables, {len(locales)}u}};")
    prepare.append(f"config.initialLocale = {text(meta['initialLocale'])};")
    if "atlasManifestJson" in meta:
        atlas = json.loads(read("json:" + meta["atlasManifestJson"]))
        seen = set()
        if atlas.get("schemaVersion") != 1 or not 1 <= len(atlas["textures"]) <= 64:
            raise ValueError("Invalid native atlas")
        for tex in atlas["textures"]:
            uid, w, h = tex["textureAssetId"], tex["width"], tex["height"]
            premul = tex.get("premultiplied", False)
            if (type(uid) is not int or not 0 < uid < 2**53 or uid in seen or type(premul) is not bool or
                    any(type(v) is not int or not 0 < v <= 4096 for v in (w, h))):
                raise ValueError("Invalid native atlas texture")
            seen.add(uid)
            png = read("png:" + tex["path"])
            if len(png) > 32 * 1024 * 1024 or png[16:24] != w.to_bytes(4, "big") + h.to_bytes(4, "big"):
                raise ValueError("Atlas PNG dimensions changed")
            check(f"RegisterImage(app, {uid}ULL, {w}u, {h}u, {str(premul).lower()}, {view(png)})")
    if "vfxJson" in assets:
        check(f"app.LoadVfxEmitterJson(Text({embed(read('vfxJson'))}))")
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
    v.update(_content(package, runtime2d_assets, runtime2d_meta, manifest, bundle))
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
        (out / name).write_bytes(_render(src, v).encode("utf-8"))
    record = {"target": v["TARGET"], "backend": v["GPU_BACKEND"], "buildId": v["BUILD_ID"],
              "prewarm": _digest(manifest), "nvsh": _digest(bundle), "program": _digest(script_bytes),
              "files": {p.name: _digest(p.read_bytes()) for p in sorted(out.iterdir()) if p.is_file()}}
    (out / "native_package.json").write_text(json.dumps(record, sort_keys=True, separators=(",", ":")), "utf-8")
    return info
