"""Build Windows x64 update SDKs and link consumers without running them.

Use --sdk <LBTRACE-01 SDK> --out <new directory> to reuse Graphics and replace
World, Resources and Trace. Keep the original sdk.json and inputs.json beside
the 01 SDK. Add --apps to link all three profiles or use --from-sdk <prior out>/sdk
--apps --out <new directory> to link separately.
"""
import argparse
import importlib.util
from pathlib import Path
import shutil


HERE = Path(__file__).resolve().parent
DRIVER = HERE.parent / "windows_sdk.py"
SPEC = importlib.util.spec_from_file_location("trace_windows", DRIVER)
trace = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(trace)
gfx, ROOT, require = trace.gfx, trace.ROOT, trace.require
read, write, digest, inventory = trace.read, trace.write, trace.digest, trace.inventory
WORLD, RESOURCES = Path("engine/scene/library"), Path("engine/asset/library")
SCENE, ASSETS = Path("engine/bridges/scene"), Path("engine/bridges/resources")
BRIDGE, SESSION = trace.BRIDGE, trace.SESSION
REUSE = ("runtime", "modules", "dev", "ship", "graphics")
WORLD_UNITS = {SCENE / "world_service.cpp", SCENE / "world_draw.cpp",
               *(WORLD / "src" / (n + ".cpp") for n in ("world", "world_prefab", "world_commit"))}
UPDATE = WORLD / "src/world_update.cpp"
LINK = ASSETS / "world_resources.cpp"
RESOURCE_UNITS = {LINK, ASSETS / "resource_service.cpp", *(RESOURCES / "src" / (n + ".cpp") for n in (
    "resources", "catalog_json", "catalog_assets", "catalog_graph", "delivery", "pack", "block", "residency",
    "requests", "changes", "change_plan", "candidate", "batches", "retired", "texture_port"))}
TRACE_UNITS = {*(BRIDGE / (n + ".cpp") for n in ("copy", "history", "region")),
               *(SESSION / (n + ".cpp") for n in ("inputs", "controller", "request", "response", "channel"))}


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--sdk", type=Path)
    mode.add_argument("--from-sdk", type=Path)
    parser.add_argument("--apps", action="store_true")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--jobs", type=int, choices=range(1, 7), default=1)
    args = parser.parse_args()
    if args.from_sdk and not args.apps:
        parser.error("--from-sdk requires --apps")
    origin, work = (args.sdk or args.from_sdk).resolve(), args.out.resolve()
    if not origin.is_dir() or not (origin.parent / "sdk.json").is_file():
        parser.error("expected an installed SDK directory with a sibling sdk.json")
    if not args.out.is_absolute() or work.exists() or any(work.is_relative_to(p) for p in (ROOT, origin)):
        parser.error("--out must be a new absolute directory outside the checkout and input SDK")
    return args, origin, work


def stage(source):
    files = WORLD_UNITS | RESOURCE_UNITS | TRACE_UNITS | {
        UPDATE, SESSION / "trace_internal.hpp", RESOURCES.parent / "private/sha256.hpp"}
    for folder, name in ((WORLD, "World"), (RESOURCES, "Resources"), (BRIDGE, "Trace")):
        files.update((folder / "CMakeLists.txt", folder / f"Nova{name}Config.cmake.in"))
    for folder in (WORLD, RESOURCES, BRIDGE, gfx.FOUNDATION):
        files.update(p.relative_to(ROOT) for p in (ROOT / folder).rglob("*.hpp") if "tests" not in p.parts)
    return gfx.snapshot(source, files)


def check_cpu(prefix, name, updates):
    world = name == "World"
    headers = {"world", "world_draw", "world_resources", "world_prefab"} if world else {
        "resources", "resources_change", "world_resources_bridge"}
    if updates:
        headers.add("world_update" if world else "world_update_bridge")
    base = f"lib/cmake/Nova{name}/Nova"
    expected = {f"include/nova/{h}.hpp" for h in headers}
    expected.update((f"lib/nova_{name.lower()}.lib", base + name + "Config.cmake", base + name + "ConfigVersion.cmake"))
    if not world:
        expected.add("lib/nova_world_resources.lib")
    for export in ((name,) if world else (name, "WorldResources")):
        expected.update(base + export + "Targets" + suffix for suffix in (".cmake", "-release.cmake"))
    files = inventory(prefix)
    require(files.keys() == expected, f"{prefix}: unexpected files {files.keys() ^ expected}")
    config = (prefix / (base + name + "Config.cmake")).read_text(encoding="utf-8").replace('"', "")
    value = "ON" if updates else "OFF"
    require(f"set(Nova{name}_UPDATES {value})" in config, f"{prefix}: wrong updates profile")
    return files


