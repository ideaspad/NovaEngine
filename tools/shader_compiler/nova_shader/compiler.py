"""Content-addressed modules. The single atomic index replacement is the publication point."""
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
from tempfile import TemporaryDirectory

from .cross import Cross, export_es
from .reflection import reflect
from .request import ROOT, ShaderError, canonical, digest, normalize, parse_strict_json, relative, Request, validate_rel_path
from .toolchain import Toolchain

SCHEMA = 1
INDEX = "variant_index.json"
MAX_INDEX_BYTES = 16 * 1024 * 1024
ARTIFACTS = {"spirvSha256": "module.spv", "glslEs300Sha256": "module.es", "reflectionSha256": "reflection.json"}
POLICY = dict(schema=SCHEMA, layout="nova-interleaved-location-v1", descriptorLimits=[4, 16],
              slang=["spirv_1_3", "column-major", "-fvk-use-entrypoint-name", "O1"], glsl=["450", "vulkan1.1"],
              es=["300", "highp", "clipspace", "combined-v1"])


@dataclass(frozen=True)
class Product:
    record: dict
    reflection: dict
    spirv: bytes
    es: bytes | None
    cache_hit: bool


def _validate_cache_key(value, error_code="index"):
    if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{64}", value):
        raise ShaderError(error_code, "malformed cacheKey in variant record")
    return value


def _read_index(output):
    path = output / INDEX
    if path.is_symlink():
        raise ShaderError("index", f"{INDEX} must not be a symlink")
    if not path.exists():
        return {"schema": SCHEMA, "variants": {}}
    if not path.is_file():
        raise ShaderError("index", f"{INDEX} is not a regular file")
    try:
        if path.stat().st_size > MAX_INDEX_BYTES:
            raise ShaderError("index", f"{INDEX} exceeds {MAX_INDEX_BYTES} byte limit")
        index = parse_strict_json(path.read_bytes(), require_canonical=False, error_code="index")
        if (not isinstance(index, dict) or type(index.get("schema")) is not int
                or index["schema"] != SCHEMA or not isinstance(index.get("variants"), dict)):
            raise ValueError("unknown variant index schema")
        for variants in index["variants"].values():
            if not isinstance(variants, dict) or not all(isinstance(r, dict) for r in variants.values()):
                raise ValueError("invalid variant table")
        return index
    except ShaderError:
        raise
    except (OSError, KeyError, ValueError, TypeError) as exc:
        raise ShaderError("index", f"invalid {INDEX}: {exc}") from exc


def _variant_identities(manifest):
    """Published module IDs. The options-only variantKey remains the incremental build slot."""
    spec = manifest["request"]
    ids = {}
    for backend in ("Vulkan", "WebGL2"):
        if backend == "WebGL2" and "glsl_es300" not in spec["profiles"]:
            continue
        fields = (spec, manifest["policy"], manifest["toolchain"], backend,
                  manifest["layoutSha256"], manifest.get("backendBindingRemap") if backend == "WebGL2" else None)
        encoded = bytearray(b"Nova.ShaderVariant.v1\0")
        for field in fields:
            data = canonical(field)
            encoded.extend(len(data).to_bytes(8, "little"))
            encoded.extend(data)
        ids[backend] = digest(encoded)
    return ids


def _reverse_dependencies(index):
    reverse = {}
    for shader_id, variants in sorted(index.items()):
        for slot, record in sorted(variants.items()):
            deps = record.get("depDigests") if isinstance(record, dict) else None
            if not isinstance(deps, dict) or not all(isinstance(k, str) for k in deps):
                raise ShaderError("index", "malformed depDigests in variant index")
            for name in deps:
                reverse.setdefault(name, []).append([shader_id, slot])
    return reverse


def _key(record):
    return digest(canonical({k: v for k, v in record.items() if k != "cacheKey"}))


