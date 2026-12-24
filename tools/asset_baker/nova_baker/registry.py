"""Source-side GUID registry, diagnostics and dependency planning."""
from dataclasses import dataclass
import hashlib
import json
import math
import os
from pathlib import Path
import re
import tempfile

# Identical pixel encoding does not make publications interchangeable.
# The profile scopes each cache key. Equal payloads still share a content tree.
TARGETS = {profile: "RGBA8" for profile in (
    "web_webgl2", "android_gles3", "android_vulkan", "windows_d3d12", "ios_metal",
)}
KINDS = (
    "Texture", "Atlas", "Material", "Prefab", "Scene", "Font", "UIDocument", "UIStyle", "Script", "Blob",
    "SpriteMap", "PrefabTree", "Effect", "Mesh", "Spine",
)
# Per-publication safety ceilings. Keep v1 row and manifest limits in sync
# with engine/asset/cook/cooked_bundle.cpp.
MAX_ASSETS = 16_384
MAX_MANIFEST_BYTES = 32 * 1024 * 1024
MAX_FILE_BYTES = 128 * 1024 * 1024
MAX_SOURCE_BYTES = 1024 * 1024 * 1024
MAX_METADATA_BYTES = 32 * 1024 * 1024
MAX_DEPS = 4096


class CookError(ValueError):
    def __init__(self, code, **details):
        self.diagnostic = {"code": code, **details}
        super().__init__(json.dumps(self.diagnostic, ensure_ascii=False, sort_keys=True))


def _normalize_json(value):
    """Canonicalize -0.0 to +0.0 recursively while preserving bool/int distinction."""
    if isinstance(value, float):
        if not math.isfinite(value):
            raise ValueError(f"non-finite float: {value!r}")
        return 0.0 if value == 0.0 else value
    if isinstance(value, list):
        return [_normalize_json(item) for item in value]
    if isinstance(value, tuple):
        return tuple(_normalize_json(item) for item in value)
    if isinstance(value, dict):
        return {k: _normalize_json(v) for k, v in value.items()}
    return value


def _parse_json_float(raw: str) -> float:
    val = float(raw)
    if not math.isfinite(val):
        raise ValueError(f"non-finite float: {raw}")
    return 0.0 if val == 0.0 else val


def canonical(data):
    return json.dumps(_normalize_json(data), sort_keys=True, allow_nan=False, ensure_ascii=False,
                      separators=(",", ":")).encode("utf-8")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def document(data, path, *, array=False):
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise CookError("invalid_json", path=path, reason="expected bytes")
    if len(data) > MAX_FILE_BYTES:
        raise CookError("source_too_large", path=path, limit=MAX_FILE_BYTES)

    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise CookError("duplicate_key", path=path, key=key)
            result[key] = value
        return result
    try:
        obj = json.loads(bytes(data).decode("utf-8"), object_pairs_hook=unique,
                         parse_float=_parse_json_float)
        canonical(obj)  # Reject non-finite numbers and unpaired surrogates.
    except (ValueError, RecursionError) as exc:
        if isinstance(exc, CookError):
            raise
        raise CookError("invalid_json", path=path, reason=str(exc)) from exc
    if array:
        if not isinstance(obj, list):
            raise CookError("expected_array", path=path)
    elif not isinstance(obj, dict):
        raise CookError("expected_object", path=path)
    return obj


def guid(value):
    if not isinstance(value, str) or not re.fullmatch(r"(?:0x)?[0-9a-fA-F]{1,16}", value) or not int(value, 16):
        raise CookError("invalid_guid", value=value)
    return f"{int(value, 16):016x}"


def atomic_write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(delete=False, dir=path.parent) as temp:
        name = Path(temp.name)
        try:
            temp.write(data)
            temp.flush()
            os.fsync(temp.fileno())
        except BaseException:
            temp.close()
            name.unlink(missing_ok=True)
            raise
    try:
        os.replace(name, path)
    finally:
        name.unlink(missing_ok=True)


def _validate_root(root) -> Path:
    if isinstance(root, Path):
        raw = str(root)
    elif isinstance(root, str):
        raw = root
    else:
        raise CookError("invalid_path", path=str(root))
    if not raw or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in raw):
        raise CookError("invalid_path", path=raw)
    try:
        raw.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise CookError("invalid_path", path=repr(raw)) from exc
    return Path(raw)


