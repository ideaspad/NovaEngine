"""Configure-only Runtime2D regression. Run with Ninja and an MSVC x64 developer shell.

python -B cmake/check_runtime_2d_reconfigure.py --output <new-external-dir> --c08
For WASM, omit --c08 and supply --toolchain <Emscripten.cmake> in an activated SDK.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[1]
SWITCHES = {
    "NOVA_BUILD_SCRIPT_CAPACITY_TESTS": "nova_script_capacity_tests",
    "NOVA_BUILD_EXTENSION_TESTS": "nova_extension_tests",
    "NOVA_BUILD_AI_PROBE_TESTS": "nova_ai_probe_tests",
    "NOVA_BUILD_COOK_READER_TESTS": "nova_cook_reader_tests",
}
DEFAULTS = {"nova_script_capacity_tests", "nova_extension_tests"}


def configure(source, build, label, flags):
    log = build.parent / f"{build.name}-{label}.log"
    cmd = ["cmake", "-S", str(source), "-B", str(build), *flags]
    with log.open("wb") as stream:
        subprocess.run(cmd, check=True, stdout=stream, stderr=subprocess.STDOUT)
    ninja = (build / "build.ninja").read_text(encoding="utf-8")
    targets = set(re.findall(r"^build (\w+): phony ", ninja, re.M))
    cache = dict(re.findall(r"^(\w+):\w+=(.*)$", (build / "CMakeCache.txt").read_text(
        encoding="utf-8"), re.M))
    result = {"targets": sorted(targets), "switches": {
        key: value for key, value in cache.items() if key.startswith("NOVA_")}}
    log.with_suffix(".json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    return cache, targets, ninja


def check(state, expected, settings, label):
    cache, targets, _ = state
    actual = targets.intersection(SWITCHES.values())
    if actual != expected or "nova_runtime_2d" not in targets:
        raise AssertionError(f"{label}: expected {expected}, got {actual}, runtime={('nova_runtime_2d' in targets)}")
    for key, value in settings.items():
        if cache.get(key) != value:
            raise AssertionError(f"{label}: {key}={cache.get(key)}, expected {value}")


def check_profiles(root, initial):
    # Override each profile input independently. Leave the other in the cache
    # while returning to development. The AI setting is supplied only once.
    steps = [
        ("diag-release", [*initial, "-DNOVA_BUILD_RUNTIME_2D=ON", "-DNOVA_BUILD_RUNTIME_2D_TESTS=ON",
                          "-DNOVA_RUNTIME_2D_ENABLE_UI=OFF", "-DNOVA_RUNTIME_2D_ENABLE_AI_PROBE:BOOL=ON",
                          "-DNOVA_SHIPPING:BOOL=OFF", "-DNOVA_DIAG_PROFILE_MODE:STRING=SHIPPING"],
         "OFF", "SHIPPING"),
        ("diag-dev", ["-DNOVA_DIAG_PROFILE_MODE:STRING=DEVELOPMENT"], "OFF", "DEVELOPMENT"),
        ("flag-release", ["-DNOVA_SHIPPING:BOOL=ON"], "ON", "DEVELOPMENT"),
        ("flag-dev", ["-DNOVA_SHIPPING:BOOL=OFF"], "OFF", "DEVELOPMENT"),
    ]
    for label, flags, switch, mode in steps:
        cache, targets, _ = configure(ROOT, root, label, flags)
        shipping = switch == "ON" or mode == "SHIPPING"
        options = {"NOVA_RUNTIME_2D_ENABLE_AI_PROBE": "ON", "NOVA_SHIPPING": switch,
                   "NOVA_DIAG_PROFILE_MODE": mode}
        for name, expected in options.items():
            if cache.get(name) != expected:
                raise AssertionError(f"{label}: cache {name}={cache.get(name)}, expected {expected}")
        entries = json.loads((root / "compile_commands.json").read_text(encoding="utf-8"))
        watched = {"runtime_app.cpp", "diag_profile.cpp", "device_base.cpp",
                   "ai_probe.cpp", "null_device.cpp", "debug_draw2d.cpp"}
        commands = {Path(row["file"]).name: row["command"] for row in entries
                    if Path(row["file"]).name in watched}
        registration = (root / "CTestTestfile.cmake").read_text(encoding="utf-8")
        registered = re.findall(r'^add_test\("?(\w+)', registration, re.M)
        report = {"commands": commands, "ctest": registered}
        (root.parent / f"{label}-profile.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        expected_defs = {"NOVA_DIAG_SHIPPING=1"} if shipping else {"NOVA_DIAG_PROFILE=1"}
        for source in ("diag_profile.cpp", "runtime_app.cpp"):
            actual = set(re.findall(r"NOVA_DIAG_(?:SHIPPING|DEBUG|PROFILE)=\d+", commands[source]))
            if actual != expected_defs:
                raise AssertionError(f"{label}: {source} diagnostics {actual}")
        for source in ("runtime_app.cpp", "device_base.cpp"):
            if ("NOVA_SHIPPING=1" in commands[source]) != shipping:
                raise AssertionError(f"{label}: wrong shipping definition for {source}")
        ai = re.findall(r"NOVA_RUNTIME2D_HAS_AI_PROBE=(\d+)", commands["runtime_app.cpp"])
        if ai != [str(int(not shipping))]:
            raise AssertionError(f"{label}: AI Probe definitions {ai}")
        for source in ("ai_probe.cpp", "null_device.cpp", "debug_draw2d.cpp"):
            if (source in commands) == shipping:
                raise AssertionError(f"{label}: unexpected source selection for {source}")
        if "nova_runtime_2d_tests" not in targets or ("nova_runtime_2d_tests" in registered) == shipping:
            raise AssertionError(f"{label}: incorrect Runtime2D test registration")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--c08", action="store_true", help="Also configure the MSVC-only recovery consumer")
    parser.add_argument("--toolchain", type=Path)
    parser.add_argument("--profiles-only", action="store_true")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT) or out.exists():
        parser.error("--output must be a new directory outside the source tree")
    out.mkdir(parents=True)
    initial = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"]
    if args.toolchain:
        initial.append(f"-DCMAKE_TOOLCHAIN_FILE={args.toolchain.resolve().as_posix()}")
    initial.append("-DCMAKE_EXPORT_COMPILE_COMMANDS=ON")
    root = out / "root"
    if args.profiles_only:
        check_profiles(root, initial)
        print("PASS Runtime2D shipping profile reconfiguration")
        return
    enabled = {key: "ON" for key in SWITCHES}
    flags = ["-DNOVA_BUILD_RUNTIME_2D=ON", "-DNOVA_RUNTIME_2D_ENABLE_UI=OFF"]
    for label, value, expected in [("default", None, DEFAULTS), ("off", "OFF", set()),
                                   ("on", "ON", set(SWITCHES.values()))]:
        settings = {k: value if value else ("ON" if v in DEFAULTS else None)
                    for k, v in SWITCHES.items()}
        select = initial + flags if value is None else [f"-D{k}:BOOL={value}" for k in SWITCHES]
        first = configure(ROOT, root, label, select)
        second = configure(ROOT, root, label + "-repeat", [])
        for state in (first, second):
            check(state, expected, settings, label)

    check_profiles(root, [])

    # The same inputs stay ON in the cache of a small consumer, but only its
    # own tests belong in the target graph. No dependency test is requested.
    consumers = [("standalone", ROOT / "engine/runtime_2d", "nova_runtime_2d_tests")]
    if args.c08:
        consumers.append(("c08", ROOT / "tests/project_shader_recovery", "c08_project_shader"))
    for name, source, required in consumers:
        select = initial + ["-DNOVA_RUNTIME_2D_ENABLE_UI=OFF", *[f"-D{k}:BOOL=ON" for k in SWITCHES]]
        for label, options in [("initial", select), ("repeat", [])]:
            state = configure(source, out / name, label, options)
            check(state, set(), enabled, name)
            if required not in state[1] or ("nova_runtime_2d_tests" in state[1]) != (name == "standalone"):
                raise AssertionError(f"{name}: unexpected consumer graph, expected {required}")
    print("PASS Runtime2D configure and reconfigure")


if __name__ == "__main__":
    main()