def _load(folder, record, shader_id, variant, expected=None, root=None):
    if not isinstance(record, dict):
        raise ShaderError("index", "malformed variant record")
    _validate_cache_key(record.get("cacheKey"), "index")
    if expected is not None and record.get("reflectionSha256") != expected:
        raise ShaderError("stale", "expected reflection digest differs from indexed digest")
    if record["cacheKey"] != _key(record) or (record.get("shaderId"), record.get("variantKey")) != (shader_id, variant):
        raise ShaderError("stale", "index identity or digest mismatch")
    if "glslEs300Sha256" not in record:
        raise ShaderError("stale", "missing glslEs300Sha256 field in variant record")
    if folder.parent.is_symlink() or folder.is_symlink() or not folder.is_dir():
        raise ShaderError("stale", "artifact object directory missing or symlinked")
    blobs = {}
    for kind, name in ARTIFACTS.items():
        if kind == "glslEs300Sha256" and record.get(kind) is None:
            continue
        artifact_path = folder / name
        if artifact_path.is_symlink() or not artifact_path.is_file():
            raise ShaderError("stale", f"missing or symlinked artifact {name}")
        blob = artifact_path.read_bytes()
        if digest(blob) != record.get(kind):
            raise ShaderError("stale", f"{kind} mismatch for {name}")
        blobs[name] = blob
    if not isinstance(record.get("depDigests"), dict):
        raise ShaderError("stale", "malformed depDigests in variant record")
    manifest = parse_strict_json(blobs["reflection.json"], require_canonical=False, error_code="stale")
    try:
        identities = _variant_identities(manifest) if isinstance(manifest, dict) else None
    except (KeyError, TypeError) as exc:
        raise ShaderError("stale", f"malformed reflection metadata: {exc}") from exc
    if (not isinstance(manifest, dict) or type(manifest.get("schema")) is not int
            or manifest.get("schema") != SCHEMA
            or manifest.get("inputDigest") != record.get("inputDigest")
            or manifest.get("layoutSha256") != record.get("layoutSha256")
            or not isinstance(manifest.get("request"), dict)
            or manifest["request"].get("depDigests") != record["depDigests"]
            or identities != record.get("variantIdentities")):
        raise ShaderError("stale", "reflection does not describe this variant")
    profiles = manifest["request"].get("profiles")
    if not isinstance(profiles, list):
        raise ShaderError("stale", "malformed profiles in reflection")
    if ("glsl_es300" in profiles) != (record.get("glslEs300Sha256") is not None):
        raise ShaderError("stale", "ES artifact presence disagrees with reflection profiles")
    if root is not None:
        root = Path(root).resolve()
        for name, sha in record["depDigests"].items():
            validate_rel_path(name, "depDigests", error_code="stale")
            dep = root / relative(root, name)
            if dep.is_symlink() or not dep.is_file() or not dep.resolve().is_relative_to(root):
                raise ShaderError("stale", "dependency missing or symlinked", name)
            if digest(dep.read_bytes()) != sha:
                raise ShaderError("stale", "dependency digest changed", name)
    return Product(record, manifest, blobs["module.spv"], blobs.get("module.es"), True)


def load_variant(output, shader_id, variant, *, expected_reflection=None, root=None):
    """Verify stored content before use. Pass root to also verify live dependency files."""
    output = Path(output)
    try:
        record = _read_index(output)["variants"][shader_id][variant]
        cache_key = _validate_cache_key(record.get("cacheKey"), "index")
        return _load(output / "objects" / cache_key, record, shader_id, variant, expected_reflection, root)
    except ShaderError:
        raise
    except (KeyError, TypeError, OSError, json.JSONDecodeError) as exc:
        raise ShaderError("index", f"unavailable or malformed variant {shader_id}/{variant}") from exc


def bind_variant(output, shader_id, variant, reflection_sha256, *, root=None):
    if not reflection_sha256:
        raise ShaderError("stale", "binding requires the expected reflection digest")
    return load_variant(output, shader_id, variant, expected_reflection=reflection_sha256, root=root)


