"""BUD-01: sum per-file Brotli byte counts for a single release profile."""

from common import count, flag, label, rows


def analyze(data: dict) -> dict:
    required = data.get("required_wasm")
    if not isinstance(required, list) or not required:
        raise ValueError("required_wasm must be a nonempty list")
    expected = {label(name) for name in required}
    if len(expected) != len(required):
        raise ValueError("duplicate required WASM file")

    seen = set()
    wasm = set()
    wasm_bytes = first_bytes = total_bytes = 0
    for item in rows(data.get("files")):
        name = label(item.get("name"))
        if name in seen:
            raise ValueError(f"duplicate file: {name}")
        seen.add(name)
        size = count(item.get("br_bytes"))
        if size == 0:
            raise ValueError(f"empty Brotli measurement: {name}")
        total_bytes += size
        if flag(item.get("first_screen")):
            first_bytes += size
        if name.lower().endswith(".wasm"):
            wasm.add(name)
            wasm_bytes += size

    if wasm != expected:
        raise ValueError("required_wasm does not match the packaged WASM files")
    return {
        "wasm_bytes": wasm_bytes,
        "first_bytes": first_bytes,
        "total_bytes": total_bytes,
        "passed": wasm_bytes <= 1_200_000,
    }
