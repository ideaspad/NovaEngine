"""TEST-010-06. Rebuild or import NovaLanguage, relocate with one installed
Windows x64 Runtime and Halo SDK, then run the external C and C++ consumer.

python -B tests/library/language/run_isolated.py --runtime <prefix> --halo <prefix>
    --work <new absolute external directory> [--language <prebuilt prefix>]
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent))
from embed.run_isolated import Run, digest, inventory, normalized, require, write_json


CONTRACT = HERE.parent / "embed/contract"
PRODUCER = Path("engine/scripting/language")
OPTIONS = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
           "-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON", "-DCMAKE_UNITY_BUILD=OFF",
           "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF", "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF"]
MAX_U32 = (1 << 32) - 1


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def make_text_vectors(source, destination):
    """Independently decode fixture bytes. Out-of-width values never enter the C ABI."""
    data = read(source)
    require(data["version"] == "LBLANG-01-pre-1", "unexpected corpus")
    pairs = {}
    vectors = []
    controls = []

    def add(name, raw, count, capacity, expected, utf16=None):
        require(re.fullmatch("[a-z0-9_]+", name) and len(raw) <= 32 and 0 <= capacity <= 32,
                f"unsafe fixture size/name: {name}")
        required = written = 0
        if not 0 <= count <= MAX_U32:
            require(expected == "overflow", f"out-of-width count {name}")
            controls.append(name)
            return
        if count > len(raw):
            actual = "inputShort"
        else:
            try:
                text = raw[:count].decode("utf-8", "strict")
            except UnicodeDecodeError:
                actual = "badUtf8"
            else:
                if utf16 is not None:
                    require(text.encode("utf-16-be") == bytes.fromhex(utf16), f"UTF-16 mismatch {name}")
                actual = "outputShort" if capacity < count else "ok"
                required = count
                written = count if actual == "ok" else 0
        require(actual == expected, f"{name}: expected {expected}, decoded {actual}")
        status = {"ok": "OK", "badUtf8": "INVALID_UTF8", "inputShort": "INVALID", "outputShort": "CAPACITY"}
        values = ", ".join(f"0x{b:02x}" for b in raw)
        vectors.append(f'    {{"{name}", {{{values}}}, {count}u, {len(raw)}, {capacity}, '
                       f'NOVA_LANG_{status[actual]}, {required}, {written}}},')
        return required, written

    for name, octets, utf16 in data["pairs"]:
        require(name not in pairs, f"duplicate pair {name}")
        raw = pairs[name] = bytes.fromhex(octets)
        add(name, raw, len(raw), len(raw), "ok", utf16)
    for name, octets in data["badUtf8"]:
        raw = bytes.fromhex(octets)
        # Exercise both writable storage and the invalid-before-capacity rule.
        add(name, raw, len(raw), len(raw), "badUtf8")
        add(name + "_probe", raw, len(raw), 0, "badUtf8")
    for name, octets, count, expected, utf16 in data["slices"]:
        add(name, bytes.fromhex(octets), count, 32, expected, utf16)
    for name, size, expected, need, done in data["capacities"]:
        raw = pairs[name]
        require(add(f"{name}_cap_{size}", raw, len(raw), size, expected) == (need, done), name)
    for name, utf16 in data["badUtf16"]:
        try:
            bytes.fromhex(utf16).decode("utf-16-be", "strict")
        except UnicodeDecodeError:
            controls.append(name)
        else:
            raise ValueError(f"valid UTF-16 in negative fixture {name}")
    for size, offset, length, expected in data["arithmeticOnly"]:
        actual = ("overflow" if not 0 <= min(size, offset, length) or max(size, offset, length) > MAX_U32
                  else "outOfRange" if offset > size or length > size - offset else "fits")
        require(actual == expected, f"range {size} {offset} {length}")
        controls.append([size, offset, length, actual])
    retry = list(pairs).index(data["retry"])
    require(len(vectors) == 53 and len(controls) == 15, "UTF-8 fixture coverage changed")
    destination.write_text(
        "#pragma once\n#include <nova/language.h>\n"
        "struct Utf8Vector {\n    const char* name;\n    uint8_t input[32];\n"
        "    uint32_t length, readable, capacity, status, required, written;\n};\n"
        f"constexpr uint32_t kRetry = {retry};\n"
        "constexpr Utf8Vector kUtf8Vectors[] = {\n" + "\n".join(vectors) + "\n};\n",
        encoding="utf-8", newline="\n")
    return {"nativeCases": len(vectors), "pythonOnly": controls}


def stage_consumer(work):
    source = work / "external"
    fixtures = source / "fixtures"
    fixtures.mkdir(parents=True)
    inputs = {HERE / name: source / name for name in ("native.cpp", "c99.c", "CMakeLists.txt")}
    inputs.update({CONTRACT / name: fixtures / name for name in ("vectors.h", "v04.h")})
    for src, dst in inputs.items():
        shutil.copyfile(src, dst)
        require(digest(src) == digest(dst), f"input changed during copy: {src}")
    corpus = work / "utf8.json"
    shutil.copyfile(HERE / "utf8.json", corpus)
    utf8 = make_text_vectors(corpus, fixtures / "utf8_vectors.hpp")
    files = [*inputs, HERE / "utf8.json", Path(__file__).resolve(), HERE.parent / "embed/run_isolated.py"]
    hashes = {p.relative_to(ROOT).as_posix(): digest(p) for p in files}
    require(digest(corpus) == digest(HERE / "utf8.json"), "corpus changed")
    write_json(work / "consumer-inputs.json", hashes)
    return source, utf8, hashes


def installed_args(base, packages):
    return [f"-DNova{package}_DIR={base / package / 'lib/cmake' / ('Nova' + package)}" for package in packages]


def build_language(run, base):
    source = run.work / "producer/source"
    build = run.work / "producer/build"
    files = [PRODUCER / name for name in ("CMakeLists.txt", "NovaLanguageConfig.cmake.in",
             "public/nova/language_host.hpp", "src/detail.hpp", "src/language.cpp", "src/requests.cpp",
             "src/transport.cpp")]
    files += [Path("sdk/csharp") / name for name in ("abi.json", "generate.py", "Nova.Language.cs")]
    before = {p.as_posix(): digest(ROOT / p) for p in files}
    for name in files:
        (source / name).parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(ROOT / name, source / name)
    require(inventory(source) == before, "producer changed during copy")
    write_json(run.work / "producer-inputs.json", before)
    run("provider-configure", "cmake", "-S", source / PRODUCER, "-B", build, *OPTIONS,
        f"-DPython3_EXECUTABLE={sys.executable}", *installed_args(base, ("Runtime", "Halo")))
    run("provider-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
    run("provider-install", "cmake", "--install", build, "--prefix", base / "Language")
    (run.work / "producer").rename(run.work / "retired-producer")
    return before


def configure(run, sdk, source, build):
    prefixes = ";".join((sdk / name).as_posix() for name in ("Language", "Runtime", "Halo"))
    options = ["cmake", "-S", source, *OPTIONS, f"-DCMAKE_PREFIX_PATH={prefixes}",
               f"-DCMAKE_FIND_ROOT_PATH={prefixes}", "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY",
               "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF", "-DCMAKE_EXE_LINKER_FLAGS=/VERBOSE:LIB"]
    # Break only the private relocated copy. Bind all probe files to the same
    # original inventory and make the original prefixes unavailable throughout.
    initial = inventory(sdk)
    controls = {}
    for label, name in (
        ("header", "Language/include/nova/language.h"),
        ("managed", "Language/share/NovaLanguage/Nova.Language.g.cs"),
        ("archive", "Language/lib/nova_language.lib"),
        ("runtime", "Runtime/lib/nova_runtime.lib"),
    ):
        path = sdk / name
        original = path.read_bytes()
        failed = run.work / ("invalid-" + path.name)
        try:
            failed.write_bytes(original + b" ")
            shutil.copyfile(failed, path)
            result = run("reject-" + label, *options, "-B", run.work / "negative",
                         expected_error="NovaLanguage file mismatch")
            require(path.name in result, f"unexpected file rejected for {label}")
            controls[name] = digest(failed)
        finally:
            path.write_bytes(original)
        require(inventory(sdk) == initial, f"installation not restored after {label}")
    run("consumer-configure", *options, "-B", build, "--debug-find-pkg=NovaLanguage,NovaRuntime,NovaHalo",
        f"--graphviz={run.work / 'links.dot'}")
    resolved = (build / "resolved-Release.txt").read_text(encoding="utf-8").splitlines()
    expected = ["Language/lib/nova_language.lib", "Runtime/lib/nova_runtime.lib", "Halo/lib/nova_halo.lib",
                "Language/include", "Language/share/NovaLanguage/manifest.json",
                "Language/share/NovaLanguage/Nova.Language.g.cs", "Language/share/NovaLanguage/Nova.Language.cs"]
    require([Path(p).resolve() for p in resolved[:-2]] == [sdk / p for p in expected], "wrong consumer SDK paths")
    require(resolved[-1] == initial[expected[2]], "wrong Halo archive")
    manifest = read(sdk / expected[4])
    require(resolved[-2] == manifest["buildId"] and re.fullmatch("[a-f0-9]{64}", resolved[-2]), "bad BuildId")
    require(manifest["platform"] == "windows" and manifest["callConvention"] == "cdecl" and
            manifest["haloDigest"] == initial["Halo/share/NovaHalo/halo.json"], "wrong transport manifest")
    return manifest["buildId"], controls


def compile_and_audit(run, sdk, source, build, forbidden):
    records = build / "compiler-inputs"
    records.mkdir()
    run.env["_CL_"] = f'/sourceDependencies "{records}"'
    try:
        run("consumer-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
    finally:
        del run.env["_CL_"]
    commands = run("consumer-commands", "ninja", "-C", build, "-t", "commands")
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    configs = "".join(p.read_text(encoding="utf-8") for p in sdk.rglob("*.cmake"))
    usage = normalized(commands + cache + configs)
    for location in forbidden:
        require(normalized(str(location)) + "/" not in usage, f"package/source fallback to {location}")
    units = read(build / "compile_commands.json")
    sources = {(Path(unit["directory"]) / unit["file"]).resolve() for unit in units}
    dependencies = [read(path)["Data"] for path in records.glob("*.json")]
    includes = {Path(unit["Source"]).resolve(): {Path(p).resolve() for p in unit["Includes"]}
                for unit in dependencies}
    headers = {build / "include_language.h.cpp": "language.h",
               build / "include_language_host.hpp.cpp": "language_host.hpp",
               build / "include_language.c": "language.h"}
    expected = {source / "native.cpp", source / "c99.c", *headers}
    require(len(units) == len(dependencies) == len(expected) and sources == set(includes) == expected,
            "compiled source inventory differs from the isolated project")
    language = sdk / "Language/include/nova"
    runtime = sdk / "Runtime/include/nova"
    for unit, name in headers.items():
        require(unit.read_text(encoding="utf-8").strip() == f"#include <nova/{name}>" and
                language / name in includes[unit], f"missing standalone compile for {name}")
    require(language / "language.h" in includes[source / "c99.c"], "C compiler did not use installed ABI")
    native_headers = {language / "language.h", language / "language_host.hpp", runtime / "frame.hpp",
                      runtime / "runtime.hpp", *(source / "fixtures").glob("*")}
    require(native_headers <= includes[source / "native.cpp"], "native host missed fixture or public API")
    system = [Path(p).resolve() for p in run.env["INCLUDE"].split(os.pathsep) if p]
    for path in set().union(*includes.values()):
        require(path in native_headers or any(path.is_relative_to(p) for p in system),
                f"private, stale or unexpected compiler input: {path}")
    for package in ("Runtime", "Halo", "Language"):
        archive = sdk / package / f"lib/nova_{package.lower()}.lib"
        require(normalized(str(archive)) in normalized(commands), f"wrong archive for {package}")
    exe = build / "language_consumer.exe"
    link = build / "language_consumer.map"
    mapping = link.read_text(encoding="utf-8", errors="replace")
    imports = run("exe-imports", "dumpbin", "/imports", exe)
    symbols = run("archive-symbols", "dumpbin", "/symbols", sdk / "Language/lib/nova_language.lib")
    for marker in ("NovaLangBind", "CreateRuntime@nova", "Bind@halo@nova", "NovaLanguageCheckC99"):
        require(marker in mapping, f"missing function in linked map: {marker}")
    denied = re.search(r"V04RoundTrip|Runtime2D|Renderer2D|CoreCLR|hostfxr|daScript|RmlUi|"
                       r"AI_?Probe|D3D12|vulkan|OpenGL32", symbols + mapping + imports, re.I)
    require(not denied, f"unexpected native dependency: {denied}")
    dlls = re.findall(r"^\s*([\w.-]+\.dll)\s*$", imports, re.I | re.M)
    require(dlls and all(re.fullmatch(r"(?:KERNEL32|VCRUNTIME[\d_]+|MSVCP[\d_]+|"
                                      r"api-ms-win-crt-[\w-]+|ucrtbase)\.dll", dll, re.I) for dll in dlls),
            f"unexpected imports: {dlls}")
    return {"exe": digest(exe), "map": digest(link), "dlls": dlls,
            "standaloneHeaders": len(headers), "translationUnits": len(units)}


def exercise(run, build, build_id, count):
    wrong = build_id[:-1] + format(int(build_id[-1], 16) ^ 1, "x")
    run("reject-build-id", build / "language_consumer.exe", wrong,
        expected_error="language consumer BuildId mismatch before binding")
    tests = run("consumer-ctest", "ctest", "--test-dir", build, "--no-tests=error", "-V")
    receipt = f"installed-language build={build_id} V04=22 utf8={count} delivered=1 settled=2 cancelled=1 cleanup=ok"
    require(tests.count(receipt) == 1 and re.search(r"Test #1: installed_language .*Passed", tests),
            "missing external consumer receipt")
    require(len(re.findall(r"\d+: batch \S+ expected=\d+", tests)) == 22 and
            len(re.findall(r"\d+: text \S+ expected=\d+", tests)) == count, "missing runtime vectors")
    return receipt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--halo", type=Path, required=True)
    parser.add_argument("--language", type=Path, help="use a prebuilt Language installation")
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    work = args.work.resolve()
    require(args.work.is_absolute() and not work.is_relative_to(ROOT), "use a new external absolute directory")
    prefixes = {"Runtime": args.runtime.resolve(), "Halo": args.halo.resolve()}
    if args.language:
        prefixes["Language"] = args.language.resolve()
    for name, path in prefixes.items():
        require((path / f"lib/cmake/Nova{name}/Nova{name}Config.cmake").is_file(), f"bad {name} prefix: {path}")
        require(not work.is_relative_to(path), f"work nested under {path}")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    run("cmake-version", "cmake", "--version")
    run("cl-version", "cl")
    run("ninja-version", "ninja", "--version")
    source, utf8, sources = stage_consumer(work)
    base = work / "prefixes"
    sdk = work / "relocated SDK"
    originals = {}
    for name, path in prefixes.items():
        originals[name] = inventory(path)
        shutil.copytree(path, base / name)
        require(inventory(base / name) == originals[name], f"changed input package {name}")
    if not args.language:
        sources.update(build_language(run, base))
    packages = inventory(base)
    write_json(work / "packages.json", packages)
    shutil.copytree(base, sdk)
    base.rename(work / "retired-prefixes")
    require(inventory(sdk) == packages, "relocated SDK differs")
    build = work / "consumer"
    build_id, controls = configure(run, sdk, source, build)
    forbidden = [ROOT, base, work / "producer", work / "retired-producer", work / "retired-prefixes",
                 *prefixes.values()]
    compiled = compile_and_audit(run, sdk, source, build, forbidden)
    receipt = exercise(run, build, build_id, utf8["nativeCases"])
    require(inventory(sdk) == packages, "relocated SDK changed during consumption")
    for name, files in originals.items():
        require(inventory(prefixes[name]) == files, f"original package changed: {name}")
    require(all(digest(ROOT / p) == value for p, value in sources.items()), "source drift during run")
    summary = {"mode": "import" if args.language else "rebuild", "buildId": build_id,
               "halo": "dev" if "Halo/share/NovaHalo/halo_dev.json" in packages else "ship",
               "packages": digest(work / "packages.json"), "sources": sources, "utf8": utf8, "artifacts": compiled,
               "consumer": inventory(source), "mutations": controls, "receipt": receipt}
    write_json(work / "summary.json", summary)
    print(receipt, digest(work / "summary.json"))


if __name__ == "__main__":
    main()