def _compile(request, tools, folder, input_digest):
    work = folder / "source"
    work.mkdir()
    binary, raw = tools.compile(request, work)
    with Cross(tools.dll, binary, request) as cross:
        manifest = reflect(request, raw, cross)
        manifest.update(request=request.spec, inputDigest=input_digest, toolchain=tools.identity, policy=POLICY)
        if request.stage in ("vertex", "fragment"):
            manifest["combinedSamplerPairs"] = cross.combined_pairs(cross.compiler())
        es = export_es(tools, cross, manifest, work) if "glsl_es300" in request.spec["profiles"] else None
    reflection = canonical(manifest)
    record = dict(shaderId=request.shader_id, variantKey=request.variant, inputDigest=input_digest,
                  variantIdentities=_variant_identities(manifest),
                  depDigests=request.spec["depDigests"], layoutSha256=manifest["layoutSha256"],
                  spirvSha256=digest(binary), glslEs300Sha256=digest(es) if es else None,
                  reflectionSha256=digest(reflection))
    record["cacheKey"] = _key(record)
    obj = folder / "object"
    obj.mkdir()
    for key, data in (("module.spv", binary), ("reflection.json", reflection), ("module.es", es)):
        if data is not None:
            (obj / key).write_bytes(data)
    return Product(record, manifest, binary, es, False)


def pipeline_layout(*products):
    """Merge compatible declarations, union stage bits, reject conflicting stages/slots."""
    slots = {}
    for product in products:
        for group in product.reflection["groups"]:
            for entry in group["entries"]:
                slot = (group["group"], entry["binding"])
                binding = {k: v for k, v in entry.items() if k not in ("visibility", "name", "flattenedSlot")}
                previous, mask = slots.get(slot, (binding, 0))
                if previous != binding or mask & entry["visibility"]:
                    raise ShaderError("collision", "set=%d binding=%d pipeline conflict" % slot)
                slots[slot] = binding, mask | entry["visibility"]
    return [dict(group=slot[0], visibility=mask, **description)
            for slot, (description, mask) in sorted(slots.items())]


def pipeline_remap(*products):
    """Allocate program-wide ESSL slots, including resources shared by stages."""
    pipeline_layout(*products)
    blocks, pairs = {}, {}
    for product in products:
        if product.es is None:
            raise ShaderError("webgl2", "cannot remap a SPIR-V-only module")
        remap = product.reflection["backendBindingRemap"]
        for item in remap["uniformBlocks"]:
            blocks[item["group"], item["binding"]] = item
        for item in remap["combinedSamplers"]:
            pairs[tuple(item["image"]), tuple(item["sampler"])] = item
    return dict(uniformBlocks=[dict(blocks[key], uniformBlock=i) for i, key in enumerate(sorted(blocks))],
                combinedSamplers=[dict(pairs[key], textureUnit=i) for i, key in enumerate(sorted(pairs))])


def _link(tools, temp, vert, frag):
    layout = pipeline_layout(vert, frag)
    if vert.es is None or frag.es is None:
        return
    (temp / "pipeline.vert").write_bytes(vert.es)
    (temp / "pipeline.frag").write_bytes(frag.es)
    source = frag.reflection["request"]["source"]
    active = tools.run("glslangValidator", ["-l", "-q", "pipeline.vert", "pipeline.frag"], temp, source)
    remap = pipeline_remap(vert, frag)
    for pair in remap["combinedSamplers"]:
        if not re.search(rf"^{pair['uniform']}:", active, re.M):
            raise ShaderError("link", f"inactive sampler {pair['uniform']}", source)
    sizes = {(item["group"], item["binding"]): item.get("blockSize") for item in layout}
    for item in remap["uniformBlocks"]:
        size = sizes[item["group"], item["binding"]]
        if not re.search(rf"^{item['block']}: .*\bsize {size},", active, re.M):
            raise ShaderError("link", f"active block size mismatch {item['block']}", source)


def _pair_key(spec):
    return canonical([spec["shaderId"], spec["frontend"], spec["defines"], spec["profiles"], spec["surface"]])