def check_packages(sdk):
    require({p.name for p in sdk.iterdir()} == {*REUSE, "world", "resources", "trace", "updates"},
            "unexpected SDK components")
    require({p.name for p in (sdk / "updates").iterdir()} == {"world", "resources"}, "unexpected updates packages")
    for name, tags in (("Graphics", trace.TAGS), ("Trace", ("dev", "fault"))):
        folder = sdk / name.lower()
        require({p.name for p in folder.iterdir()} == set(tags), f"unexpected {name} profiles")
        for tag in tags:
            trace.check_package(folder / tag, name, tag)
    for root in (sdk, sdk / "updates"):
        for name in ("World", "Resources"):
            check_cpu(root / name.lower(), name, root != sdk)


def check_symbols(run, sdk):
    for tag in ("dev", "ship"):
        cpu = sdk if tag == "ship" else sdk / "updates"
        for library, names in (("world", ("@FieldExchange@detail@world@nova",)),
                               ("world_resources", ("?QueueUpdate@resources@nova", "?CollectUpdate@resources@nova"))):
            package = "world" if library == "world" else "resources"
            archive = cpu / package / f"lib/nova_{library}.lib"
            symbols = run(f"{tag}-{library}-symbols", "dumpbin", "/linkermember:1", archive)
            for name in names:
                require((name in symbols) == (tag == "dev"), f"{archive}: unexpected symbol profile for {name}")
    for tag in ("dev", "fault"):
        archive = sdk / "trace" / tag / "lib/nova_trace.lib"
        symbols = run(f"trace-{tag}-symbols", "dumpbin", "/linkermember:1", archive)
        require("?ExchangeProject@trace@nova" in symbols, f"{archive}: missing ExchangeProject")


def graphics_roots(sdk, tag):
    cpu = sdk if tag == "ship" else sdk / "updates"
    return [sdk / "graphics" / tag, sdk / "runtime", cpu / "world", cpu / "resources"]


def flags(tag):
    return [*trace.flags(tag), "-DNOVA_WORLD_UPDATES=" + ("OFF" if tag == "ship" else "ON")]


def cpu_configure(run, label, project, build, roots, updates, shipping, error=None):
    options = ["-DNOVA_WORLD_UPDATES=" + ("ON" if updates else "OFF"),
               "-DNOVA_SHIPPING=" + ("ON" if shipping else "OFF"), "-DCMAKE_COMPILE_WARNING_AS_ERROR=ON"]
    if project == run.work / "source" / RESOURCES:
        options.extend(("-DNOVA_RESOURCES_WORLD=ON",
                        f"-DNovaWorld_DIR:PATH={roots[-1].as_posix()}/lib/cmake/NovaWorld"))
    run(label, "cmake", "-S", project, "-B", build, *gfx.lifetime.OPTIONS, *gfx.lifetime.search_paths(*roots),
        f"-DCMAKE_PROJECT_INCLUDE={(run.work / 'records.cmake').as_posix()}", *options, expected_error=error)
    if error:
        require(not (build / "build.ninja").exists(), f"{label}: generated a rejected configuration")


