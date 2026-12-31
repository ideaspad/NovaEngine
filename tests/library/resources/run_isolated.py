"""Install Resources and test the public Windows x64 SDK from a fresh directory.

Run with Python 3.11+, CMake 3.23+, Ninja and VS 2022. Use --sdk for the
installed World SDK with sibling inputs.json, install.json and summary.json, --data and
--invalid for the make_inputs.py and make_invalid.py output directories.
All build, relocation, negative and execution evidence is retained in --out.
"""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import xml.etree.ElementTree as ET


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
WORLD = HERE.parent / "world"
SPEC = importlib.util.spec_from_file_location("lifetime", WORLD / "lifetime/run_isolated.py")
lifetime = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(lifetime)
embed = lifetime.embed
require = embed.require
inventory = embed.inventory
digest = embed.digest
write = embed.write_json

# Both the native and Wasm drivers use the same ordered groups. A group
# consists of six arguments, starting with a relative delivery directory.
CASES = {
    "catalog": ("v05", "v05zero", "rich", "halo", "empty", "onlyDemand", "five"),
    "budget": ("multi",),
    "requests": ("65", "65B"),
    "lifecycle": ("65",),
    "worlds": ("v05", "v05zero", "halo"),
    "hooks": (),
    "switching": ("v05", "v05B", "v05zero", "halo", "empty"),
    "overlap": ("65", "65B", "onlyDemand", "multi"),
    "late": ("65", "65B"),
    "fallback": ("v05", "v05zero", "v05B", "empty", "onlyDemand"),
    "frozen": ("v05", "v05zero", "v05B"),
    "edits": ("v05zero", "v05", "v05B"),
    "subscribers": ("65", "65B"),
    "interleaved": ("v05", "v05B", "empty"),
    "stopping": ("rich", "65"),
}
APPLICATIONS = (*CASES, "invalid")
RUNTIME_ONLY = frozenset(("hooks",))
SERVICE_APPS = frozenset(("catalog", "budget", "requests", "lifecycle", "worlds", "invalid"))
BRIDGE_APPS = frozenset(("lifecycle", "worlds", "frozen", "edits"))
CHANGE_APPS = frozenset(APPLICATIONS) - SERVICE_APPS - RUNTIME_ONLY
CORE_HEADERS = ("resources", "resources_change")
PAYLOADS = {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"}
SDK_PARTS = ("runtime", "modules", "dev", "ship", "world")


def read(path):
    def unique(items):
        value = dict(items)
        require(len(value) == len(items), f"duplicate key in {path}")
        return value

    return json.loads(path.read_bytes(), object_pairs_hook=unique)


def stage_application(destination):
    """Copy only project sources, including the existing World sample's Halo adapter."""
    destination.mkdir(parents=True)
    (destination / "project").mkdir()
    for name in ("CMakeLists.txt", "project/io.hpp", "project/io.cpp", *(f"{app}.cpp" for app in APPLICATIONS)):
        shutil.copyfile(HERE / name, destination / name)
    for name in ("project/halo_adapter.cpp", "project/halo_adapter.hpp"):
        shutil.copyfile(WORLD / name, destination / name)
    return inventory(destination)


def stage_provider(destination):
    destination.mkdir(parents=True)
    for folder in ("engine/asset/library", "engine/foundation"):
        shutil.copytree(ROOT / folder, destination / folder)
    for name in ("engine/asset/private/sha256.hpp", "engine/bridges/resources/resource_service.cpp",
                 "engine/bridges/resources/world_resources.cpp"):
        (destination / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / name, destination / name)
    return inventory(destination)


def copy_delivery(root, output, group, expected):
    relative, target, profile, abi, compatibility, pin = group
    parts = relative.split("/")
    require(all(re.fullmatch(r"[a-zA-Z0-9_-][a-zA-Z0-9_.-]*", part) for part in parts), relative)
    require(target in ("windows", "web") and profile in ("development", "shipping")
            and re.fullmatch(r"[0-9]+", abi) and all(re.fullmatch(r"[a-f0-9]{64}", value)
                                                    for value in (compatibility, pin)), f"bad arguments: {group}")
    origin = root / relative
    require(origin.resolve(strict=True) == origin, f"indirect input: {origin}")
    files = {p.name for p in origin.iterdir()}
    require(files and files <= PAYLOADS, f"unexpected files at {origin}: {files}")
    destination = output / relative
    destination.mkdir(parents=True, exist_ok=True)
    for name in files:
        source = origin / name
        require(source.is_file() and source.resolve() == source, f"unexpected source: {source}")
        copy = destination / name
        if not copy.exists():
            shutil.copyfile(source, copy)
        require(digest(copy) == digest(source), f"conflicting input: {copy}")
    # Preserve corrupt samples byte for byte, including missing files and
    # intentionally mismatched pins. Only good groups must match the receipt.
    if expected:
        require((target, profile, abi) == expected and digest(destination / "delivery.json") == pin,
                f"delivery drift: {origin}")
        delivery = read(destination / "delivery.json")
        require((delivery["target"], delivery["profile"], str(delivery["abi"])) == expected
                and delivery["compatibility"] == compatibility, f"wrong delivery: {origin}")
        descriptors = [delivery["catalog"], *delivery["packs"].values()]
        require(files == {"delivery.json", *(item["file"] for item in descriptors)},
                f"incomplete deployment: {origin}")
        for item in descriptors:
            path = destination / item["file"]
            require(digest(path) == item["sha256"] and ("size" not in item or path.stat().st_size == item["size"]),
                    f"payload drift: {path}")


def prepare_cases(data, invalid, target, profile, output):
    """Deploy only the current target/profile. Return (executable, argv[1:]) pairs."""
    data, invalid = data.resolve(), invalid.resolve()
    require(target in ("windows", "web") and profile in ("dev", "ship"), "unexpected test profile")
    output.mkdir(parents=True)
    prefix = f"{profile[0]}/{target}/"
    expected = (target, "development", "1") if profile == "dev" else (target, "shipping", "3")
    good = read(data / "argv.json")
    bad = read(invalid / "argv.json")
    cases = []
    for app, names in CASES.items():
        args = []
        for name in names:
            key = prefix + name
            row = good[key]
            require(len(row) == 6 and all(isinstance(v, str) for v in row) and row[0] == key, key)
            copy_delivery(data / "out", output, row, expected)
            args.extend(row)
        cases.append((app, args))

    # Select on the independent case key. The damaged group may deliberately
    # claim a different ABI, platform or profile. Run its recovery in the same process.
    keys = sorted(key for key in bad if key.startswith("invalid/" + prefix))
    require(len(keys) >= 40, f"missing negative cases for {prefix}")
    for start in range(0, len(keys), 8):
        args = []
        for key in keys[start:start + 8]:
            row = bad[key]
            require(len(row) == 12 and all(isinstance(v, str) for v in row)
                    and row[0] == key and row[6].startswith("invalid/" + prefix), key)
            copy_delivery(invalid / "out", output, row[:6], None)
            copy_delivery(invalid / "out", output, row[6:], expected)
            args.extend(row)
        cases.append(("invalid", args))
    return cases


def upstream(origin):
    manifests = origin.parent
    summary = read(manifests / "summary.json")
    source = read(manifests / "inputs.json")
    world = read(manifests / "install.json")
    require(digest(manifests / "inputs.json") == summary["source"]
            and digest(manifests / "install.json") == summary["install"]
            and world["lib/nova_world.lib"] == summary["provider"]["library"], "World receipt mismatch")
    for name in ("world", "world_resources", "world_prefab", "world_draw"):
        require(f"include/nova/{name}.hpp" in world, "World SDK lacks " + name)
    expected = {**source["sdk"], **{"world/" + name: sha for name, sha in world.items()}}
    require(inventory(origin) == expected, "World SDK differs from its installation receipts")
    return expected, source["application"]


def stage(work, origin, data, invalid):
    installed, project = upstream(origin)
    for name in SDK_PARTS:
        shutil.copytree(origin / name, work / "P" / name)
    require(inventory(work / "P") == installed, "upstream copy changed")
    sources = stage_application(work / "app")
    for name in ("project/halo_adapter.cpp", "project/halo_adapter.hpp"):
        require(sources[name] == project[name], "adapter differs from the tested World SDK")
    scripts = [Path(__file__), Path(lifetime.__file__), Path(embed.__file__)]
    inputs = {"sdk": installed, "application": sources, "provider": stage_provider(work / "source"),
              "scripts": {p.resolve().relative_to(ROOT).as_posix(): digest(p) for p in scripts},
              "data": digest(data / "argv.json"), "invalid": digest(invalid / "argv.json")}
    write(work / "inputs.json", inputs)
    return inputs


def retire(work, *names):
    for name in names:
        path = work / name
        require(path.resolve().parent == work, f"path outside workspace: {path}")
        path.rename(work / ("retired-" + name))


def check_incremental(run, build, source, units, stem, required):
    # Probe only the staged producer. Do not change source contents or rebuild
    # the installed archives with an artificial timestamp.
    header = source / "engine/asset/library/src" / (stem + ".hpp")
    label = "incremental" if stem == "store" else "incremental-" + stem
    require(header.resolve() == header and header.is_relative_to(run.work / "source"),
            "incremental probe must use the private source copy")
    consumers = {unit.name for unit, deps in units.items() if header in deps}
    require(required <= consumers, f"missing {header.name} in compiler dependencies: {required - consumers}")

    def planned(stage):
        text = embed.normalized(run(label + "-" + stage, "ninja", "-C", build, "-n", "-v"))
        return sorted(unit.name for unit in units if re.search(
            r'(?:^|\s)[-/]c\s+"?' + re.escape(embed.normalized(str(unit))) + r'"?(?=\s|$)', text))

    original = digest(header)
    stat = header.stat()
    baseline = planned("baseline")
    stamp = max(stat.st_mtime_ns, *(p.stat().st_mtime_ns for p in build.rglob("*.obj"))) + 2_000_000_000
    try:
        os.utime(header, ns=(stat.st_atime_ns, stamp))
        touched = header.stat().st_mtime_ns
        changed = planned("changed")
    finally:
        os.utime(header, ns=(stat.st_atime_ns, stat.st_mtime_ns))
    restored = planned("restored")
    final = header.stat().st_mtime_ns
    missing = sorted(consumers.difference(changed))
    write(run.work / (label + ".json"), {
        "header": header.relative_to(source).as_posix(), "sha256": original,
        "mtime_ns": [stat.st_mtime_ns, touched, final], "consumers": sorted(consumers),
        "required": sorted(required), "baseline": baseline, "changed": changed,
        "restored": restored, "missing": missing})
    require(final == stat.st_mtime_ns and digest(header) == original, f"{header.name} was not restored")
    require(not baseline and not restored, f"unexpected rebuild with original {header.name}")
    require(not missing, f"Ninja missed {header.name} dependencies: {missing}")


def install(run, inputs):
    work = run.work
    source = work / "source"
    project = source / "engine/asset/library"
    provider = work / "provider"
    original = work / "P"
    runtime = original / "runtime"
    world = original / "world"
    run("provider-configure", "cmake", "-S", project, "-B", provider, *lifetime.OPTIONS,
        *lifetime.search_paths(runtime, world), "-DNOVA_RESOURCES_WORLD=ON")
    units, headers = lifetime.compile_checked(run, "provider", provider, source, runtime / "include", world / "include")
    require(runtime / "include/nova/frame.hpp" in headers, "missing Runtime dependency")
    bridge = source / "engine/bridges/resources/world_resources.cpp"
    require(world / "include/nova/world_resources.hpp" in units[bridge], "missing public World bridge")
    require(not any(p.is_relative_to(world) for unit, deps in units.items() if unit != bridge for p in deps),
            "unexpected World dependency in the core library")
    for name in ("changes", "change_plan", "candidate", "batches", "retired", "texture_port"):
        require(project / "src" / (name + ".cpp") in units, f"missing change implementation: {name}")
    shared = {"resources.cpp", "changes.cpp", "resource_service.cpp", "world_resources.cpp", "texture_port.cpp"}
    check_incremental(run, provider, source, units, "store", shared)
    check_incremental(run, provider, source, units, "texture_port", shared)
    check_incremental(run, provider, source, units, "owner_read", {"resources.cpp", "changes.cpp"})
    run("install", "cmake", "--install", provider, "--prefix", original / "resources")
    artifacts = inventory(original / "resources")
    public = {f"include/nova/{stem}.hpp" for stem in (*CORE_HEADERS, "world_resources_bridge")}
    for name in public:
        require(artifacts[name] == digest(project / "public" / Path(name).relative_to("include")),
                f"installed header changed: {name}")
    configs = {"NovaResourcesConfig", "NovaResourcesConfigVersion"}
    for name in ("NovaResourcesTargets", "NovaWorldResourcesTargets"):
        configs.update((name, name + "-release"))
    package = public | {"lib/nova_resources.lib", "lib/nova_world_resources.lib"}
    package.update(f"lib/cmake/NovaResources/{name}.cmake" for name in configs)
    require(package == artifacts.keys(), f"unexpected Resources SDK layout: {package ^ artifacts.keys()}")
    members = run("port-members", "dumpbin", "/linkermember:1", original / "resources/lib/nova_resources.lib")
    for name in ("AttachTexturesV1", "ImageAt", "ImageByKey", "ImageReaders"):
        require(name + "@detail@resources@nova" in members, f"missing private texture interface: {name}")
    write(work / "install.json", artifacts)
    expected = {**inputs["sdk"], **{"resources/" + name: sha for name, sha in artifacts.items()}}
    shutil.copytree(original, work / "SDK Q")
    retire(work, "P", "source", "provider")
    require(inventory(work / "SDK Q") == expected, "SDK relocation drift")
    return expected


def missing_header(run, label, build, package, stem):
    path = run.work / "SDK Q" / package / "include/nova" / (stem + ".hpp")
    hidden = run.work / ("missing-" + stem + ".hpp")
    path.rename(hidden)
    try:
        output = run(label + "-missing", "cmake", "--build", build, "--parallel", "1", "--verbose",
                     "--target", "check_" + stem, expected_error=stem + ".hpp")
        require("C1083" in output, "expected missing installed header at the compiler")
    finally:
        hidden.rename(path)


def check_core(run):
    sdk = run.work / "SDK Q"
    build = run.work / "core"
    roots = (sdk / "runtime", sdk / "resources")
    run("core-configure", "cmake", "-S", run.work / "app", "-B", build, *lifetime.OPTIONS,
        *lifetime.search_paths(*roots), "-DNOVA_CHECK_RESOURCES_ONLY=ON")
    missing_header(run, "core", build, "resources", "resources")
    missing_header(run, "core-change", build, "resources", "resources_change")
    units, _ = lifetime.compile_checked(run, "core", build, *(path / "include" for path in roots))
    require(len(units) == len(CORE_HEADERS), "unexpected source in Resources-only build")
    for stem in CORE_HEADERS:
        headers = units[build / f"include_{stem}.cpp"]
        require(sdk / "resources/include/nova" / (stem + ".hpp") in headers
                and sdk / "runtime/include/nova/frame.hpp" in headers, f"incomplete {stem} build")


def audit_executable(run, build, sdk, app, commands):
    expected = {sdk / "runtime/lib/nova_runtime.lib"}
    symbols = ["CreateRuntime"]
    if app in RUNTIME_ONLY:
        symbols.extend(("BindMaintenance", "BeginFrame"))
    else:
        expected.add(sdk / "resources/lib/nova_resources.lib")
        symbols.extend(("ResourceService", "Mount@resources"))
    if app in SERVICE_APPS:
        expected.add(sdk / "modules/lib/nova_services.lib")
        symbols.append("ServiceSet")
    if app in CHANGE_APPS:
        symbols.extend(("EnableChanges@resources", "QueueChange@resources", "BindMaintenance"))
    if app in BRIDGE_APPS:
        expected.update((sdk / "world/lib/nova_world.lib", sdk / "resources/lib/nova_world_resources.lib"))
        symbols.extend(("WorldResources@resources", "WorldService"))
        if app in CHANGE_APPS:
            symbols.append("IncludeWorlds@resources")
    if app == "worlds":
        expected.add(sdk / build.name / "lib/nova_halo.lib")
        symbols.extend(("PreparePrefab", "SubmitDraws", "nova_halo:"))
    links = [line for line in commands.splitlines() if f"/out:{app}.exe" in line.lower()]
    require(len(links) == 1, f"missing link command for {app}")
    linked = {path for path in sdk.glob("*/lib/*.lib") if embed.normalized(str(path)) in embed.normalized(links[0])}
    require(linked == expected, f"wrong libraries for {app}: {linked ^ expected}")
    exe = build / (app + ".exe")
    link_map = build / (app + ".map")
    mapped = link_map.read_text(encoding="utf-8", errors="replace")
    extracted = set(re.findall(r"\s(nova_[a-z_]+):\S+\.obj\s*$", mapped, re.M))
    require(extracted == {path.stem for path in expected}, f"unexpected {app} archive members: {extracted}")
    for symbol in symbols:
        require(symbol in mapped, f"missing {symbol} in {app} map")
    imports = run(f"{build.name}-{app}-imports", "dumpbin", "/imports", exe)
    dlls = re.findall(r"^\s*([\w.-]+\.dll)\s*$", imports, re.M | re.I)
    require(dlls and all(re.fullmatch(
        r"(?:KERNEL32|VCRUNTIME[\d_]+|MSVCP[\d_]+|api-ms-win-crt-[\w-]+|ucrtbase)\.dll", name, re.I)
        for name in dlls), f"unexpected dependencies for {app}: {dlls}")
    require(not re.search(r"CoreCLR|Runtime2D|Renderer2D|D3D12|OpenGL32|vulkan-1", mapped + imports, re.I),
            f"unexpected graphics or scripting dependency in {app}")
    return {"executable": digest(exe), "map": digest(link_map), "imports": dlls}


def build_apps(run, profile, forbidden):
    work = run.work
    sdk = work / "SDK Q"
    source = work / "app"
    build = work / profile
    packages = {"runtime": "NovaRuntime", "resources": "NovaResources", "modules": "NovaModules",
                "world": "NovaWorld", profile: "NovaHalo"}
    roots = [sdk / name for name in packages]
    configure = ("cmake", "-S", source, "-B", build, *lifetime.OPTIONS, *lifetime.search_paths(*roots))
    flag = "-DNOVA_CONSUMER_DEVELOPMENT="
    dev = profile == "dev"
    run(profile + "-mixed", *configure, flag + ("OFF" if dev else "ON"), expected_error=(
        "Halo development SDK in shipping application" if dev else "Missing Halo development SDK"))
    run(profile + "-configure", *configure, flag + ("ON" if dev else "OFF"))
    missing_header(run, profile, build, "world", "world_draw")
    units, headers = lifetime.compile_checked(run, profile, build, source, *(prefix / "include" for prefix in roots))
    write(work / f"{profile}-includes.json", {str(key): sorted(map(str, deps)) for key, deps in units.items()})
    commands = run(profile + "-commands", "ninja", "-C", build, "-t", "commands")
    deps = run(profile + "-deps", "ninja", "-C", build, "-t", "deps")
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    configs = "".join(file.read_text(encoding="utf-8") for prefix in roots for file in prefix.rglob("*.cmake"))
    search = embed.normalized(commands + cache + deps + configs)
    for hidden in (*forbidden, sdk / ("ship" if dev else "dev")):
        require(embed.normalized(str(hidden)) + "/" not in search, f"reference to hidden input: {hidden}")
    for key, package in packages.items():
        location = sdk / key / "lib/cmake" / package
        require(f"{package}_DIR:PATH={location.as_posix()}" in cache.splitlines(), f"wrong {package} prefix")
    for stem in (*CORE_HEADERS, "world_resources_bridge", "world_draw"):
        package = "world" if stem == "world_draw" else "resources"
        unit = build / f"include_{stem}.cpp"
        lines = [f"#include <nova/{stem}.hpp>"]
        if stem == "resources_change":
            lines.append("static_assert(nova::resources::Phase::Uploading != nova::resources::Phase::Ready);")
        require(unit.read_text(encoding="utf-8").splitlines() == lines
                and sdk / package / "include/nova" / (stem + ".hpp") in units[unit],
                f"missing standalone header check for {stem}")
    require(sdk / profile / "include/nova/halo.hpp" in units[source / "project/halo_adapter.cpp"],
            f"missing {profile} adapter")
    for app in APPLICATIONS:
        required = {sdk / "runtime/include/nova/frame.hpp"}
        if app not in RUNTIME_ONLY:
            required.add(sdk / "resources/include/nova/resources.hpp")
        if app in SERVICE_APPS:
            required.add(sdk / "modules/include/nova/services.hpp")
        if app in CHANGE_APPS:
            required.add(sdk / "resources/include/nova/resources_change.hpp")
        if app in BRIDGE_APPS:
            required.add(sdk / "resources/include/nova/world_resources_bridge.hpp")
        require(required <= units[source / (app + ".cpp")], f"wrong headers in {app}")
    targets = {app: audit_executable(run, build, sdk, app, commands) for app in APPLICATIONS}
    return {"units": len(units), "headers": len(headers), "applications": targets}


def deploy(run, profile, data, invalid, report):
    work = run.work
    directory = work / "deploy" / profile
    cases = prepare_cases(data, invalid, "windows", profile, directory)
    tests = {}
    lines = []
    for number, (app, args) in enumerate(cases):
        # Only validated relative paths and ASCII game metadata are written
        # to CTest. No absolute checkout, SDK, compiler or data paths survive.
        name = f"{app}-{number}"
        tests[name] = [app, *args]
        lines.append(f'add_test({name} "./{app}.exe" {" ".join(args)})')
        lines.append(f"set_tests_properties({name} PROPERTIES TIMEOUT 180)")
    write(work / f"{profile}-cases.json", tests)
    receipts = {}
    for item in sorted((directory / profile[0]).rglob("delivery.json")):
        delivery = read(item)
        receipts[item.parent.relative_to(directory).as_posix()] = {
            key: delivery[key] for key in ("target", "profile", "abi", "compatibility", "contentRevision", "buildId")}
    write(work / f"{profile}-deliveries.json", receipts)
    run(profile + "-install", "cmake", "--install", work / profile, "--prefix", directory)
    for name, target in report["applications"].items():
        require(digest(directory / (name + ".exe")) == target["executable"], f"changed installed {name}")
    (directory / "CTestTestfile.cmake").write_text("\n".join(lines) + "\n", encoding="utf-8")
    report["cases"] = digest(work / f"{profile}-cases.json")
    report["deliveries"] = digest(work / f"{profile}-deliveries.json")
    report["invalid_pairs"] = sum(len(args) // 12 for app, args in cases if app == "invalid")
    return tests


def execute(run, profile, tests, report):
    work = run.work
    directory = work / "run" / profile
    before = inventory(directory)
    write(work / f"{profile}-deployment.json", before)
    for iteration in (1, 2):
        label = f"{profile}-ctest-{iteration}"
        junit = work / "logs" / (label + ".xml")
        # CTest's default 1 KiB JUnit cap cuts off the budget program's final
        # marker after its expected denial diagnostics.
        run(label, "ctest", "--test-dir", directory, "--no-tests=error", "-V", "--output-junit", junit,
            "--test-output-size-passed", "65536", "--test-output-size-failed", "65536")
        cases = ET.parse(junit).findall(".//testcase")
        require(len(cases) == len(tests) and {case.attrib["name"] for case in cases} == tests.keys(),
                f"test selection changed: {label}")
        for case in cases:
            name = case.attrib["name"]
            app, *args = tests[name]
            output = case.findtext("system-out", "")
            marker = f"cases={len(args) // 12} invalid=ok" if app == "invalid" else app + "=ok"
            require(case.find("skipped") is None and marker in output.splitlines(),
                    f"missing application output: {name}")
            if app == "requests":
                require("cases=21 workers=concurrent" in output, "missing Windows worker scenarios")
        after = {name: sha for name, sha in inventory(directory).items() if not name.startswith("Testing/")}
        require(after == before, f"deployed files modified: {label}")
    report["ctest_passes"] = len(tests) * 2
    report["deployment"] = digest(work / f"{profile}-deployment.json")


def publish_sdk(work, installed, summary):
    # Graphics consumes this exact prefix. Seal it only after both
    # independently deployed profiles passed and both SDK copies match.
    require(inventory(work / "retired-P") == installed == inventory(work / "retired-SDK Q"),
            "retired CPU SDK changed during execution")
    pending = work / "sdk.pending"
    write(pending, installed)
    summary["sdk"] = digest(pending)
    write(work / "summary.json", summary)
    pending.rename(work / "sdk.json")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sdk", "data", "invalid", "out"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--vs-root", type=Path, help="Absolute path to an unregistered VS 2022 v143 installation")
    args = parser.parse_args()
    work, origin = args.out.resolve(), args.sdk.resolve()
    data, invalid = args.data.resolve(), args.invalid.resolve()
    if not args.out.is_absolute() or any(work.is_relative_to(path) for path in (ROOT, origin, data, invalid)):
        parser.error("use a new absolute --out outside the repository, SDK and inputs")
    work.mkdir(parents=True, exist_ok=False)
    inputs = stage(work, origin, data, invalid)
    run = embed.Run(work, vs_root=args.vs_root)
    run("compiler", "cl")
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    tools = {name: digest(Path(shutil.which(name, path=run.env["PATH"])))
             for name in ("cl", "link", "cmake", "ctest", "ninja")}
    tools["windows_sdk"] = run.env["WINDOWSSDKVERSION"]
    installed = install(run, inputs)
    summary = {"inputs": digest(work / "inputs.json"), "install": digest(work / "install.json"),
               "incremental": digest(work / "incremental.json"),
               "texture_port": digest(work / "incremental-texture_port.json"),
               "owner_read": digest(work / "incremental-owner_read.json"),
               "toolchain": digest(work / "toolchain.json"), "tools": tools}
    check_core(run)
    hidden = [ROOT, origin, data, invalid]
    for name in ("P", "source", "provider"):
        hidden.extend((work / name, work / ("retired-" + name)))
    tests = {}
    for profile in ("dev", "ship"):
        report = build_apps(run, profile, hidden)
        tests[profile] = deploy(run, profile, data, invalid, report)
        summary[profile] = report
    require(inventory(work / "SDK Q") == installed, "SDK changed during consumer builds")
    require(inventory(work / "retired-source") == inputs["provider"]
            and inventory(work / "app") == inputs["application"], "source changed during builds")
    retire(work, "app", "SDK Q", "core", "dev", "ship")
    (work / "deploy").rename(work / "run")
    failures = {}
    for profile in ("dev", "ship"):
        try:
            execute(run, profile, tests[profile], summary[profile])
        except RuntimeError as error:
            # Deployed profiles are independent. Preserve both observations
            # when an application fails and never issue a success receipt.
            failures[profile] = str(error)
    require(digest(data / "argv.json") == inputs["data"] and digest(invalid / "argv.json") == inputs["invalid"],
            "case manifests changed")
    summary["commands"] = digest(work / "commands.jsonl")
    summary["logs"] = inventory(work / "logs")
    if failures:
        write(work / "failures.json", {**summary, "errors": failures})
        raise RuntimeError(f"application failure in {', '.join(failures)}, see {work / 'failures.json'}")
    publish_sdk(work, installed, summary)
    print("Installed Resources applications passed twice per profile. See", work / "summary.json")


if __name__ == "__main__":
    main()