class Compiler:
    """One writer per output package. Readers always resolve the last complete index."""
    def __init__(self, output, root=ROOT, tools=None):
        raw_out = Path(output)
        if raw_out.is_symlink():
            raise ShaderError("output", "output directory must not be a symlink")
        self.output = raw_out.resolve()
        self.root = Path(root).resolve()
        if self.output.is_relative_to(ROOT):
            raise ShaderError("output", "build outside the repository")
        self.tools = tools or Toolchain()

    def rebuild_changed(self, paths):
        """Recompile only slots reached from changed files, including transitive includes."""
        index = _read_index(self.output)
        reverse = index.get("reverseDependencies")
        if reverse != _reverse_dependencies(index["variants"]):
            raise ShaderError("index", "invalid reverse dependencies, run a full build")
        affected = {tuple(pair) for path in paths for pair in reverse.get(relative(self.root, path), ())}
        requests = []
        for shader_id, slot in sorted(affected):
            record = index["variants"][shader_id][slot]
            cache_key = _validate_cache_key(record.get("cacheKey"), "index")
            product = _load(self.output / "objects" / cache_key, record, shader_id, slot)
            spec = product.reflection["request"]
            requests.append(Request(shader_id, spec["source"], spec["entry"], spec["stage"],
                                    tuple(f"{k}={v}" for k, v in spec["defines"].items()),
                                    tuple(spec["profiles"]), spec["surface"]))
        return self.build(requests) if requests else []

    def build(self, requests, *, replace=False):
        normalized = [normalize(req, self.root) for req in requests]
        if not normalized:
            raise ShaderError("request", "empty build")
        objects = self.output / "objects"
        if objects.is_symlink() or (objects.exists() and not objects.is_dir()):
            raise ShaderError("output", "objects cache path must be a regular directory")
        objects.mkdir(parents=True, exist_ok=True)
        old = _read_index(self.output)["variants"]
        index = {} if replace else {key: dict(value) for key, value in old.items()}
        results, staged, pairs = {}, [], {}
        with TemporaryDirectory(prefix=".stage-", dir=self.output) as temp:
            temp = Path(temp)
            for i, req in enumerate(normalized):
                identity = (req.shader_id, req.variant)
                if identity in results:
                    raise ShaderError("duplicate", f"duplicate variant {identity}", req.source)
                input_digest = digest(canonical([req.spec, POLICY, self.tools.identity]))
                record = old.get(req.shader_id, {}).get(req.variant)
                if record and record.get("inputDigest") == input_digest:
                    cache_key = _validate_cache_key(record.get("cacheKey"), "index")
                    product = _load(objects / cache_key, record, *identity)
                else:
                    folder = temp / str(i)
                    folder.mkdir()
                    product = _compile(req, self.tools, folder, input_digest)
                    staged.append((folder / "object", product.record))
                results[identity] = product
                index.setdefault(req.shader_id, {})[req.variant] = product.record
                if req.stage != "compute":
                    pairs.setdefault(_pair_key(req.spec), {}).setdefault(req.stage, []).append(product)
            # A single-stage incremental update must also agree with its retained peer.
            if not replace:
                for shader_id in {item.shader_id for item in normalized}:
                    for variant in old.get(shader_id, {}):
                        if (shader_id, variant) not in results:
                            peer = old[shader_id][variant]
                            cache_key = _validate_cache_key(peer.get("cacheKey"), "index")
                            retained = _load(objects / cache_key, peer, shader_id, variant)
                            spec = retained.reflection["request"]
                            key = _pair_key(spec)
                            if key in pairs:
                                pairs[key].setdefault(spec["stage"], []).append(retained)
            for pair in pairs.values():
                for vert in pair.get("vertex", []):
                    for frag in pair.get("fragment", []):
                        if not (vert.cache_hit and frag.cache_hit):
                            _link(self.tools, temp, vert, frag)
            for folder, record in staged:
                dest = objects / record["cacheKey"]
                if dest.is_symlink():
                    raise ShaderError("stale", "cache object path is a symlink")
                if dest.exists():
                    _load(dest, record, record["shaderId"], record["variantKey"])
                else:
                    folder.rename(dest)
            draft = temp / INDEX
            draft.write_bytes(canonical({"schema": SCHEMA, "variants": index,
                                         "reverseDependencies": _reverse_dependencies(index)}))
            os.replace(draft, self.output / INDEX)
        return list(results.values())