def build_package(run, name, tag, path):
    work, source, sdk = run.work, run.work / "source", run.work / "upstream"
    updates = tag != "ship"
    label = path.replace("/", "-")
    build = work / label
    if name == "Trace":
        project, units = source / BRIDGE, TRACE_UNITS
        private = (project, source / SESSION)
        roots = graphics_roots(sdk, tag)
        if tag == "dev":
            gfx.configure(run, "reject-trace-without-observer", project, build, roots, *flags("ship"),
                          error="NovaTrace requires explicit development graphics")
            gfx.configure(run, "reject-graphics-profile", project, build, roots, *flags("fault"),
                          error="Graphics SDK profile mismatch")
        gfx.configure(run, label + "-configure", project, build, roots, *flags(tag))
    else:
        roots = [sdk / "runtime"]
        if name == "World":
            project, units = source / WORLD, WORLD_UNITS | ({UPDATE} if updates else set())
            private = (project, source / SCENE, source / gfx.FOUNDATION)
        else:
            project, units = source / RESOURCES, RESOURCE_UNITS
            private = (project, source / ASSETS, source / "engine/asset/private", source / gfx.FOUNDATION)
            roots.append((sdk / "updates" if updates else sdk) / "world")
        if not updates:
            cpu_configure(run, "reject-shipping-" + label, project, build, roots, True, True,
                          error="NOVA_WORLD_UPDATES requires NOVA_SHIPPING=OFF")
        elif name == "Resources":
            cpu_configure(run, "reject-mixed-world", project, build, [roots[0], sdk / "world"], True, False,
                          error="NovaWorld NOVA_WORLD_UPDATES mismatch")
        cpu_configure(run, label + "-configure", project, build, roots, updates, not updates)
    used, commands = gfx.compile_checked(run, label, build, *private, *(root / "include" for root in roots))
    expected = {source / p for p in units}
    require(used.keys() == expected, f"{label}: unexpected sources {used.keys() ^ expected}")
    for item in commands:
        command = item["command"]
        unit = (Path(item["directory"]) / item["file"]).resolve()
        require({"/WX", "-WX"}.intersection(command.split()), f"{label}: warnings not treated as errors in {unit}")
        active = updates and (name != "Resources" or unit == source / LINK)
        require(("NOVA_WORLD_UPDATES=1" in command) == active, f"{label}: wrong updates flag for {unit}")
        if name == "Trace":
            require("NOVA_GRAPHICS_TRACE=1" in command and "NOVA_SHIPPING=0" in command and
                    ("NOVA_GRAPHICS_TESTS=1" in command) == (tag == "fault"), f"{label}: wrong observer profile")
    if name == "Trace":
        require(roots[0] / "include/nova/graphics_trace.hpp" in set().union(*used.values()),
                f"{label}: missing installed observer")
    elif name == "Resources":
        for header in (roots[1] / "include/nova/world_update.hpp", project / "public/nova/world_update_bridge.hpp"):
            require((header in used[source / LINK]) == updates, f"{label}: unexpected bridge dependency: {header}")
    prefix = sdk / path
    original = work / ("install-" + label)
    run(label + "-install", "cmake", "--install", build, "--prefix", original)
    prefix.parent.mkdir(exist_ok=True)
    original.rename(prefix)
    files = trace.check_package(prefix, name, tag) if name == "Trace" else check_cpu(prefix, name, updates)
    for file, sha in files.items():
        if file.endswith((".lib", ".hpp")):
            folder = build if file.endswith(".lib") else project / "public/nova"
            require(digest(folder / Path(file).name) == sha, f"{label}: installed file changed: {file}")
    build.rename(work / ("retired-" + label))
    return {"files": files, "units": len(used)}


def install(run, origin, inputs):
    work = run.work
    source, staging = work / "source", work / "upstream"
    inputs["provider"] = stage(source)
    receipt = origin.parent / "inputs.json"
    inputs["upstream_inputs"] = digest(receipt)
    prior = read(receipt)
    require(prior["provider"][gfx.PORT.as_posix()] == inputs["provider"][gfx.PORT.as_posix()],
            "installed Graphics and current Resources disagree about texture_port.hpp")
    write(work / "inputs.json", inputs)
    for name in REUSE:
        shutil.copytree(origin / name, staging / name)
    expected = {p: v for p, v in inputs["sdk"].items() if p.split("/")[0] in REUSE}
    require(inventory(staging) == expected, "reused packages changed during copy")
    result = {}
    for name, tag, path in (("World", "ship", "world"), ("Resources", "ship", "resources"),
                            ("World", "dev", "updates/world"), ("Resources", "dev", "updates/resources"),
                            ("Trace", "dev", "trace/dev"), ("Trace", "fault", "trace/fault")):
        record = build_package(run, name, tag, path)
        result[path.replace("/", "-")] = record
        for relative, sha in record["files"].items():
            expected[path + "/" + relative] = sha
            if name != "Trace" and relative.startswith("include/") and "world_update" not in relative:
                require(sha == inputs["sdk"][name.lower() + "/" + relative], f"Graphics header drift: {relative}")
    require(inventory(source) == inputs["provider"] and digest(receipt) == inputs["upstream_inputs"],
            "provider inputs changed")
    source.rename(work / "retired-source")
    staging.rename(work / "sdk")
    require(inventory(work / "sdk") == expected, "SDK changed during relocation")
    return result


