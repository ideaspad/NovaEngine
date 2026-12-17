"""Check 2D CTest profiles independently of CMake registration (ADR-0021: wasm32-emscripten)."""
import argparse
import collections
import json
from pathlib import Path
import subprocess
import sys
import xml.etree.ElementTree as ET


# Keep this contract independent of CMake options and target discovery. A
# missing library, disabled switch or removed add_test must fail the job.
PLATFORM = "wasm32-emscripten"
RETIRED_NATIVE_PLATFORM = "windows-x64-mingw"
RETIRED_NATIVE_ERROR = (
    "ADR-0021 retired Native Windows (windows-x64-mingw) CTest validation; "
    "configure and validate Emscripten wasm32 (wasm32-emscripten, now the default)."
)
DEFAULT_UNITS = (
    "foundation", "headless", "scene", "reflection", "extension", "rhi",
    "render_core", "camera_2d", "renderer_2d", "localization", "script_capacity",
)
DEFAULT_PROBES = ("rhi", "render_core", "camera_2d", "renderer_2d", "localization")
EXTRA = ("diagnostics", "packaging", "asset", "input", "ai_probe")


def expected_tests(wasm=True, default=False):
    if not wasm:
        raise ValueError(RETIRED_NATIVE_ERROR)
    expected = {f"nova_{name}_tests": "unit" for name in DEFAULT_UNITS}
    expected.update({f"nova_{name}_purity_probe": "purity" for name in DEFAULT_PROBES})
    if default:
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


def check_discovery(document, wasm=True, *, build_dir, default=False, verify_artifacts=False):
    if not wasm:
        raise ValueError(RETIRED_NATIVE_ERROR)
    build_dir = Path(build_dir).resolve(strict=True)
    expected = expected_tests(wasm=True, default=default)
    tests = document["tests"]
    check_names([test["name"] for test in tests], expected)
    for test in tests:
        name = test["name"]
        properties = test.get("properties", [])
        props = {p["name"]: p["value"] for p in properties}
        if len(properties) != len(props):
            raise ValueError(f"{name}: duplicate CTest properties")
        labels = set(props.get("LABELS", []))
        if RETIRED_NATIVE_PLATFORM in labels:
            raise ValueError(f"{name}: {RETIRED_NATIVE_ERROR} (labels={props.get('LABELS')})")
        if labels != {expected[name], PLATFORM}:
            raise ValueError(f"{name}: wrong labels {props.get('LABELS')}")
        if props.get("DISABLED") or not test.get("command"):
            raise ValueError(f"{name}: disabled or executable not found")
        command = test["command"]
        if any(str(part).lower().endswith(".exe") and idx == len(command) - 1 for idx, part in enumerate(command)):
            raise ValueError(f"{name}: {RETIRED_NATIVE_ERROR} (command={command})")
        runner = Path(command[0]).name.lower()
        executable = name + ".js"
        valid = (len(command) >= 2 and runner in ("node", "node.exe", "nodejs", "nodejs.exe")
                 and all(flag.startswith(("--experimental-", "--no-experimental-"))
                         for flag in command[1:-1]))
        if not valid:
            raise ValueError(f"{name}: command does not run {executable}")
        target = Path(command[-1])
        if (not target.is_absolute() or not target.is_file() or target.name != executable
                or not target.resolve().is_relative_to(build_dir)):
            raise ValueError(f"{name}: target is missing or outside this build: {target}")
        # The Emscripten build emits a launcher and a separate module per test.
        if verify_artifacts:
            module = target.with_suffix(".wasm")
            if (not target.stat().st_size or not module.is_file()
                    or not module.resolve().is_relative_to(build_dir)):
                raise ValueError(f"{name}: missing or foreign JS/WASM pair: {target}, {module}")
            with module.open("rb") as stream:
                if stream.read(8) != b"\x00asm\x01\x00\x00\x00":
                    raise ValueError(f"{name}: invalid WASM header: {module}")


def check_results(report, wasm=True, default=False):
    if not wasm:
        raise ValueError(RETIRED_NATIVE_ERROR)
    # CTest --output-junit produces a single suite. Flattening a collection
    # would allow two partial runs to supply one apparently complete result.
    if report.tag != "testsuite" or report.find(".//testsuite") is not None:
        raise ValueError("expected a single CTest testsuite")
    cases = report.findall("testcase")
    check_names([case.attrib["name"] for case in cases], expected_tests(wasm=True, default=default))
    for field in ("tests", "failures", "errors", "skipped", "disabled"):
        expected = str(len(cases) if field == "tests" else 0)
        if field in report.attrib and report.get(field) != expected:
            raise ValueError(f"CTest JUnit {field}={report.get(field)!r}, expected {expected}")
    for case in cases:
        if (case.get("status") != "run"
                or any(case.find(tag) is not None for tag in ("skipped", "failure", "error"))):
            raise ValueError(f"{case.get('name')}: missing successful execution")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("--wasm", action="store_true",
                        help="validate wasm32-emscripten CTest profile (default under ADR-0021)")
    parser.add_argument("--native", action="store_true",
                        help="retired under ADR-0021; fails closed with diagnostic")
    parser.add_argument("--platform", default=PLATFORM,
                        help=f"target platform (default: {PLATFORM}; {RETIRED_NATIVE_PLATFORM} retired under ADR-0021)")
    parser.add_argument("--default", action="store_true", help="expect just the default 2D tests")
    parser.add_argument("--junit", type=Path, help="also verify the completed CTest JUnit report")
    args = parser.parse_args(argv)
    if args.native or args.platform == RETIRED_NATIVE_PLATFORM:
        print(f"ERROR: {RETIRED_NATIVE_ERROR}", file=sys.stderr)
        return 2
    if args.platform != PLATFORM:
        parser.error(f"unsupported platform {args.platform!r}; expected {PLATFORM}")
    discovery = subprocess.check_output(
        ["ctest", "--test-dir", args.build_dir, "--show-only=json-v1"])
    check_discovery(json.loads(discovery), wasm=True, build_dir=args.build_dir,
                    default=args.default, verify_artifacts=True)
    if args.junit:
        check_results(ET.parse(args.junit).getroot(), wasm=True, default=args.default)
    print(f"Validated {len(expected_tests(wasm=True, default=args.default))} CTest entries"
          + (" and results" if args.junit else "") + f" ({PLATFORM})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
