"""Check independent CTest inventories for Web and Windows x64 MSVC (ADR-0026)."""
from __future__ import annotations

import argparse
import collections
import json
import math
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")


# Keep this contract independent of CMake options and target discovery. A
# missing library, disabled switch or removed add_test must fail the job.
PLATFORM = "wasm32-emscripten"
WINDOWS_PLATFORM = "windows-x64-msvc"
# Keep the CI contract independent from CMake discovery. A foreign build must
# never change the expected target, backend or test inventory.
TARGETS = {
    "web": (PLATFORM, {"WebGL2": "nova_rhi_webgl2"}),
    "windows": (WINDOWS_PLATFORM, {"D3D12": "nova_rhi_d3d12"}),
    "android": ("android-arm64-v8a", {"GLES3": "nova_rhi_gles3", "Vulkan": "nova_rhi_vulkan"}),
    "ios": ("ios-arm64", {"Metal": "nova_rhi_metal"}),
}
RETIRED_NATIVE_PLATFORM = "windows-x64-mingw"
RETIRED_NATIVE_ERROR = (
    "ADR-0021 retired the legacy --native / windows-x64-mingw profile. "
    "Use --platform windows-x64-msvc for Windows or wasm32-emscripten for Web."
)
DEFAULT_UNITS = (
    "foundation", "headless", "scene", "reflection", "extension", "rhi",
    "render_core", "camera_2d", "renderer_2d", "localization", "script_capacity",
)
DEFAULT_PROBES = ("rhi", "render_core", "camera_2d", "renderer_2d", "localization")
EXTRA = ("diagnostics", "packaging", "asset", "input", "ai_probe")

MAX_JSON_BYTES = 16 * 1024 * 1024
MAX_JUNIT_BYTES = 16 * 1024 * 1024
DEFAULT_CTEST_TIMEOUT_S = 120.0
_NODE_FLAG_RE = re.compile(r"^--(?:no-)?experimental-[A-Za-z0-9-]+$")
_XML_FORBIDDEN_DECL_RE = re.compile(rb"<!(?:DOCTYPE|ENTITY)\b", re.IGNORECASE)
_REPARSE_TAGS = tuple(
    tag for tag in (
        getattr(stat, "IO_REPARSE_TAG_SYMLINK", None),
        getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", None),
    ) if tag is not None
)


def _reject_json_constant(token: str):
    raise ValueError(f"invalid non-standard JSON constant {token!r}")


def _parse_finite_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float {token!r}")
    return value