def applications(run):
    work, sdk = run.work, run.work / "sdk"
    app = HERE.parent.relative_to(ROOT)
    files = {app / name for name in ("CMakeLists.txt", "app.hpp", "app.cpp", "frame.cpp",
                                      "scene.cpp", "hud.cpp", "native.cpp")}
    files.update(app.parent / "resources/project" / name for name in ("io.cpp", "io.hpp"))
    # No update sources or headers are available to the shipping build.
    ordinary = gfx.snapshot(work / "shipping", files)
    write(work / "shipping.json", ordinary)
    updates = app / "updates"
    files.update(updates / name for name in ("game.hpp", "game.cpp", "placement.cpp", "sprite.cpp",
                                            "observations.cpp", "proof.cpp"))
    inputs = gfx.snapshot(work / "app", files)
    require(ordinary.items() <= inputs.items(), "application source drift between profiles")
    write(work / "application.json", inputs)
    results = {}
    for tag in trace.TAGS:
        dev = tag != "ship"
        project = work / ("app" if dev else "shipping")
        label, build = "suite-" + tag, work / ("build-" + tag)
        graphics, observer = graphics_roots(sdk, tag), sdk / "trace" / tag
        roots = [observer, *graphics] if dev else graphics
        gfx.configure(run, label + "-configure", project / app, build, roots, *flags(tag),
                      "-DNOVA_TRACE_UPDATES=" + ("ON" if dev else "OFF"))
        units, commands = gfx.compile_checked(run, label, build, project, *(p / "include" for p in roots))
        expected = {project / p for p in files if p.suffix == ".cpp" and (dev or p.parent != updates)}
        require(units.keys() == expected, f"{label}: unexpected sources {units.keys() ^ expected}")
        for row in commands:
            for macro, enabled in (("GRAPHICS_TESTS", tag == "fault"), ("GRAPHICS_TRACE", dev),
                                   ("WORLD_UPDATES", dev), ("TRACE_UPDATES", dev), ("SHIPPING", not dev)):
                require((f"NOVA_{macro}=1" in row["command"]) == enabled, f"{label}: wrong {macro} profile")
        used = set().union(*units.values())
        require(graphics[0] / gfx.HEADER in used, f"{label}: missing installed Graphics")
        for path in (observer / "include/nova/trace_session.hpp", sdk / "updates/world/include/nova/world_update.hpp",
                     sdk / "updates/resources/include/nova/world_update_bridge.hpp", project / updates / "game.hpp"):
            require((path in used) == dev, f"{label}: unexpected dependency state for {path}")
        results[tag] = gfx.verify_links(run, label, build, graphics, trace.APP, tag)
        cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
        mapped = (build / (trace.APP + ".map")).read_text(encoding="utf-8", errors="replace")
        require(("nova_trace:" in mapped) == dev, f"{label}: wrong Trace linkage")
        if dev:
            require(f"NovaTrace_DIR:PATH={observer.as_posix()}/lib/cmake/NovaTrace" in cache.splitlines(),
                    f"{label}: imported another Trace install")
        else:
            require("NovaTrace_DIR:" not in cache, "shipping imported Trace")
        links = gfx.embed.normalized((work / "logs" / (label + "-commands.log")).read_text(errors="replace"))
        for root in roots:
            for archive in (root / "lib").glob("*.lib"):
                require(gfx.embed.normalized(str(archive)) in links, f"{label}: missing link to {archive}")
    require(inventory(work / "app") == inputs and inventory(work / "shipping") == ordinary and
            all(digest(ROOT / p) == v for p, v in inputs.items()),
            "application inputs changed")
    return results


def main():
    args, origin, work = arguments()
    manifest = origin.parent / "sdk.json"
    upstream = read(manifest)
    require(inventory(origin) == upstream, "SDK differs from sdk.json")
    require(upstream.get("runtime/include/nova/frame.hpp") == digest(ROOT / "engine/library/public/nova/frame.hpp"),
            "stale Runtime SDK")
    if args.sdk:
        trace.check_packages(origin)
    else:
        check_packages(origin)
    work.mkdir(parents=True)
    run = trace.BuildRun(work, args.jobs, vs_root=args.vs_root)
    records = work / "records.cmake"
    records.write_text('string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n',
                       encoding="utf-8")
    scripts = [Path(__file__).resolve(), DRIVER, trace.DRIVER, gfx.HELPER, Path(gfx.lifetime.__file__),
               Path(gfx.embed.__file__)]
    inputs = {"jobs": args.jobs, "scripts": {p.relative_to(ROOT).as_posix(): digest(p) for p in scripts},
              "records": digest(records), "sdk": upstream, "manifest": digest(manifest)}
    result = {"mode": "D3D12", "executed": False, "jobs": args.jobs, "toolchain": digest(work / "toolchain.json")}
    sdk = work / "sdk"
    if args.sdk:
        result["provider"] = install(run, origin, inputs)
    else:
        shutil.copytree(origin, sdk)
        require(inventory(sdk) == upstream, "copy differs from SDK")
        write(work / "inputs.json", inputs)
    check_packages(sdk)
    check_symbols(run, sdk)
    installed = inventory(sdk)
    if args.apps:
        result["apps"] = applications(run)
        result["application"] = digest(work / "application.json")
        result["shipping"] = digest(work / "shipping.json")
    require(inventory(sdk) == installed and inventory(origin) == upstream and digest(manifest) == inputs["manifest"],
            "SDK changed during verification")
    require(digest(records) == inputs["records"] and read(work / "inputs.json") == inputs, "input record changed")
    for group in ("provider", "scripts"):
        for name, sha in inputs.get(group, {}).items():
            require(digest(ROOT / name) == sha, f"changed input: {name}")
    write(work / "sdk.json", installed)
    result.update(inputs=digest(work / "inputs.json"), sdk=digest(work / "sdk.json"),
                  commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", result)
    print("Windows update profiles built without execution", work / "summary.json")


if __name__ == "__main__":
    main()
