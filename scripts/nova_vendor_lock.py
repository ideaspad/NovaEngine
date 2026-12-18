"""Strict daScript artifact lock shared by final review and its Web consumers."""
import hashlib
import json
import os
from pathlib import Path
import re


WASM_KEYS = {
    "libnova_das_nano.a": "libNanoWasmSha256",
    "libnova_das_full.a": "libFullWasmSha256",
    "libnova_das_uriparser.a": "libUriparserWasmSha256",
    "libnova_das_isolated_oz.a": "libIsolatedOzWasmSha256",
}
HOST_KEY = "daslangHostSha256"
KEYS = {HOST_KEY, *WASM_KEYS.values()}


def _unique_object(pairs):
    values = {}
    for name, value in pairs:
        if name in values:
            raise ValueError(f"duplicate vendor lock key: {name}")
        values[name] = value
    return values


def load_vendor_lock(path: Path) -> dict[str, str]:
    try:
        pins = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_object)
    except (OSError, ValueError) as exc:
        raise ValueError(f"invalid vendor lock {path}: {exc}") from exc
    if not isinstance(pins, dict) or pins.keys() != KEYS:
        raise ValueError(f"vendor lock {path} must contain exactly the five keys {sorted(KEYS)}")
    for key, value in pins.items():
        if not isinstance(value, str) or not re.fullmatch(r"[a-fA-F0-9]{64}", value):
            raise ValueError(f"invalid SHA-256 for {key} in vendor lock {path}")
    return {key: value.lower() for key, value in pins.items()}


def verify_vendor_lock(path: Path, das_cache: Path, restore_cache: Path) -> dict[str, str]:
    pins = load_vendor_lock(path)
    paths = {HOST_KEY: das_cache / "native/nova_daslang_host.exe"}
    for name, key in WASM_KEYS.items():
        base = das_cache / "wasm" if name == "libnova_das_nano.a" else restore_cache
        paths[key] = base / name
    for key, artifact in paths.items():
        try:
            with artifact.open("rb") as stream:
                actual = hashlib.file_digest(stream, "sha256").hexdigest()
        except OSError as exc:
            raise ValueError(f"missing or unreadable {artifact}: {exc}") from exc
        if actual != pins[key]:
            raise ValueError(f"{artifact}: SHA-256 mismatch for {key} in {path}: expected {pins[key]}, got {actual}")
    return pins


def configured_vendor_lock(das_cache: Path) -> dict[str, str] | None:
    """Check the entire batch before a consumer checks its own local copies."""
    if "NOVA_VENDOR_LOCK" not in os.environ:
        return None
    restore = os.environ.get("NOVA_RESTORE_CACHE_DIR")
    default = das_cache / "restore" if (das_cache / "restore").is_dir() else das_cache / "wasm"
    try:
        return verify_vendor_lock(Path(os.environ["NOVA_VENDOR_LOCK"]), das_cache,
                                  Path(restore) if restore else default)
    except ValueError as exc:
        raise RuntimeError(f"NOVA_VENDOR_LOCK: {exc}") from exc