def _validate_rel_path(relative) -> str:
    if isinstance(relative, Path):
        rel = relative.as_posix()
    elif isinstance(relative, str):
        rel = relative
    else:
        raise CookError("invalid_path", path=str(relative))
    if (not rel or "\\" in rel or ":" in rel or rel.startswith("/") or rel.endswith("/")
            or "//" in rel or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in rel)):
        raise CookError("invalid_path", path=repr(rel))
    try:
        rel.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise CookError("invalid_path", path=repr(rel)) from exc
    parts = rel.split("/")
    if any(p in ("", ".", "..") for p in parts) or parts[-1].lower().endswith(".meta"):
        raise CookError("invalid_path", path=rel)
    return rel


def _file(root, relative):
    root_path = _validate_root(root)
    rel = _validate_rel_path(relative)
    root_resolved = root_path.resolve()
    cur = root_resolved
    for part in rel.split("/"):
        cur = cur / part
        if cur.is_symlink():
            raise CookError("invalid_path", path=rel)
    path = cur.resolve()
    if (not path.is_relative_to(root_resolved) or path == root_resolved
            or path.name.lower().endswith(".meta")):
        raise CookError("invalid_path", path=rel)
    return path


def _sidecar(path):
    return path.with_name(path.name + ".meta")


def _validate_meta_doc(spec, path_name):
    identity = guid(spec.get("guid"))
    kind = spec.get("type")
    deps = spec.get("dependencies", [])
    params = spec.get("import", {})
    if (not isinstance(kind, str) or kind not in KINDS
            or not isinstance(deps, list) or not isinstance(params, dict)
            or set(spec) - {"guid", "type", "dependencies", "import"} or len(deps) > MAX_DEPS):
        raise CookError("invalid_meta", path=path_name)
    deps = tuple(sorted(guid(d) for d in deps))
    if len(deps) != len(set(deps)):
        raise CookError("duplicate_dependency", path=path_name)
    return identity, kind, deps, params


def _registered_ids(root):
    existing = {}
    names = {}
    remaining_meta = MAX_METADATA_BYTES
    for other in _sidecars(root):
        other_name = other.relative_to(root).as_posix()[:-5]
        if other.is_symlink():
            raise CookError("invalid_meta", path=other_name)
        raw = _read_bounded(other, remaining_meta, MAX_METADATA_BYTES, "metadata_budget", other_name + ".meta")
        remaining_meta -= len(raw)
        spec = document(raw, str(other))
        other_id, _, _, _ = _validate_meta_doc(spec, other_name)
        if other_name.casefold() in names:
            raise CookError("duplicate_path", paths=[names[other_name.casefold()], other_name])
        names[other_name.casefold()] = other_name
        if other_id in existing:
            raise CookError("duplicate_guid", guid=other_id, paths=[existing[other_id], other_name])
        existing[other_id] = other_name
    return existing


def _reserve_id(existing, initial, kind, asset_id):
    if asset_id is not None:
        identity = guid(asset_id)
        if identity in existing:
            raise CookError("duplicate_guid", guid=identity, paths=sorted([existing[identity], initial]))
    else:
        # Reserving a moved asset's old path must not recycle its original identity.
        nonce = 0
        while True:
            identity = digest(canonical([kind, initial, nonce]))[:16]
            if int(identity, 16) and identity not in existing:
                break
            nonce += 1
    existing[identity] = initial
    return identity


def _publish_sidecars(root, writes):
    """Stage everything first. Publish with create-only links, never replace a peer's file."""
    if not writes:
        return
    with tempfile.TemporaryDirectory(prefix=".register-", dir=root) as temp:
        staged = []
        for index, (meta, payload) in enumerate(writes):
            path = Path(temp) / str(index)
            atomic_write(path, payload)
            staged.append((path, meta, payload))
        created = []
        try:
            for path, meta, payload in staged:
                os.link(path, meta)
                created.append((path, meta, payload))
        except BaseException as error:
            for path, meta, payload in reversed(created):
                try:
                    # A later writer may have replaced or edited the file.
                    if os.path.samestat(path.stat(), meta.lstat()) and meta.read_bytes() == payload:
                        meta.unlink()
                except FileNotFoundError:
                    pass
                except OSError as cleanup_error:
                    error.add_note(f"could not remove {meta}: {cleanup_error}")
            raise


