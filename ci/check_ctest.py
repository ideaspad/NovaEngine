"""Check independent CTest inventories for Web and Windows x64 MSVC (ADR-0026)."""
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


def target_profile(target, backend=None):
    if target not in TARGETS:
        raise ValueError(f"unsupported target {target!r}, expected {', '.join(TARGETS)}")
    platform, choices = TARGETS[target]
    if backend is None and len(choices) == 1:
        backend = next(iter(choices))
    if backend not in choices:
        raise ValueError(f"{target} requires --backend {' or '.join(choices)}, got {backend!r}")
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
    if len(command) != 1:
        raise ValueError(f"{name}: expected a direct x64 MSVC executable")
    path = Path(command[0])
    if (not path.is_absolute() or path.name != name + ".exe" or not path.is_file()
            or not path.resolve().is_relative_to(build_dir)):
        raise ValueError(f"{name}: missing or foreign Windows executable: {path}")
    if verify_artifacts:
        with path.open("rb") as stream:
            header = stream.read(64)
            if len(header) == 64 and header[:2] == b"MZ":
                stream.seek(int.from_bytes(header[60:64], "little"))
                pe = stream.read(26)
                if (pe[:6] == b"PE\0\0\x64\x86" and pe[24:26] == b"\x0b\x02"
                        and int.from_bytes(pe[22:24], "little") & 0x2002 == 2):
                    return
        raise ValueError(f"{name}: expected a PE32+ x64 executable: {path}")


def check_discovery(document, wasm=True, *, build_dir, default=False, verify_artifacts=False,
                    platform=PLATFORM):
    if not wasm:
        raise ValueError(RETIRED_NATIVE_ERROR)
    build_dir = Path(build_dir).resolve(strict=True)
    expected = expected_tests(default=default, platform=platform)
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
        if labels != {expected[name], platform}:
            raise ValueError(f"{name}: wrong labels {props.get('LABELS')}")
        if props.get("DISABLED") or not test.get("command"):
            raise ValueError(f"{name}: disabled or executable not found")
        command = test["command"]
        if platform == WINDOWS_PLATFORM:
            check_windows_executable(command, build_dir, name, verify_artifacts)
            continue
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


def check_results(report, wasm=True, default=False, *, platform=PLATFORM):
    if not wasm:
        raise ValueError(RETIRED_NATIVE_ERROR)
    # CTest --output-junit produces a single suite. Flattening a collection
    # would allow two partial runs to supply one apparently complete result.
    if report.tag != "testsuite" or report.find(".//testsuite") is not None:
        raise ValueError("expected a single CTest testsuite")
    cases = report.findall("testcase")
    check_names([case.attrib["name"] for case in cases], expected_tests(default=default, platform=platform))
    for field in ("tests", "failures", "errors", "skipped", "disabled"):
        expected = str(len(cases) if field == "tests" else 0)
        if field in report.attrib and report.get(field) != expected:
            raise ValueError(f"CTest JUnit {field}={report.get(field)!r}, expected {expected}")
    for case in cases:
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
    parser.add_argument("--target", choices=TARGETS)
    parser.add_argument("--backend", help="RFC-0014 backend for --target")
    parser.add_argument("--default", action="store_true", help="expect just the default 2D tests")
    parser.add_argument("--junit", type=Path, help="also verify the completed CTest JUnit report")
    args = parser.parse_args(argv)
    if args.native or args.platform == RETIRED_NATIVE_PLATFORM:
        print(f"ERROR: {RETIRED_NATIVE_ERROR}", file=sys.stderr)
        return 2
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
    discovery = subprocess.check_output(
        ["ctest", "--test-dir", args.build_dir, "--show-only=json-v1"])
    check_discovery(json.loads(discovery), wasm=True, build_dir=args.build_dir,
                    default=args.default, verify_artifacts=True, platform=platform)
    if args.junit:
        check_results(ET.parse(args.junit).getroot(), default=args.default, platform=platform)
    print(f"Validated {len(expected_tests(default=args.default, platform=platform))} CTest entries"
          + (" and results" if args.junit else "") + f" ({platform})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