def _reject_duplicate_keys(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def parse_strict_json(raw: bytes | str, *, max_bytes: int = MAX_JSON_BYTES, label: str = "CTest JSON"):
    if not isinstance(max_bytes, int) or isinstance(max_bytes, bool) or max_bytes <= 0:
        raise ValueError(f"{label}: invalid max_bytes {max_bytes!r}")
    if isinstance(raw, bytes):
        if len(raw) > max_bytes:
            raise ValueError(f"{label}: payload exceeds {max_bytes} bytes ({len(raw)} bytes)")
        try:
            text = raw.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ValueError(f"{label}: invalid UTF-8: {exc}") from exc
    elif isinstance(raw, str):
        raw_len = len(raw.encode("utf-8"))
        if raw_len > max_bytes:
            raise ValueError(f"{label}: payload exceeds {max_bytes} bytes ({raw_len} bytes)")
        text = raw
    else:
        raise ValueError(f"{label}: expected bytes or str payload")
    try:
        return json.loads(
            text,
            parse_constant=_reject_json_constant,
            parse_float=_parse_finite_float,
            object_pairs_hook=_reject_duplicate_keys,
        )
    except json.JSONDecodeError as exc:
        raise ValueError(f"{label}: malformed JSON: {exc}") from exc


def _is_symlink_or_junction(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return False
    isjunction = getattr(os.path, "isjunction", None)
    if isjunction is not None:
        try:
            if isjunction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_tag = getattr(st, "st_reparse_tag", 0)
    return bool(reparse_tag and reparse_tag in _REPARSE_TAGS)


def _check_no_traversal_or_nul(path: Path, *, label: str) -> None:
    raw = str(path)
    if "\x00" in raw:
        raise ValueError(f"{label}: path contains NUL byte")
    if ".." in path.parts:
        raise ValueError(f"{label}: path traversal '..' is not allowed: {path}")
    if path.drive and not path.root:
        raise ValueError(f"{label}: drive-relative path is not allowed: {path}")


def _reject_symlink_or_junction_path(path: Path, *, label: str) -> None:
    _check_no_traversal_or_nul(path, label=label)
    anchored = path if path.is_absolute() else Path(os.path.abspath(path))
    cur = anchored
    while True:
        if _is_symlink_or_junction(cur):
            raise ValueError(f"{label}: symlink or junction is not allowed: {cur}")
        parent = cur.parent
        if parent == cur:
            break
        cur = parent


def _guard_directory(path: Path, *, label: str = "build_dir") -> Path:
    _reject_symlink_or_junction_path(path, label=label)
    try:
        st = os.lstat(path)
    except OSError as exc:
        raise ValueError(f"{label}: directory not accessible: {path}") from exc
    if not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"{label}: expected a real directory: {path}")
    return path.resolve(strict=True)


def _guard_file_in_dir(path: Path, build_dir: Path, *, label: str, outside_msg: str) -> Path:
    _check_no_traversal_or_nul(path, label=label)
    if not path.is_absolute():
        raise ValueError(outside_msg)
    _reject_symlink_or_junction_path(path, label=label)
    try:
        st = os.lstat(path)
    except OSError as exc:
        raise ValueError(outside_msg) from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(outside_msg)
    resolved = path.resolve(strict=True)
    if not resolved.is_relative_to(build_dir):
        raise ValueError(outside_msg)
    cur = path.parent
    reached_root = False
    for _ in range(len(path.parts) + 1):
        try:
            if cur.resolve(strict=True) == build_dir:
                reached_root = True
                break
        except OSError as exc:
            raise ValueError(outside_msg) from exc
        if cur == cur.parent:
            break
        cur = cur.parent
    if not reached_root:
        raise ValueError(outside_msg)
    return resolved


def _read_guarded_file(path: Path, *, label: str, max_bytes: int) -> bytes:
    _reject_symlink_or_junction_path(path, label=label)
    try:
        st = os.lstat(path)
    except OSError as exc:
        raise ValueError(f"{label}: file not accessible: {path}") from exc
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{label}: expected a regular file: {path}")
    if st.st_size > max_bytes:
        raise ValueError(f"{label}: file exceeds {max_bytes} bytes ({st.st_size} bytes)")
    raw = path.read_bytes()
    if len(raw) > max_bytes:
        raise ValueError(f"{label}: file exceeds {max_bytes} bytes ({len(raw)} bytes)")
    return raw


def load_junit_xml(path: Path, *, max_bytes: int = MAX_JUNIT_BYTES) -> ET.Element:
    raw = _read_guarded_file(Path(path), label="junit", max_bytes=max_bytes)
    if _XML_FORBIDDEN_DECL_RE.search(raw):
        raise ValueError(f"junit: forbidden XML DOCTYPE/ENTITY declaration in {path}")
    try:
        return ET.fromstring(raw)
    except ET.ParseError as exc:
        raise ValueError(f"junit: malformed XML in {path}: {exc}") from exc


def _subprocess_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def target_profile(target, backend=None):
    if target not in TARGETS:
        raise ValueError(f"unsupported target {target!r}, expected {', '.join(sorted(TARGETS))}")
    platform, choices = TARGETS[target]
    if backend is None and len(choices) == 1:
        backend = next(iter(choices))
    if backend not in choices:
        raise ValueError(f"{target} requires --backend {' or '.join(sorted(choices))}, got {backend!r}")
    return platform, backend, choices[backend]


def expected_tests(wasm=True, default=False, *, platform=PLATFORM):
    if not wasm:
        raise ValueError(RETIRED_NATIVE_ERROR)
    if platform not in (PLATFORM, WINDOWS_PLATFORM):
        raise ValueError(f"{platform}: no host CTest profile, use a target device runner")
    expected = {f"nova_{name}_tests": "unit" for name in DEFAULT_UNITS}
    expected.update({f"nova_{name}_purity_probe": "purity" for name in DEFAULT_PROBES})
    if default or platform == WINDOWS_PLATFORM:
        return expected
    expected.update({f"nova_{name}_tests": "unit" for name in (*EXTRA, "vfx2d")})
    expected.update(nova_schema="unit", nova_shipping="unit")
    expected.update({f"nova_{name}_purity_probe": "purity" for name in (*EXTRA, "vfx")})
    return expected


def check_names(names, expected):
    counts = collections.Counter(names)
    missing = sorted(expected.keys() - counts.keys())
    extra = sorted(counts.keys() - expected.keys())
    duplicates = sorted(name for name, count in counts.items() if count != 1)
    if missing or extra or duplicates:
        raise ValueError(f"missing={missing}, unexpected={extra}, duplicated={duplicates}")


def check_windows_executable(command, build_dir, name, verify_artifacts):
    if (not isinstance(command, list) or len(command) != 1
            or not isinstance(command[0], str) or not command[0]):
        raise ValueError(f"{name}: expected a direct x64 MSVC executable")
    path = Path(command[0])
    outside_msg = f"{name}: missing or foreign Windows executable: {path}"
    if path.name != name + ".exe":
        raise ValueError(outside_msg)
    resolved = _guard_file_in_dir(path, build_dir, label=name, outside_msg=outside_msg)
    if verify_artifacts:
        file_size = resolved.stat().st_size
        with resolved.open("rb") as stream:
            header = stream.read(64)
            if len(header) == 64 and header[:2] == b"MZ":
                pe_offset = int.from_bytes(header[60:64], "little")
                if 64 <= pe_offset <= file_size - 26:
                    stream.seek(pe_offset)
                    pe = stream.read(26)
                    if (len(pe) == 26 and pe[:6] == b"PE\0\0\x64\x86"
                            and pe[24:26] == b"\x0b\x02"
                            and int.from_bytes(pe[22:24], "little") & 0x2002 == 2):
                        return
        raise ValueError(f"{name}: expected a PE32+ x64 executable: {path}")


def check_discovery(document, wasm=True, *, build_dir, default=False, verify_artifacts=False,
                    platform=PLATFORM):
    if not wasm:
        raise ValueError(RETIRED_NATIVE_ERROR)
    build_dir = _guard_directory(Path(build_dir), label="build_dir")
    expected = expected_tests(default=default, platform=platform)
    if not isinstance(document, dict) or not isinstance(document.get("tests"), list):
        raise ValueError("CTest discovery document must be a JSON object with a 'tests' list")
    tests = document["tests"]
    names = []
    for idx, test in enumerate(tests):
        if not isinstance(test, dict):
            raise ValueError(f"CTest entry #{idx} must be a JSON object")
        test_name = test.get("name")
        if not isinstance(test_name, str) or not test_name:
            raise ValueError(f"CTest entry #{idx} is missing a valid test name")
        names.append(test_name)
    check_names(names, expected)
    for test in sorted(tests, key=lambda item: item["name"]):
        name = test["name"]
        properties = test.get("properties", [])
        if not isinstance(properties, list):
            raise ValueError(f"{name}: CTest properties must be a list")
        props = {}
        for prop in properties:
            if not isinstance(prop, dict) or not isinstance(prop.get("name"), str) or "value" not in prop:
                raise ValueError(f"{name}: malformed CTest property entry")
            if prop["name"] in props:
                raise ValueError(f"{name}: duplicate CTest properties")
            props[prop["name"]] = prop["value"]
        raw_labels = props.get("LABELS")
        if not isinstance(raw_labels, list) or not all(isinstance(label, str) for label in raw_labels):
            raise ValueError(f"{name}: wrong labels {raw_labels}")
        labels = set(raw_labels)
        if RETIRED_NATIVE_PLATFORM in labels:
            raise ValueError(f"{name}: {RETIRED_NATIVE_ERROR} (labels={raw_labels})")
        if len(raw_labels) != len(labels) or labels != {expected[name], platform}:
            raise ValueError(f"{name}: wrong labels {raw_labels}")
        command = test.get("command")
        if props.get("DISABLED") or not isinstance(command, list) or not command:
            raise ValueError(f"{name}: disabled or executable not found")
        if not all(isinstance(part, str) and part and "\x00" not in part for part in command):
            raise ValueError(f"{name}: invalid command element")
        if platform == WINDOWS_PLATFORM:
            check_windows_executable(command, build_dir, name, verify_artifacts)
            continue
        if any(part.lower().endswith(".exe") and idx == len(command) - 1 for idx, part in enumerate(command)):
            raise ValueError(f"{name}: {RETIRED_NATIVE_ERROR} (command={command})")
        runner = Path(command[0]).name.lower()
        executable = name + ".js"
        valid = (len(command) >= 2 and runner in ("node", "node.exe", "nodejs", "nodejs.exe")
                 and all(_NODE_FLAG_RE.fullmatch(flag) is not None for flag in command[1:-1]))
        if not valid:
            raise ValueError(f"{name}: command does not run {executable}")
        target = Path(command[-1])
        outside_msg = f"{name}: target is missing or outside this build: {target}"
        if target.name != executable:
            raise ValueError(outside_msg)
        resolved_target = _guard_file_in_dir(target, build_dir, label=name, outside_msg=outside_msg)
        # The Emscripten build emits a launcher and a separate module per test.
        if verify_artifacts:
            module = target.with_suffix(".wasm")
            pair_msg = f"{name}: missing or foreign JS/WASM pair: {target}, {module}"
            if not resolved_target.stat().st_size:
                raise ValueError(pair_msg)
            resolved_module = _guard_file_in_dir(module, build_dir, label=name, outside_msg=pair_msg)
            with resolved_module.open("rb") as stream:
                if stream.read(8) != b"\x00asm\x01\x00\x00\x00":
                    raise ValueError(f"{name}: invalid WASM header: {module}")


def check_results(report, wasm=True, default=False, *, platform=PLATFORM):
    if not wasm:
        raise ValueError(RETIRED_NATIVE_ERROR)
    if not isinstance(report, ET.Element):
        raise ValueError("expected an XML testsuite Element")
    # CTest --output-junit produces a single suite. Flattening a collection
    # would allow two partial runs to supply one apparently complete result.
    if report.tag != "testsuite" or report.find(".//testsuite") is not None:
        raise ValueError("expected a single CTest testsuite")
    cases = report.findall("testcase")
    if len(report.findall(".//testcase")) != len(cases):
        raise ValueError("expected direct testcase children in a single CTest testsuite")
    names = []
    for idx, case in enumerate(cases):
        case_name = case.get("name")
        if not isinstance(case_name, str) or not case_name:
            raise ValueError(f"testcase #{idx}: missing valid name attribute")
        names.append(case_name)
    check_names(names, expected_tests(default=default, platform=platform))
    for field in ("tests", "failures", "errors", "skipped", "disabled"):
        expected = str(len(cases) if field == "tests" else 0)
        if field in report.attrib and report.get(field) != expected:
            raise ValueError(f"CTest JUnit {field}={report.get(field)!r}, expected {expected}")
    for case in sorted(cases, key=lambda elem: elem.get("name", "")):
        if (case.get("status") != "run"
                or any(case.find(tag) is not None for tag in ("skipped", "failure", "error"))):
            raise ValueError(f"{case.get('name')}: missing successful execution")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("--wasm", action="store_true",
                        help="validate wasm32-emscripten CTest profile (default under ADR-0021)")
    parser.add_argument("--native", action="store_true",
                        help="retired under ADR-0021; fails closed with diagnostic")
    parser.add_argument("--platform", help=f"CTest label: {PLATFORM} (default) or {WINDOWS_PLATFORM}")
    parser.add_argument("--target", choices=sorted(TARGETS))
    parser.add_argument("--backend", help="RFC-0014 backend for --target")
    parser.add_argument("--default", action="store_true", help="expect just the default 2D tests")
    parser.add_argument("--junit", type=Path, help="also verify the completed CTest JUnit report")
    parser.add_argument("--timeout", type=float, default=DEFAULT_CTEST_TIMEOUT_S,
                        help=f"explicit positive timeout in seconds for ctest (default: {DEFAULT_CTEST_TIMEOUT_S:g})")
    args = parser.parse_args(argv)
    if args.native or args.platform == RETIRED_NATIVE_PLATFORM:
        print(f"ERROR: {RETIRED_NATIVE_ERROR}", file=sys.stderr)
        return 2
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be a finite positive number")
    platform = args.platform if args.platform is not None else PLATFORM
    if args.target:
        try:
            platform, _, _ = target_profile(args.target, args.backend)
        except ValueError as exc:
            parser.error(str(exc))
        if args.platform is not None and args.platform != platform:
            parser.error(f"--target {args.target} requires --platform {platform}")
    elif args.backend is not None:
        parser.error("--backend requires --target")
    if args.wasm and platform != PLATFORM:
        parser.error(f"--wasm conflicts with {platform}")
    if platform not in (PLATFORM, WINDOWS_PLATFORM):
        if platform in (TARGETS["android"][0], TARGETS["ios"][0]):
            parser.error(f"{platform} requires a device runner, host CTest cannot validate mobile binaries")
        parser.error(f"unsupported platform {platform!r}; expected {PLATFORM} or {WINDOWS_PLATFORM}")
    try:
        build_dir = _guard_directory(args.build_dir, label="build_dir")
        proc = subprocess.run(
            ["ctest", "--test-dir", str(build_dir), "--show-only=json-v1"],
            shell=False,
            capture_output=True,
            timeout=args.timeout,
            env=_subprocess_env(),
            check=False,
        )
        if proc.returncode != 0:
            stderr = proc.stderr.decode("utf-8", errors="replace").strip()
            raise ValueError(f"ctest discovery failed (rc={proc.returncode}): {stderr}")
        document = parse_strict_json(proc.stdout, label="ctest --show-only=json-v1")
        check_discovery(document, wasm=True, build_dir=build_dir,
                        default=args.default, verify_artifacts=True, platform=platform)
        if args.junit is not None:
            check_results(load_junit_xml(args.junit), default=args.default, platform=platform)
    except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(f"Validated {len(expected_tests(default=args.default, platform=platform))} CTest entries"
          + (" and results" if args.junit else "") + f" ({platform})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