def register_batch(root, specs, *, resolve_paths=True):
    """Reserve identities once, resolve forward references, then write new sidecars."""
    if not isinstance(specs, list) or not 0 < len(specs) <= MAX_ASSETS:
        raise CookError("invalid_batch", limit=MAX_ASSETS)
    root = _validate_root(root).resolve()
    existing = _registered_ids(root)
    known = {name: identity for identity, name in existing.items()}
    existing_cf = {name.casefold(): name for name in existing.values()}
    ids, pending, seen, seen_cf = {}, [], set(), set()
    for index, spec in enumerate(specs):
        if (not isinstance(spec, dict) or set(spec) - {"path", "kind", "guid", "dependencies", "params"}
                or not isinstance(spec.get("path"), str)):
            raise CookError("invalid_registration", index=index)
        relative, kind, asset_id = spec["path"], spec.get("kind"), spec.get("guid")
        path = _file(root, relative)
        if not isinstance(kind, str) or kind not in KINDS or not path.is_file():
            raise CookError("invalid_source", path=relative, type=kind)
        rel_posix = path.relative_to(root).as_posix()
        rel_cf = rel_posix.casefold()
        if path in seen or rel_cf in seen_cf:
            raise CookError("duplicate_path", path=relative)
        seen.add(path)
        seen_cf.add(rel_cf)
        meta = _sidecar(path)
        if meta.is_symlink():
            raise CookError("invalid_meta", path=relative)
        if meta.exists():
            if not meta.is_file():
                raise CookError("invalid_meta", path=relative)
            raw = _read_bounded(meta, MAX_METADATA_BYTES, MAX_METADATA_BYTES, "metadata_budget", relative + ".meta")
            saved = document(raw, str(meta))
            identity, saved_kind, _, _ = _validate_meta_doc(saved, relative)
            if saved_kind != kind or (asset_id is not None and identity != guid(asset_id)):
                raise CookError("already_registered", path=relative)
        else:
            if rel_cf in existing_cf:
                raise CookError("duplicate_path", paths=[existing_cf[rel_cf], rel_posix])
            if len(existing) >= MAX_ASSETS:
                raise CookError("asset_limit", limit=MAX_ASSETS)
            identity = _reserve_id(existing, rel_posix, kind, asset_id)
            existing_cf[rel_cf] = rel_posix
            pending.append((meta, identity, spec))
        ids[relative] = identity
        known[rel_posix] = identity
        known[relative] = identity
    writes = []
    for meta, identity, spec in pending:
        params, deps = spec.get("params"), spec.get("dependencies", [])
        if params is not None and not isinstance(params, dict):
            raise CookError("invalid_params", path=spec["path"])
        if not isinstance(deps, list) or len(deps) > MAX_DEPS or any(not isinstance(dep, str) for dep in deps):
            raise CookError("invalid_dependencies", path=spec["path"])
        resolved = sorted(guid(known.get(dep, dep) if resolve_paths else dep) for dep in deps)
        if len(resolved) != len(set(resolved)):
            raise CookError("duplicate_dependency", path=spec["path"])
        try:
            payload = canonical({"guid": identity, "type": spec["kind"],
                                 "dependencies": resolved, "import": params or {}}) + b"\n"
        except (ValueError, TypeError) as exc:
            raise CookError("invalid_params", path=spec["path"]) from exc
        if len(payload) > MAX_METADATA_BYTES:
            raise CookError("metadata_budget", path=spec["path"] + ".meta", limit=MAX_METADATA_BYTES)
        writes.append((meta, payload))
    _publish_sidecars(root, writes)
    return ids


def register(root, relative, kind, *, asset_id=None, dependencies=(), params=None):
    """Allocate once. An existing sidecar remains the source of truth."""
    rel = _validate_rel_path(relative)
    if isinstance(dependencies, (str, bytes)):
        raise CookError("invalid_dependencies", path=rel)
    spec = {"path": rel, "kind": kind, "guid": asset_id,
            "dependencies": list(dependencies), "params": params}
    return register_batch(root, [spec], resolve_paths=False)[rel]


