"""Source-side GUID registry, diagnostics and dependency planning."""
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import tempfile

TARGETS = {"web_webgl2": "RGBA8"}
KINDS = ("Texture", "Atlas", "Material", "Prefab", "Scene")
# Per-publication safety ceilings. Keep v1 row and manifest limits in sync
# with engine/asset/cook/cooked_bundle.cpp.
MAX_ASSETS = 16_384
MAX_MANIFEST_BYTES = 32 * 1024 * 1024
MAX_FILE_BYTES = 128 * 1024 * 1024
MAX_SOURCE_BYTES = 1024 * 1024 * 1024
MAX_METADATA_BYTES = 32 * 1024 * 1024
MAX_DEPS = 64


class CookError(ValueError):
    def __init__(self, code, **details):
        self.diagnostic = {"code": code, **details}
        super().__init__(json.dumps(self.diagnostic, ensure_ascii=False, sort_keys=True))


def canonical(data):
    return json.dumps(data, sort_keys=True, allow_nan=False, ensure_ascii=False,
                      separators=(",", ":")).encode("utf-8")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def document(data, path):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise CookError("duplicate_key", path=path, key=key)
            result[key] = value
        return result
    try:
        obj = json.loads(data.decode("utf-8"), object_pairs_hook=unique)
        canonical(obj)  # Reject non-finite numbers and unpaired surrogates.
    except (ValueError, RecursionError) as exc:
        if isinstance(exc, CookError):
            raise
        raise CookError("invalid_json", path=path, reason=str(exc)) from exc
    if not isinstance(obj, dict):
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


def _file(root, relative):
    path = (root / relative).resolve()
    if not path.is_relative_to(root.resolve()) or path == root.resolve() or path.name.endswith(".meta"):
        raise CookError("invalid_path", path=str(relative))
    return path


def _sidecar(path):
    return path.with_name(path.name + ".meta")


def register(root, relative, kind, *, asset_id=None, dependencies=(), params=None):
    """Allocate once. An existing sidecar remains the source of truth."""
    path = _file(root, relative)
    if kind not in KINDS or not path.is_file():
        raise CookError("invalid_source", path=str(relative), type=kind)
    meta = _sidecar(path)
    if meta.exists():
        saved = document(meta.read_bytes(), str(meta))
        if saved.get("type") != kind or (asset_id and guid(saved.get("guid")) != guid(asset_id)):
            raise CookError("already_registered", path=str(relative))
        return guid(saved.get("guid"))
    initial = path.relative_to(root.resolve()).as_posix()
    existing = {}
    for other in sorted(root.rglob("*.meta")):
        other_id = guid(document(other.read_bytes(), str(other)).get("guid"))
        other_name = other.relative_to(root).as_posix()[:-5]
        if other_id in existing:
            raise CookError("duplicate_guid", guid=other_id, paths=[existing[other_id], other_name])
        existing[other_id] = other_name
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
    atomic_write(meta, canonical({"guid": identity, "type": kind,
                                  "dependencies": sorted(guid(d) for d in dependencies),
                                  "import": params or {}}) + b"\n")
    return identity


def move(root, old, new):
    source, dest = _file(root, old), _file(root, new)
    if not source.is_file() or not _sidecar(source).is_file() or dest.exists() or _sidecar(dest).exists():
        raise CookError("invalid_move", source=str(old), destination=str(new))
    identity = guid(document(_sidecar(source).read_bytes(), str(old)).get("guid"))
    dest.parent.mkdir(parents=True, exist_ok=True)
    source.rename(dest)
    try:
        _sidecar(source).rename(_sidecar(dest))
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
    root = root.resolve()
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
        identity = guid(spec.get("guid"))
        if identity in assets:
            raise CookError("duplicate_guid", guid=identity, paths=[assets[identity].name, name])
        deps, params = spec.get("dependencies", []), spec.get("import", {})
        if (spec.get("type") not in KINDS or not isinstance(deps, list) or not isinstance(params, dict)
                or set(spec) - {"guid", "type", "dependencies", "import"} or len(deps) > MAX_DEPS):
            raise CookError("invalid_meta", path=name)
        deps = tuple(sorted(guid(d) for d in deps))
        if len(deps) != len(set(deps)):
            raise CookError("duplicate_dependency", path=name)
        data = _read_bounded(source, remaining_sources, MAX_SOURCE_BYTES, "source_budget", name)
        remaining_sources -= len(data)
        assets[identity] = Asset(identity, name, spec["type"], data, deps, params)
    if not assets:
        raise CookError("empty_registry", root=str(root))
    return assets


def plan(assets):
    """Postorder, stable across directory enumerations. Validate before cache lookup."""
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
