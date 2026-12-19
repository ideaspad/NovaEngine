"""Content-addressed cook and publication. A single manifest is the commit point."""
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import tempfile

from .atlas import atlas, texture
from .prefab import prefab
from .presentation_cook import PresentationCookReport, cook_presentation
from .registry import (MAX_FILE_BYTES, MAX_MANIFEST_BYTES, TARGETS, CookError, atomic_write,
                       canonical, digest, document, plan, scan)

# Revalidate PNG chunks on the first cook after upgrading. Old cache entries
# predate palette/transparency validation and must not bypass it.
VERSION = "nova-baker-2"
MAX_ARTIFACT_BYTES = 1024 * 1024 * 1024


@dataclass(frozen=True)
class Report:
    manifest: dict
    rebuilt: tuple[str, ...]
    hits: tuple[str, ...]


FONT_SIGNATURES = (b"\x00\x01\x00\x00", b"OTTO", b"ttcf", b"true", b"wOFF", b"wOF2")
KIND_FORMATS = {
    "Material": "JSON",
    "Prefab": "NPF1",
    "Scene": "JSON",
    "Font": "FONT",
    "UIDocument": "RML",
    "UIStyle": "RCSS",
    "Script": "DAS",
    "Blob": "RAW",
}


def _utf8_text(asset, code):
    raw = asset.data
    if raw.startswith(b"\xef\xbb\xbf"):
        raw = raw[3:]
    if not raw or b"\x00" in raw:
        raise CookError(code, path=asset.name)
    try:
        raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CookError(code, path=asset.name, reason=str(exc)) from exc
    return raw


def _build(asset, assets, outputs, check_size):
    if asset.kind == "Texture":
        return texture(asset)
    if asset.kind == "Atlas":
        return atlas(asset, assets, outputs, check_size)
    if asset.kind == "Prefab":
        return prefab(asset, assets, outputs)
    if asset.kind == "Font":
        if len(asset.data) < 4 or asset.data[:4] not in FONT_SIGNATURES:
            raise CookError("invalid_font", path=asset.name)
        return asset.data
    if asset.kind == "UIDocument":
        return _utf8_text(asset, "invalid_ui_document")
    if asset.kind == "UIStyle":
        return _utf8_text(asset, "invalid_ui_style")
    if asset.kind == "Script":
        return _utf8_text(asset, "invalid_script")
    if asset.kind == "Blob":
        if not asset.data:
            raise CookError("empty_blob", path=asset.name)
        return asset.data
    return canonical(document(asset.data, asset.name))


def tree_hash(directory):
    """SHA-256 over ordered relative names, lengths and bytes, excluding timestamps."""
    h = hashlib.sha256()
    for path in sorted(directory.rglob("*")):
        if path.is_file():
            h.update(path.relative_to(directory).as_posix().encode("utf-8") + b"\0")
            h.update(path.stat().st_size.to_bytes(8, "little"))
            with path.open("rb") as stream:
                while block := stream.read(65536):
                    h.update(block)
    return h.hexdigest()


def cook(source, output, cache, profile, *, version=VERSION, fail_last=False, clean=False):
    source, output, cache = (Path(p).resolve() for p in (source, output, cache))
    if profile not in TARGETS or not version:
        raise CookError("bad_target", profile=profile)
    if any(a.is_relative_to(b) or b.is_relative_to(a)
           for a, b in ((source, output), (source, cache), (cache, output))):
        raise CookError("overlapping_directories")
    assets = scan(source)
    order = plan(assets)
    output.mkdir(parents=True, exist_ok=True)
    keys, outputs = {}, {}
    remaining = MAX_ARTIFACT_BYTES
    # Retain decoded data only until the last dependent has consumed it.
    uses = {}
    for asset in assets.values():
        for dependency in asset.deps:
            uses[dependency] = uses.get(dependency, 0) + 1
    hits, rebuilt, rows = [], [], []
    with tempfile.TemporaryDirectory(prefix=".staging-", dir=output) as temp:
        staging = Path(temp) / "artifacts"
        staging.mkdir()
        for identity in order:
            asset = assets[identity]

            def check_size(size):
                if not 0 < size <= MAX_FILE_BYTES:
                    raise CookError("artifact_size", guid=identity, limit=MAX_FILE_BYTES)
                if size > remaining:
                    raise CookError("artifact_budget", guid=identity, limit=MAX_ARTIFACT_BYTES)

            key = digest(canonical({"tool": version, "profile": profile, "guid": identity, "type": asset.kind,
                                    "import": asset.params, "source": digest(asset.data),
                                    "dependencies": [[d, keys[d]] for d in asset.deps]}))
            keys[identity] = key
            path = cache / (key + ".cache")
            cached = b""
            if not clean and path.is_file():
                with path.open("rb") as stream:
                    size = os.fstat(stream.fileno()).st_size
                    if size <= MAX_FILE_BYTES + 32:
                        cached = stream.read(size + 1)
            hit = len(cached) > 32 and hashlib.sha256(key.encode() + cached[32:]).digest() == cached[:32]
            if hit:
                data = cached[32:]
                hits.append(identity)
            else:
                data = _build(asset, assets, outputs, check_size)
                rebuilt.append(identity)
            check_size(len(data))
            remaining -= len(data)
            if not hit:
                atomic_write(path, hashlib.sha256(key.encode() + data).digest() + data)
            if identity in uses:
                outputs[identity] = data
            for dependency in asset.deps:
                uses[dependency] -= 1
                if not uses[dependency]:
                    del outputs[dependency]
            (staging / (identity + ".bin")).write_bytes(data)
            fmt = TARGETS[profile] if asset.kind in ("Texture", "Atlas") else KIND_FORMATS[asset.kind]
            rows.append({"dependencies": list(asset.deps), "format": fmt, "guid": identity, "key": key,
                         "sha256": digest(data), "size": len(data), "type": asset.kind})
            if fail_last and identity == order[-1]:
                raise CookError("interrupted_before_commit", guid=identity, path=asset.name)

        tree = tree_hash(staging)
        manifest = {"assets": rows, "profile": profile, "schema": 1, "tree": tree}
        encoded = canonical(manifest) + b"\n"
        if len(encoded) > MAX_MANIFEST_BYTES:
            raise CookError("manifest_budget", limit=MAX_MANIFEST_BYTES)
        final = output / "versions" / tree
        final.parent.mkdir(exist_ok=True)
        if final.exists():
            if tree_hash(final) != tree:
                raise CookError("corrupt_version", tree=tree)
        else:
            os.replace(staging, final)
        atomic_write(output / "cooked_manifest.json", encoded)
    return Report(manifest, tuple(rebuilt), tuple(hits))
