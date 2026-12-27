"""Check that a .NET 10 browser-wasm release has dispatch for every generated SDK calli shape."""
import hashlib
import json
from pathlib import Path
import re
import sys


def code(name):
    if name.endswith("*"):
        return "I"
    try:
        return {"void": "V", "u32": "I", "u64": "L", "f32": "F"}[name]
    except KeyError as error:
        raise ValueError("unsupported wasm32 ABI field " + name) from error


def check(manifest, header):
    spec = json.loads(manifest.read_text(encoding="utf-8"))
    if spec["platform"] != "web" or spec["abiVersion"] != 1 or spec["callConvention"] != "cdecl":
        raise ValueError("unexpected platform or ABI")
    # Return type is the first character. Native.Bind also makes a calli.
    required = {"bind": "IIIII"}
    for name, fields in spec["functions"]["Api"].items():
        required[name] = "".join(code(field) for field in fields)
    text = header.read_text(encoding="utf-8")
    entries = re.findall(r'\{\s*"([VILFD]+)",\s*wasm_invoke_([vilfd]+)\s*\}', text)
    signatures = [name for name, impl in entries if name.lower() == impl]
    if not signatures or signatures != sorted(set(signatures)) or len(entries) != len(signatures):
        raise ValueError("missing, duplicate, or unordered interpreter dispatch table")
    missing = {name: sig for name, sig in required.items() if sig not in signatures}
    return dict(buildId=spec["buildId"], signatures=signatures, required=required, missing=missing,
                header=hashlib.sha256(header.read_bytes()).hexdigest(),
                manifest=hashlib.sha256(manifest.read_bytes()).hexdigest())


def audit(app):
    paths = list((app / "obj/Release").glob("*/wasm/for-publish/wasm_m2n_invoke.g.h"))
    if len(paths) != 1:
        raise ValueError(f"expected a single generated publish table, got {paths}")
    return check(app / "sdk/manifest.json", paths[0])


if __name__ == "__main__":
    result = audit(Path(sys.argv[1]))
    print(json.dumps(result, indent=2))
    raise SystemExit(int(bool(result["missing"])))