def move(root, old, new):
    root_path = _validate_root(root).resolve()
    source, dest = _file(root_path, old), _file(root_path, new)
    src_meta, dst_meta = _sidecar(source), _sidecar(dest)
    if (source.is_symlink() or src_meta.is_symlink() or not source.is_file() or not src_meta.is_file()
            or dest.exists() or dst_meta.exists() or dst_meta.is_symlink()):
        raise CookError("invalid_move", source=str(old), destination=str(new))
    if dest.parent.is_dir():
        dest_cf = dest.name.casefold()
        for sibling in dest.parent.iterdir():
            if sibling.name.casefold() == dest_cf and sibling != source:
                raise CookError("invalid_move", source=str(old), destination=str(new))
    raw = _read_bounded(src_meta, MAX_METADATA_BYTES, MAX_METADATA_BYTES, "metadata_budget", str(old) + ".meta")
    identity, _, _, _ = _validate_meta_doc(document(raw, str(old)), str(old))
    dest.parent.mkdir(parents=True, exist_ok=True)
    source.rename(dest)
    try:
        src_meta.rename(dst_meta)
    except OSError:
        dest.rename(source)
        raise
    return identity


@dataclass(frozen=True)
class Asset:
    id: str
    name: str
    kind: str
    data: bytes
    deps: tuple[str, ...]
    params: dict


def _sidecars(root):
    paths = []
    for path in root.rglob("*.meta"):
        if not path.is_symlink() and not path.is_file():
            raise CookError("invalid_meta", path=path.relative_to(root).as_posix())
        if len(paths) >= MAX_ASSETS:
            raise CookError("asset_limit", limit=MAX_ASSETS)
        paths.append(path)
    return sorted(paths)


def _read_bounded(path, remaining, limit, code, name):
    with path.open("rb") as stream:
        size = os.fstat(stream.fileno()).st_size
        if size > remaining:
            raise CookError(code, path=name, limit=limit)
        if size > MAX_FILE_BYTES:
            raise CookError("source_too_large", path=name)
        data = stream.read(size + 1)
        if len(data) != size:
            raise CookError("source_changed", path=name)
        return data


def scan(root):
    root = _validate_root(root).resolve()
    assets = {}
    names = {}
    remaining_sources, remaining_meta = MAX_SOURCE_BYTES, MAX_METADATA_BYTES
    for meta in _sidecars(root):
        name = meta.relative_to(root).as_posix()[:-5]
        source = _file(root, name)
        if meta.is_symlink() or not source.is_file() or source.relative_to(root).as_posix() != name:
            raise CookError("missing_source", path=name)
        if name.casefold() in names:
            raise CookError("duplicate_path", paths=[names[name.casefold()], name])
        names[name.casefold()] = name
        raw = _read_bounded(meta, remaining_meta, MAX_METADATA_BYTES, "metadata_budget", name + ".meta")
        remaining_meta -= len(raw)
        spec = document(raw, name + ".meta")
        identity, kind, deps, params = _validate_meta_doc(spec, name)
        if identity in assets:
            raise CookError("duplicate_guid", guid=identity, paths=[assets[identity].name, name])
        data = _read_bounded(source, remaining_sources, MAX_SOURCE_BYTES, "source_budget", name)
        remaining_sources -= len(data)
        assets[identity] = Asset(identity, name, kind, data, deps, params)
    if not assets:
        raise CookError("empty_registry", root=str(root))
    return assets


def plan(assets):
    """Postorder, stable across directory enumerations. Validate before cache lookup."""
    if not isinstance(assets, dict):
        raise CookError("invalid_assets")
    order, stack, done, active = [], [], set(), {}
    for root in sorted(assets):
        if root in done:
            continue
        stack.append((root, iter(assets[root].deps)))
        active[root] = 0
        while stack:
            key, children = stack[-1]
            child = next(children, None)
            if child is None:
                stack.pop()
                del active[key]
                order.append(key)
                done.add(key)
                continue
            if child in done:
                continue
            if child in active:
                cycle = [k for k, _ in stack[active[child]:]] + [child]
                paths = [assets[k].name for k in cycle]
                raise CookError("dependency_cycle", cycle=paths, chain=" -> ".join(paths), guids=cycle)
            if child not in assets:
                chain_guids = [k for k, _ in stack] + [child]
                chain_names = [assets[k].name for k in chain_guids[:-1]] + [child]
                raise CookError("missing_dependency", parent=assets[key].name, guid=child,
                                guids=chain_guids, chain=" -> ".join(chain_names))
            active[child] = len(stack)
            stack.append((child, iter(assets[child].deps)))
    return order
