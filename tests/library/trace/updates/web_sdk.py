"""Build the Web update SDK and link isolated consumers without executing them.

--sdk takes the relocated Trace 01 SDK. Add --apps to also build the applications,
or use --from-sdk <producer>/sdk --apps in a separate --out. Tool arguments are
the same as for ../web_sdk.py. --jobs selects 1 to 6 jobs per build (default 1).
"""

from copy import copy
import importlib.util
from pathlib import Path
import shutil


HERE = Path(__file__).resolve().parent


def load_driver(name):
    spec = importlib.util.spec_from_file_location(name, HERE.parent / "web_sdk.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


TRACE = load_driver("trace_web")
UPDATES = load_driver("trace_updates_web")
TRACE.__doc__ = __doc__
parse = TRACE.parse
gfx = TRACE.graphics
read, write, digest, inventory = TRACE.read, TRACE.write, TRACE.digest, TRACE.inventory
require, ROOT = TRACE.require, TRACE.ROOT
WORLD, RESOURCES = Path("engine/scene/library"), Path("engine/asset/library")
SCENE, ASSETS = Path("engine/bridges/scene"), Path("engine/bridges/resources")
UPDATE = WORLD / "src/world_update.cpp"
LINK = ASSETS / "world_resources.cpp"
REUSE = {"runtime", "services", "dev", "shipping", "graphics"}
WORLD_UNITS = {SCENE / "world_service.cpp", SCENE / "world_draw.cpp",
               *(WORLD / "src" / (name + ".cpp") for name in ("world", "world_commit", "world_prefab"))}
RESOURCE_UNITS = {LINK, ASSETS / "resource_service.cpp", *(RESOURCES / "src" / (name + ".cpp") for name in (
    "resources", "catalog_json", "catalog_assets", "catalog_graph", "delivery", "pack", "block", "residency",
    "requests", "changes", "change_plan", "candidate", "batches", "retired", "texture_port"))}
GAME = HERE.relative_to(ROOT)
GAME_SOURCES = {GAME / f"{unit}.cpp" for unit in ("game", "placement", "sprite", "observations", "proof")}
# Use separate instances of the original link verifier, each with its exact unit list.
UPDATES.APP_SOURCES = TRACE.APP_SOURCES | GAME_SOURCES
APPLICATION = TRACE.APP_FILES | GAME_SOURCES | {GAME / "game.hpp"}


class UpdateSDK:
    """Select the two opt-in prefixes for the existing Trace build and link checks."""

    def __init__(self, sdk):
        self.sdk = sdk

    def __truediv__(self, name):
        return (self.sdk / "updates" if name in ("world", "resources") else self.sdk) / name


def check_cpu(prefix, package, updates, build=None):
    world = package == "world"
    name = package.title()
    headers = {"world", "world_draw", "world_prefab", "world_resources"} if world else {
        "resources", "resources_change", "world_resources_bridge"}
    if updates:
        headers.add("world_update" if world else "world_update_bridge")
    archives = ["libnova_world.a"] if world else ["libnova_resources.a", "libnova_world_resources.a"]
    cmake = f"lib/cmake/Nova{name}/Nova"
    expected = {f"include/nova/{stem}.hpp" for stem in headers} | {"lib/" + lib for lib in archives}
    expected.update(cmake + name + suffix + ".cmake" for suffix in ("Config", "ConfigVersion"))
    for target in ([name] if world else [name, "WorldResources"]):
        expected.update(cmake + target + suffix + ".cmake" for suffix in ("Targets", "Targets-release"))
    files = inventory(prefix)
    require(files.keys() == expected, f"{prefix}: unexpected files {files.keys() ^ expected}")
    for stem in headers:
        header = f"nova/{stem}.hpp"
        require(files["include/" + header] == digest(ROOT / (WORLD if world else RESOURCES) / "public" / header),
                f"{prefix}: stale {header}")
    config = (prefix / (cmake + name + "Config.cmake")).read_text(encoding="utf-8").replace('"', "")
    flag = "ON" if updates else "OFF"
    require(f"set(Nova{name}_UPDATES {flag})" in config, f"{prefix}: updates profile mismatch")
    if build:
        for archive in archives:
            require(files["lib/" + archive] == digest(build / archive), f"{prefix}: changed {archive}")
    return files


def check_packages(sdk, full=True):
    expected = REUSE | {"trace", "world", "resources"} | ({"updates"} if full else set())
    require({p.name for p in sdk.iterdir()} == expected, "unexpected SDK components")
    packages = {}
    for name, tags in (("graphics", TRACE.PROFILES), ("trace", ("dev", "fault"))):
        require({p.name for p in (sdk / name).iterdir()} == set(tags), f"unexpected {name} profiles")
        # Trace 01 has an earlier trace_session.hpp. Only Graphics is reused.
        if name == "graphics" or full:
            packages[name] = {tag: TRACE.check_package(sdk, name, tag) for tag in tags}
    for package, header, source in (("runtime", "frame.hpp", Path("engine/library")),
                                    ("world", "world.hpp", WORLD), ("resources", "resources_change.hpp", RESOURCES)):
        require(digest(sdk / package / "include/nova" / header) == digest(ROOT / source / "public/nova" / header),
                f"stale SDK header: {header}")
    if full:
        require({p.name for p in (sdk / "updates").iterdir()} == {"world", "resources"}, "wrong updates packages")
        for root in (sdk, sdk / "updates"):
            for package in ("world", "resources"):
                check_cpu(root / package, package, root != sdk)
    return packages


def copy_sdk(source, staging, full):
    receipt = source.with_name(source.name + ".json")
    manifest = read(receipt)
    require(inventory(source) == manifest, "SDK differs from published manifest")
    require(not any(p.endswith((".lib", ".exe", ".dll")) for p in manifest), "expected a Web SDK")
    check_packages(source, full)
    if full:
        shutil.copytree(source, staging)
        expected = manifest
    else:
        for name in sorted(REUSE):
            shutil.copytree(source / name, staging / name)
        expected = {k: v for k, v in manifest.items() if k.split("/")[0] in REUSE}
    require(inventory(staging) == expected, "SDK changed during copy")
    return manifest


def check_prefixes(deps, sdk, updates):
    chosen, other = (sdk / "updates", sdk) if updates else (sdk, sdk / "updates")
    for name in ("world", "resources"):
        header = f"{name}/include/nova/{name}.hpp"
        require((chosen / header).as_posix() in deps, f"missing {chosen / header}")
        require((other / name / "include").as_posix() + "/" not in deps, f"mixed {name} prefixes")


def stage_provider(work):
    files = WORLD_UNITS | RESOURCE_UNITS | {UPDATE, RESOURCES.parent / "private/sha256.hpp"}
    for folder, name in ((WORLD, "World"), (RESOURCES, "Resources")):
        files.update((folder / "CMakeLists.txt", folder / f"Nova{name}Config.cmake.in"))
    for folder in (WORLD, RESOURCES, Path("engine/foundation")):
        files.update(p.relative_to(ROOT) for p in (ROOT / folder).rglob("*.hpp") if "tests" not in p.parts)
    return gfx.stage(work / "provider", files) | gfx.stage(work / "bridge", TRACE.TRACE_FILES)


def check_units(build, source, expected, updates):
    units = read(build / "compile_commands.json")
    paths = {Path(unit["file"]).relative_to(source) for unit in units}
    require(paths == expected and len(units) == len(paths), f"{build}: unexpected units {paths ^ expected}")
    for unit in units:
        path = Path(unit["file"]).relative_to(source)
        active = updates and (path not in RESOURCE_UNITS or path == LINK)
        cmd = unit["command"]
        require(("-DNOVA_WORLD_UPDATES=1" in cmd) == active, f"{build}: wrong World profile for {path}")
        require("-fno-rtti" in cmd and "-fno-exceptions" in cmd, f"{build}: exception or RTTI policy")
    return sorted(p.as_posix() for p in paths)


def cpu_install(tools, staging, package, updates, nm):
    world = package == "world"
    source = tools.root / "provider"
    project = source / (WORLD if world else RESOURCES)
    parent = staging / "updates" if updates else staging
    label = ("updates-" if updates else "") + package
    build = tools.root / ("build-" + label)
    dependencies = {"NovaRuntime": staging / "runtime"}
    flags = []
    if not world:
        dependencies["NovaWorld"] = parent / "world"
        flags.append("-DNOVA_RESOURCES_WORLD=ON")
    if not updates:
        gfx.reject(tools, label, "NOVA_WORLD_UPDATES requires NOVA_SHIPPING=OFF", project, dependencies,
                   *flags, "-DNOVA_WORLD_UPDATES=ON", "-DNOVA_SHIPPING=ON")
    elif not world:
        wrong = dict(dependencies, NovaWorld=staging / "world")
        gfx.reject(tools, label, "NOVA_WORLD_UPDATES mismatch", project, wrong,
                   *flags, "-DNOVA_WORLD_UPDATES=ON", "-DNOVA_SHIPPING=OFF")
    flags += ["-DNOVA_WORLD_UPDATES=" + ("ON" if updates else "OFF"),
              "-DNOVA_SHIPPING=" + ("OFF" if updates else "ON")]
    dirs = [f"-D{name}_DIR:PATH={(p / 'lib/cmake' / name).as_posix()}" for name, p in dependencies.items()]
    tools.run(label + "-configure", "cmake", "-S", project, "-B", build, *tools.flags, *dirs, *flags)
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    require(all(option[2:] in cache for option in dirs), f"{label}: wrong installed packages")
    tools.run(label + "-build", "cmake", "--build", build, "--parallel", str(tools.jobs), "--verbose")
    deps = tools.run(label + "-deps", "ninja", "-C", build, "-t", "deps").replace("\\", "/")
    commands = tools.run(label + "-commands", "ninja", "-C", build, "-t", "commands").replace("\\", "/")
    require((ROOT.as_posix() + "/").lower() not in (deps + commands).lower(), f"{label}: checkout dependency")
    expected = (WORLD_UNITS | ({UPDATE} if updates else set())) if world else RESOURCE_UNITS
    units = check_units(build, source, expected, updates)
    if not world:
        require((parent / "world/include/nova/world.hpp").as_posix() in deps and "/world_internal.hpp" not in deps,
                f"{label}: missing installed World or private dependency")
    require(("/nova/world_update.hpp" in deps) == updates, f"{label}: wrong update header selection")
    original = tools.root / ("install-" + label)
    tools.run(label + "-install", "cmake", "--install", build, "--prefix", original)
    parent.mkdir(exist_ok=True)
    prefix = parent / package
    original.rename(prefix)
    files = check_cpu(prefix, package, updates, build)
    target = "world" if world else "world_resources"
    symbols = tools.run(label + "-symbols", nm, "--demangle", "--defined-only", prefix / "lib" / f"libnova_{target}.a")
    if world:
        checks = [f"FieldExchange::{name}(" for name in ("Prepare", "Validate", "Commit", "Reserve", "Collect", "Finish")]
    else:
        checks = ["QueueUpdate(", "CollectUpdate("]
    for entry in checks:
        require((entry in symbols) == updates, f"{label}: wrong symbol profile for {entry}")
    build.rename(tools.root / ("archived-" + label))
    return {"units": units, "files": files}


def profile_tools(tools, profile, *, app=False):
    scoped = copy(tools)
    flag = "OFF" if profile == "ship" else "ON"
    scoped.flags = [*tools.flags, "-DNOVA_WORLD_UPDATES=" + flag]
    if app:
        scoped.flags.append("-DNOVA_TRACE_UPDATES=" + flag)
    return scoped


def produce(tools, stage, inputs, result):
    nm = shutil.which("llvm-nm", path=tools.env["PATH"])
    require(nm, "llvm-nm required")
    result["nm"] = {"path": nm, "sha256": digest(Path(nm))}
    for updates in (False, True):
        for package in ("world", "resources"):
            gfx.check_inputs(inputs)
            label = ("updates-" if updates else "") + package
            result["provider"][label] = cpu_install(tools, stage, package, updates, nm)
    archived = tools.root / "archived-provider"
    (tools.root / "provider").rename(archived)
    source = tools.root / "bridge"
    for tag in ("dev", "fault"):
        gfx.check_inputs(inputs)
        scoped = profile_tools(tools, tag)
        sdk = UpdateSDK(stage)
        label = "trace-" + tag
        if tag == "fault":
            gfx.reject(scoped, label, "Graphics SDK profile mismatch", source / TRACE.TRACE,
                       TRACE.dependencies(sdk, tag, "nova_trace"), "-DNOVA_SHIPPING=OFF",
                       "-DNOVA_GRAPHICS_TRACE=ON", "-DNOVA_GRAPHICS_TESTS=OFF")
        files = TRACE.install(scoped, sdk, "trace", tag, source, nm)
        build = tools.root / ("archived-" + label)
        units = check_units(build, source, TRACE.TRACE_SOURCES, True)
        deps = (tools.logs / (label + "-deps.log")).read_text(encoding="utf-8").replace("\\", "/")
        check_prefixes(deps, stage, True)
        symbols = (tools.logs / (label + "-symbols.log")).read_text(encoding="utf-8")
        require("nova::trace::ExchangeProject(" in symbols, f"{label}: stale project interface")
        result["provider"][label] = {"units": units, "files": files}
    for folder in (TRACE.TRACE, TRACE.SESSION):
        (source / folder).rename(archived / folder)
    require(inventory(archived) == inputs["provider"], "provider changed during build")


def headers(tools, sdk):
    compiler = read(tools.root / "tools.json")["emscripten"]["path"]
    units = {"graphics": ["graphics"], "trace": ["graphics_trace", "trace", "trace_session"],
             "updates": ["world_update", "world_update_bridge"]}
    sources = {}
    for name, group in units.items():
        path = tools.root / (name + ".cpp")
        path.write_text("".join(f"#include <nova/{h}.hpp>\n" for h in group), encoding="utf-8")
        sources[name] = path
    for tag in TRACE.PROFILES:
        active = tag != "ship"
        packages = TRACE.dependencies(UpdateSDK(sdk) if active else sdk, tag, TRACE.TARGET)
        cmd = [compiler, "-fsyntax-only", "-std=c++20", "-fno-exceptions", "-fno-rtti",
               *["-I" + str(path / "include") for path in packages.values()]]
        if active:
            tools.run("header-" + tag, *cmd, "-DNOVA_WORLD_UPDATES=1", sources["trace"], sources["updates"])
        else:
            for name, header in (("trace", "graphics_trace"), ("updates", "world_update")):
                gfx.expect_error(tools, "reject-shipping-" + name, f"'nova/{header}.hpp' file not found",
                                 *cmd, sources[name])
            tools.run("header-" + tag, *cmd, sources["graphics"])


def applications(tools, sdk, inputs, result):
    for tag in TRACE.PROFILES:
        gfx.check_inputs(inputs)
        active = tag != "ship"
        verifier = UPDATES if active else TRACE
        project = tools.root / ("project" if active else "shipping")
        scoped = profile_tools(tools, tag, app=True)
        files, link_map = verifier.application(scoped, UpdateSDK(sdk) if active else sdk, project, tag)
        build = tools.root / ("build-" + tag)
        check_units(build, project, verifier.APP_SOURCES, active)
        for unit in read(build / "compile_commands.json"):
            require(("-DNOVA_TRACE_UPDATES=1" in unit["command"]) == active, f"{tag}: update consumer flag")
        deps = (tools.logs / (tag + "-deps.log")).read_text(encoding="utf-8").replace("\\", "/")
        check_prefixes(deps, sdk, active)
        for header in ("world_update.hpp", "world_update_bridge.hpp", "game.hpp"):
            require(("/" + header in deps) == active, f"{tag}: update dependency {header}")
        mapped = (build / (TRACE.TARGET + ".map")).read_text(encoding="utf-8", errors="replace").replace("\\", "/")
        prefix = sdk / "updates" if active else sdk
        for pkg, lib in (("world", "world"), ("resources", "resources"), ("resources", "world_resources")):
            path = (prefix / pkg / "lib" / f"libnova_{lib}.a").as_posix()
            require(path + "(" in mapped, f"{tag}: missing {path}")
        for symbol in ("ExchangeProject(", "QueueUpdate(", "CollectUpdate("):
            require((symbol in mapped) == active, f"{tag}: wrong link map symbol {symbol}")
        result["applications"][tag] = files
        result["maps"][tag] = link_map
    require(inventory(tools.root / "project") == inputs["application"], "application changed")
    require(inventory(tools.root / "shipping") == inputs["shipping"], "shipping source changed")


def main():
    args = parse()
    work = args.out
    work.mkdir(parents=True)
    upstream = args.sdk or args.from_sdk
    receipt = upstream.with_name(upstream.name + ".json")
    stage, sdk = work / "stage", work / "sdk"
    web = gfx.web
    scripts = (__file__, TRACE.__file__, gfx.__file__, web.__file__, web.shared.__file__,
               web.shared.lifetime.__file__, web.shared.embed.__file__)
    inputs = {"jobs": args.jobs, "manifest": digest(receipt), "sdk": copy_sdk(upstream, stage, bool(args.from_sdk)),
              "scripts": {Path(p).resolve().relative_to(ROOT).as_posix(): digest(Path(p)) for p in scripts}}
    if args.sdk:
        inputs["provider"] = stage_provider(work)
    if args.apps:
        inputs["application"] = gfx.stage(work / "project", APPLICATION)
        inputs["shipping"] = gfx.stage(work / "shipping", TRACE.APP_FILES)
        require(inputs["shipping"].items() <= inputs["application"].items(), "different game source snapshots")
    write(work / "inputs.json", inputs)
    tools = web.WasmBuild(args)
    tools.jobs = args.jobs
    home = work / "home"
    home.mkdir()
    tools.env.update(HOME=str(home), USERPROFILE=str(home), APPDATA=str(home), LOCALAPPDATA=str(home))
    result = {"mode": "WebGL2", "executed": False, "jobs": args.jobs,
              "applications": {}, "maps": {}, "provider": {}}
    expected = {k: v for k, v in inputs["sdk"].items() if args.from_sdk or k.split("/")[0] in REUSE}
    if args.sdk:
        produce(tools, stage, inputs, result)
        for label, package in result["provider"].items():
            prefix = label.replace("-", "/")
            expected.update({f"{prefix}/{name}": sha for name, sha in package["files"].items()})
    stage.rename(sdk)
    require(inventory(sdk) == expected, "relocation changed SDK contents")
    result["installed"] = check_packages(sdk)
    if args.sdk:
        headers(tools, sdk)
    if args.apps:
        applications(tools, sdk, inputs, result)
    gfx.check_inputs(inputs)
    require(inventory(upstream) == inputs["sdk"] and inventory(sdk) == expected, "SDK changed during build")
    require(digest(receipt) == inputs["manifest"] and read(receipt) == inputs["sdk"], "upstream manifest changed")
    pending = work / "sdk.pending"
    write(pending, inventory(sdk))
    result.update(sdk=digest(pending), inputs=digest(work / "inputs.json"), tools=digest(work / "tools.json"),
                  commands=digest(work / "commands.jsonl"), logs=inventory(tools.logs))
    write(work / "results.json", result)
    pending.rename(work / "sdk.json")
    print("Web update SDK ready", sdk, result["sdk"])


if __name__ == "__main__":
    main()
