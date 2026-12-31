"""Select original test inputs by default, or independently pinned offline rebuilds."""
from __future__ import annotations

from functools import lru_cache
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys

LIBRARY = Path(__file__).resolve().parents[1]
B3_MATRIX = Path("F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json")
B3_PIN = "7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1"
ANDROID_RUNS = Path("F:/NovaRuns/LBSHIP04-android")
ANDROID_TOOLS = Path("F:/NovaRuns/LBPORT-04-toolchain")

WEB_ENV = ("NOVA_REBUILT_WEB_MATRIX", "NOVA_REBUILT_WEB_PIN")
ANDROID_ENV = ("NOVA_REBUILT_ANDROID_RUNS", "NOVA_REBUILT_ANDROID_RUNS_PIN",
               "NOVA_REBUILT_ANDROID_TOOLS", "NOVA_REBUILT_ANDROID_TOOLS_PIN")
ANDROID_PACKAGES = ("apk3-gles3-sn", "apk3-vulkan-sn", "apk4-gles3-dm", "apk4-vulkan-sm",
                    "apk-gles3-sn-2")  # Include the optional same-cell comparison.


def _selection(names):
    if not any(name in os.environ for name in names):
        return None
    values = tuple(os.environ.get(name, "") for name in names)
    for name, value in zip(names, values):
        if not value.strip():
            raise ValueError(f"incomplete rebuilt input selection: missing {name}")
        if name.endswith("_PIN") and not re.fullmatch("[0-9a-f]{64}", value):
            raise ValueError(f"expected lowercase SHA-256 for {name}")
    return values


def _plain(path: Path) -> bool:
    info = path.lstat()
    if (getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            or not (stat.S_ISREG(info.st_mode) or stat.S_ISDIR(info.st_mode))):
        raise ValueError(f"expected regular file or directory, no links: {path}")
    return stat.S_ISDIR(info.st_mode)


def _root(path: Path, *, directory=True):
    if not path.is_absolute() or ".." in path.parts or path == path.parent:
        raise ValueError(f"expected an absolute rebuilt input path below a volume root: {path}")
    for parent in reversed(path.parents):
        _plain(parent)
    if _plain(path) != directory:
        raise ValueError(f"wrong rebuilt input type: {path}")


@lru_cache(maxsize=2)  # Deduplicate log lines, never cache input validation.
def _announce(kind, names, values):
    print(json.dumps({"inputs": "rebuilt", "suite": kind, "originalFrozenBytesVerified": False,
                      "deviceExecution": "not_run", "selection": dict(zip(names, values))}), file=sys.stderr)


def web_inputs():
    values = _selection(WEB_ENV)
    if values is None:
        return B3_MATRIX, B3_PIN
    matrix, pin = Path(values[0]), values[1]
    _root(matrix, directory=False)
    platform = str(LIBRARY / "platform")
    if platform not in sys.path:
        sys.path.insert(0, platform)
    import check_deployment

    # Validate the pin before parsing. Accept Web-only and full desktop rebuilds.
    raw = matrix.read_bytes()
    if hashlib.sha256(raw).hexdigest() != pin:
        raise ValueError("rebuilt Web matrix digest mismatch")
    report = json.loads(raw, object_pairs_hook=check_deployment.distinct)
    targets = ("windows", "web") if "windows/shipping/native" in report["builds"] else ("web",)
    check_deployment.readback(report, matrix.parent / "packages", targets)
    _announce("web", WEB_ENV, values)
    return matrix, pin


def _inventory(root: Path) -> dict[str, str]:
    """Hash regular files and include empty directories. Never follow reparse points."""
    _root(root)
    result = {}
    pending = [root]
    while pending:
        for path in pending.pop().iterdir():
            name = path.relative_to(root).as_posix()
            if _plain(path):
                pending.append(path)
                result[name + "/"] = ""
            else:
                with path.open("rb") as stream:
                    result[name] = hashlib.file_digest(stream, "sha256").hexdigest()
    return result


def _tree_pin(inventory):
    data = json.dumps(inventory, sort_keys=True, separators=(",", ":")).encode("ascii")
    return hashlib.sha256(data).hexdigest()


def android_inventory(runs: Path, tools: Path):
    """Standalone inventory step. Never establish trust in a replay from the replay itself."""
    if runs.is_relative_to(tools) or tools.is_relative_to(runs):
        raise ValueError("rebuilt Android run and tool directories must be disjoint")
    for path in (runs, tools):
        _root(path)
    for path in (runs / "kit-4", runs / "sdk-3", tools / "android-sdk"):
        if not path.is_dir():
            raise ValueError(f"missing rebuilt input directory: {path}")
    files, binaries = _inventory(runs), _inventory(tools)
    required = {"kit-3/kit.json", "kit-4/kit.json", "sdk-3/sdk.json", "apk4-gles3-dm/src/project/"}
    required.update(f"content-1/{profile}-{slot}/current.json" for profile in ("dev", "ship") for slot in "pq")
    required.update(f"{pkg}/{name}" for pkg in ANDROID_PACKAGES for name in ("receipt.json", "app/NovaGame.apk"))
    missing = required - files.keys()
    if missing:
        raise ValueError(f"missing rebuilt Android inputs: {sorted(missing)}")
    for pkg in ANDROID_PACKAGES:
        receipt = json.loads((runs / pkg / "receipt.json").read_bytes())
        if receipt["files"]["NovaGame.apk"] != files[pkg + "/app/NovaGame.apk"]:
            raise ValueError(f"rebuilt APK disagrees with receipt: {pkg}")
    for folder in ("android-sdk/", "jdk/", "dotnet/"):
        if not any(key.startswith(folder) and value for key, value in binaries.items()):
            raise ValueError(f"missing rebuilt Android tools: {folder}")
    return _tree_pin(files), _tree_pin(binaries)


def android_inputs():
    values = _selection(ANDROID_ENV)
    if values is None:
        return ANDROID_RUNS, ANDROID_TOOLS
    runs, tools = Path(values[0]), Path(values[2])
    actual_runs, actual_tools = android_inventory(runs, tools)
    if actual_runs != values[1]:
        raise ValueError("rebuilt Android run directory digest mismatch")
    if actual_tools != values[3]:
        raise ValueError("rebuilt Android tool directory digest mismatch")
    _announce("android", ANDROID_ENV, values)
    return runs, tools
