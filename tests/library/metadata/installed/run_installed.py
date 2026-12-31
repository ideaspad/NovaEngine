"""TEST-010-04. Consume both relocated NovaHalo packages on Windows x64.

python -B tests/library/metadata/installed/run_installed.py --out <new absolute directory>
    --dev-sdk <installed development prefix> --ship-sdk <installed shipping prefix>
Or replace both SDK arguments with --modules <prefix/lib/cmake/NovaModules> to
build the producer from --source <checkout or archived source root>. For the
original LBTYPE-01 comparison only, also pass --legacy-01.
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HELPER = ROOT / "tests/library/embed"
sys.path.insert(0, str(HELPER))
from run_isolated import Run, digest, inventory, normalized, require, write_json


LIB = "lib/nova_halo.lib"
PUBLIC = "share/NovaHalo/halo.json"
DEV = "share/NovaHalo/halo_dev.json"
EXAMPLE = "share/NovaHalo/example.cpp"
HEADERS = {"include/nova/halo.hpp", "include/nova/metadata.hpp"}
DEV_HEADER = "include/nova/halo_dev.hpp"
CONFIG = "lib/cmake/NovaHalo/NovaHaloConfig.cmake"
COMMON = HEADERS | {LIB, PUBLIC, EXAMPLE, CONFIG, "lib/cmake/NovaHalo/NovaHaloTargets.cmake",
                    "lib/cmake/NovaHalo/NovaHaloTargets-release.cmake"}
PROFILES = ("dev", "ship")
FORBIDDEN = re.compile(r"CoreCLR|hostfxr|daScript|RmlUi|AI_?Probe|D3D12|Vulkan|OpenGL32|"
                       r"CreateRuntime@nova|kHaloImporter|nova_(?:runtime|services)\.lib", re.I)


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def snapshot(root, names, target):
    """Copy an explicit source allowlist, without adjacent private source trees."""
    before = {name: digest(root / name) for name in names}
    for name in names:
        dest = target / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(root / name, dest)
    require(inventory(target) == before, f"source changed while copying {root}")
    return before


def build_packages(run, source, modules):
    """Use only the installed registration ABI and generator for a source rebuild."""
    producer = run.work / "producer"
    staged = producer / "source"
    names = ["CMakeLists.txt", "NovaHaloConfig.cmake.in", "example.cpp", "game.cpp", "tool.cpp",
             "halo_impl.cpp", "halo_impl.hpp", "halo_dev.cpp", "halo.json", "history.json", "references.json"]
    files = ["tests/library/metadata/" + name for name in names]
    files += ["tools/binding_generator/library_metadata.py", "engine/reflection/public/nova/metadata.hpp"]
    inputs = snapshot(source, files, staged)
    write_json(run.work / "producer-inputs.json", inputs)
    module_root = modules.parents[2]
    registration = producer / "modules"
    original_modules = inventory(module_root)
    shutil.copytree(module_root, registration)
    require(inventory(registration) == original_modules, "NovaModules changed during copy")
    write_json(run.work / "modules.json", original_modules)
    for profile in PROFILES:
        build = producer / profile
        run(profile + "-provider-configure", "cmake", "-S", staged / "tests/library/metadata", "-B", build,
            "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DPython3_EXECUTABLE={sys.executable}",
            "-DNOVA_HALO_INSTALLED_MODULES=ON", f"-DNovaModules_DIR={registration / 'lib/cmake/NovaModules'}",
            "-DNOVA_HALO_DEVELOPMENT=" + ("ON" if profile == "dev" else "OFF"))
        run(profile + "-provider-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
        tests = run(profile + "-provider-test", "ctest", "--test-dir", build, "--no-tests=error", "-V")
        require(tests.count("field=2 rejected=1.5 accepted=0.25") == 3, "provider V03 missing")
        run(profile + "-provider-install", "cmake", "--install", build, "--prefix", run.work / "P" / profile)
    require(all(digest(source / k) == v for k, v in inputs.items()), "producer inputs changed")
    require(inventory(module_root) == original_modules, "module package changed")
    producer.rename(run.work / "retired-producer")


def check_package(prefix, profile):
    files = inventory(prefix)
    dev = profile == "dev"
    expected = COMMON | ({DEV, DEV_HEADER} if dev else set())
    require(set(files) == expected, f"{profile} package difference: {set(files) ^ expected}")
    public = read(prefix / PUBLIC)
    for description, field_ids in [(public, [1, 2])] + ([(read(prefix / DEV), [1, 2, 3])] if dev else []):
        item, = description["types"]
        require((item["guid"], item["name"], item["provider"]) == ("a001002003004005", "Halo", "Glow"),
                "wrong project identity")
        fields = item["fields"]
        require([f["id"] for f in fields] == field_ids and
                [f["stableId"] for f in fields] == list(map(str, field_ids)), "unexpected field identities")
        if len(fields) == 3:
            require(description["digest"] == files[PUBLIC] and fields[2]["name"] == "submittedCount"
                    and fields[2]["permissions"] == ["inspect"], "inspection contract drift")
        else:
            require(all(not {"inspect", "write"}.intersection(f["permissions"]) for f in fields),
                    "inspection permission in public description")
    # The method descriptions may document that a rejected write preserves dirty state.
    # Check declarations and public record members, without treating prose as a field.
    surface = "\n".join((prefix / name).read_text(encoding="utf-8") for name in HEADERS | {EXAMPLE})
    surface += json.dumps(public["types"][0]["records"]) + json.dumps(public["types"][0]["fields"])
    hidden = re.search(r"\b(?:submittedCount|Inspection|pendingOpacity|Slot|kDevelopmentDigest|halo_impl|"
                       r"halo_dev|Inspect|Write|dirty)\b|\b(?:struct|class)\s+Context\s*\{|private\s*:", surface)
    require(not hidden, f"private or development declaration: {hidden}")
    return files


def configure(run, profile, prefix, consumer, files, other, legacy):
    """Break private copies one item at a time, then configure a fresh build after restoration."""
    build = run.work / (profile + "-build")
    options = ["cmake", "-S", consumer, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
               "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DCMAKE_PREFIX_PATH={prefix}",
               f"-DCMAKE_FIND_ROOT_PATH={prefix}", "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY",
               "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF",
               "-DNOVA_CONSUMER_DEVELOPMENT=" + ("ON" if profile == "dev" else "OFF")]
    rejected = []

    def reject(label, name, diagnostic, replacement=None):
        dst = prefix / name
        original = dst.read_bytes()
        case = profile + "-" + label
        try:
            if replacement is None:
                dst.rename(run.work / (case + ".withheld"))
            else:
                dst.write_bytes(replacement)
            run(case, *options, "-B", run.work / (profile + "-negative"), expected_error=diagnostic)
            rejected.append({"case": case, "file": name, "expected": diagnostic,
                             "replacement": digest(dst) if replacement is not None else None})
        finally:
            if replacement is None:
                (run.work / (case + ".withheld")).rename(dst)
            else:
                dst.write_bytes(original)
        require(inventory(prefix) == files, f"{case} did not restore the installation")

    reject("missing-header", "include/nova/metadata.hpp", "metadata.hpp")
    reject("missing-library", LIB, "nova_halo.lib")
    diagnostic = ("Consumer" if legacy else "NovaHalo") + " descriptor digest mismatch"
    for name in ([PUBLIC, DEV] if profile == "dev" else [PUBLIC]):
        reject("bad-" + Path(name).stem, name, diagnostic,
               (prefix / name).read_bytes() + b" ")
    if not legacy:
        header = "include/nova/metadata.hpp"
        reject("changed-metadata", header, "NovaHalo shared header mismatch", (prefix / header).read_bytes() + b" ")
        reject("swapped-library", LIB, "NovaHalo archive digest mismatch", (other / LIB).read_bytes())
        case = profile + "-mixed-packages"
        diagnostic = "NovaHalo target already belongs to another installation"
        run(case, *options, "-B", run.work / (profile + "-negative"), f"-DNOVA_SECOND_PREFIX={other.as_posix()}",
            expected_error=diagnostic)
        rejected.append({"case": case, "second": str(other), "expected": diagnostic})
    run(profile + "-configure", *options, "-B", build, "--debug-find-pkg=NovaHalo",
        f"--graphviz={run.work / (profile + '-links.dot')}")
    resolved = (build / "resolved-Release.txt").read_text(encoding="utf-8").splitlines()
    expected = [LIB, "include", EXAMPLE, PUBLIC] + ([DEV] if profile == "dev" else [])
    require([Path(v).resolve() for v in resolved if v] == [prefix / p for p in expected], "wrong import paths")
    return build, rejected


def check_compilation(run, profile, prefix, consumer, build, forbidden):
    directory = build / "compiler-inputs"
    directory.mkdir()
    run.env["_CL_"] = f'/sourceDependencies "{directory}"'
    try:
        run(profile + "-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
    finally:
        del run.env["_CL_"]
    commands = run(profile + "-commands", "ninja", "-C", build, "-t", "commands")
    configs = "".join(p.read_text(encoding="utf-8") for p in prefix.rglob("*.cmake"))
    paths = normalized(commands + configs + (build / "CMakeCache.txt").read_text(encoding="utf-8"))
    for root in forbidden:
        require(normalized(str(root)) + "/" not in paths, f"unexpected build dependency: {root}")
    require(normalized(str(prefix / LIB)) in normalized(commands), "linker missed relocated archive")
    database = read(build / "compile_commands.json")
    units = {(Path(row["directory"]) / row["file"]).resolve() for row in database}
    records = [read(p)["Data"] for p in directory.glob("*.json")]
    seen = {Path(item["Source"]).resolve(): {Path(p).resolve() for p in item["Includes"]} for item in records}
    headers = sorted((prefix / "include").rglob("*.hpp"))
    expected = {consumer / "main.cpp", prefix / EXAMPLE}
    for header in headers:
        unit = build / ("include_" + header.stem + ".cpp")
        expected.add(unit)
        require(header in seen.get(unit, set()), f"not independently compiled: {header}")
        require(unit.read_text(encoding="utf-8").strip() ==
                "#include <" + header.relative_to(prefix / "include").as_posix() + ">", "header TU drift")
    require(len(records) == len(database) == len(expected) and set(seen) == units == expected, "wrong source set")
    allowed = [prefix / "include", *(Path(p).resolve() for p in run.env["INCLUDE"].split(os.pathsep) if p)]
    inputs = set().union(*seen.values())
    for path in inputs:
        require(any(path.is_relative_to(d) for d in allowed), f"unexpected compiler input: {path}")
    require(set(headers) <= seen[consumer / "main.cpp"], "consumer did not use all expected SDK headers")
    return {"headers": len(headers), "translationUnits": len(units), "compilerInputs": len(inputs)}


def check_symbols(run, profile, prefix, build):
    dev = profile == "dev"
    symbols = run(profile + "-symbols", "dumpbin", "/symbols", prefix / LIB)
    result = {}
    for target in ("installed_halo", "installed_example"):
        exe = build / (target + ".exe")
        link = build / (target + ".map")
        mapping = link.read_text(encoding="utf-8", errors="replace")
        imports = run(profile + "-" + target + "-imports", "dumpbin", "/imports", exe)
        require("Bind@halo@nova" in mapping and "nova_halo" in mapping, "missing linked provider")
        hit = FORBIDDEN.search(symbols + mapping + imports)
        require(not hit, f"unexpected dependency: {hit}")
        for marker in ("Inspect@halo@nova", "Write@halo@nova"):
            require((marker in symbols) == dev, f"wrong archive profile: {marker}")
            if target == "installed_halo" or not dev:
                require((marker in mapping) == dev, f"wrong executable profile: {marker}")
        dlls = re.findall(r"^\s*([\w.-]+\.dll)\s*$", imports, re.M | re.I)
        require(dlls and all(re.fullmatch(r"(?:KERNEL32|VCRUNTIME[\d_]+|MSVCP[\d_]+|"
                                          r"api-ms-win-crt-[\w-]+|ucrtbase)\.dll", dll, re.I) for dll in dlls), dlls)
        if not dev:
            for path in (prefix / LIB, exe):
                raw = path.read_bytes()
                for marker in (b"submittedCount", b"kDevelopmentDigest", b"Inspect@halo", b"Write@halo"):
                    require(marker not in raw, f"development payload in {path}")
        result[target] = {"exe": digest(exe), "map": digest(link), "dlls": dlls}
    return result


def compile_controls(run, shipment):
    """Compile exact function types without calling through an incompatible declaration."""
    probes = run.work / "probes"
    probes.mkdir()
    function = ("using namespace nova::halo;\n"
                "using Setter = Result (*)(Context&, Token, float) noexcept;\n"
                "Setter setter = Api{}.setOpacity;\n")
    controls = [
        ("wrong-signature", function.replace("float", "double"), "C2440"),
        ("opaque-context", "nova::halo::Context value{};\n", "C2079"),
        ("no-counter", "auto count = nova::halo::Definition{}.submittedCount;\n", "C2039"),
        ("no-dev-header", "#include <nova/halo_dev.hpp>\n", "C1083"),
        ("correct-signature", function, None),
    ]
    for label, body, error in controls:
        unit = probes / (label + ".cpp")
        unit.write_text("#include <nova/halo.hpp>\n" + body, encoding="utf-8")
        run(label, "cl", "/nologo", "/std:c++20", "/permissive-", "/GR-", "/EHs-c-", "/W4", "/WX",
            "/DNOVA_HALO_BUILD_DEVELOPMENT=1", f"/I{shipment / 'include'}", "/c", unit,
            f"/Fo{probes / (label + '.obj')}", expected_error=error)
    return {label: error for label, _, error in controls}


def exercise(run, profile, build, files):
    digests = [files[PUBLIC], files.get(DEV, "-")]
    for i in range(2 if profile == "dev" else 1):
        wrong = digests.copy()
        wrong[i] = wrong[i][:-1] + format(int(wrong[i][-1], 16) ^ 1, "x")
        run(profile + f"-bad-argument-{i}", build / "installed_halo.exe", *wrong,
            expected_error="installed-halo digest-error")
    output = run(profile + "-ctest", "ctest", "--test-dir", build, "-V", "--no-tests=error")
    line = f"installed-halo profile={profile} guid=a001002003004005 mismatches=3 opacity=0.25 cleanup=ok"
    require(output.count(line) == 1 and output.count("field=2 rejected=1.5 accepted=0.25") == 1,
            "missing installed application or original example evidence")
    for name in ("installed_halo", "installed_example"):
        require(re.search(rf"Test #\d+: {name} .*Passed", output), f"missing {name}")
    return line


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--dev-sdk", type=Path)
    parser.add_argument("--ship-sdk", type=Path)
    parser.add_argument("--modules", type=Path)
    parser.add_argument("--source", type=Path, help="producer source root when rebuilding with --modules")
    parser.add_argument("--legacy-01", action="store_true", help="old comparison without profile archive guard")
    parser.add_argument("--vs-root", type=Path, help="Absolute VS 2022 installation path if absent from vswhere")
    args = parser.parse_args()
    root = args.out.resolve()
    require(args.out.is_absolute() and not root.is_relative_to(ROOT), "use a new external absolute directory")
    if args.modules:
        require(not args.dev_sdk and not args.ship_sdk, "choose source build or installed packages")
        modules = args.modules.resolve()
        require((modules / "NovaModulesConfig.cmake").is_file() and
                modules.parts[-3:] == ("lib", "cmake", "NovaModules"), "pass the NovaModules config directory")
        source = (args.source or ROOT).resolve()
        inputs = [source, modules.parents[2]]
    else:
        require(args.dev_sdk and args.ship_sdk and not args.source, "supply both installed packages or --modules")
        inputs = [args.dev_sdk.resolve(), args.ship_sdk.resolve()]
    for origin in inputs:
        require(origin.is_dir() and not root.is_relative_to(origin), f"invalid input or nested output: {origin}")
    root.mkdir(parents=True, exist_ok=False)
    run = Run(root, vs_root=args.vs_root)
    consumer = root / "C"
    sources = snapshot(HERE, ["main.cpp", "CMakeLists.txt"], consumer)
    sources["run_installed.py"] = digest(Path(__file__))
    sources["helper"] = digest(HELPER / "run_isolated.py")
    write_json(root / "consumer.json", sources)
    if args.modules:
        build_packages(run, source, modules)
    else:
        for profile, origin in zip(PROFILES, inputs):
            check_package(origin, profile)
            shutil.copytree(origin, root / "P" / profile)
    packages = {p: check_package(root / "P" / p, p) for p in PROFILES}
    for name in HEADERS | {PUBLIC, EXAMPLE}:
        require(packages["dev"][name] == packages["ship"][name], f"public profile drift: {name}")
    require(packages["dev"][LIB] != packages["ship"][LIB], "identical archives across profiles")
    write_json(root / "packages.json", packages)
    q = root / "relocated SDK"
    shutil.copytree(root / "P", q)
    (root / "P").rename(root / "retired-prefix")
    results = {"mode": "legacy-01" if args.legacy_01 else "LBTYPE-02", "sources": sources,
               "packages": packages, "profiles": {}, "controls": compile_controls(run, q / "ship")}
    for profile, other in (("dev", "ship"), ("ship", "dev")):
        prefix = q / profile
        files = packages[profile]
        require(inventory(prefix) == files, "SDK changed during relocation")
        build, cases = configure(run, profile, prefix, consumer, files, q / other, args.legacy_01)
        forbidden = [ROOT, root / "producer", root / "retired-producer", root / "P",
                     root / "retired-prefix", q / other, *inputs]
        evidence = check_compilation(run, profile, prefix, consumer, build, forbidden)
        evidence.update(rejected=cases, links=check_symbols(run, profile, prefix, build),
                        recovery=exercise(run, profile, build, files))
        results["profiles"][profile] = evidence
    require(all(inventory(q / p) == packages[p] for p in PROFILES), "modified relocated SDK")
    require(all(digest(HERE / name) == value for name, value in sources.items() if name != "helper")
            and digest(HELPER / "run_isolated.py") == sources["helper"], "consumer inputs changed")
    if not args.modules:
        require(all(inventory(path) == packages[p] for p, path in zip(PROFILES, inputs)), "original SDK drift")
    write_json(root / "summary.json", results)
    print(results["mode"], "4/4 installed applications passed", digest(root / "summary.json"))


if __name__ == "__main__":
    main()
