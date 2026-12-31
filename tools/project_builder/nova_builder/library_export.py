"""Link declared project sources against installed Nova libraries."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory

from nova_baker.registry import CookError, MAX_FILE_BYTES, canonical, digest
from nova_baker.source_index import scan_project

from .cmake_work import cmake_work
from .library_artifact import inspect_host, inventory
from .library_distribution import DistributionError, resources_snapshot, verify_sdk
from .library_project import _aliased, _fingerprint, _inside_delivery, _input_stamps, _read, plan_project


_HEADERS = ("runtime", "frame")
_TEMPLATE = "templates/library/host/CMakeLists.txt"


def checked_sdk(root):
    try:
        return verify_sdk(root)
    except DistributionError as error:
        raise CookError(**error.diagnostic) from error


def _overlap(a, b):
    return a.is_relative_to(b) or b.is_relative_to(a)


def writable_output(path, sdk):
    """Check before resolving so a junction cannot silently redirect a write."""
    path = Path(path).absolute()
    chain = (path, *path.parents)
    if ".." in path.parts or any(_aliased(p) for p in chain):
        raise CookError("output_overlap", path=str(path))
    resolved = path.resolve()
    if (_overlap(resolved, Path(sdk).resolve()) or _inside_delivery(resolved)
            or any((p / name).is_file() for p in chain for name in ("app.json", "distribution.json"))):
        raise CookError("output_overlap", path=str(path))
    return resolved


def _fresh(path, sdk, root):
    path = writable_output(path, sdk)
    if _overlap(path, root):
        raise CookError("output_overlap", path=str(path))
    if os.path.lexists(path):
        raise CookError("output_exists", path=str(path))
    return path


def _resources(root, target):
    try:
        return resources_snapshot(root, target)
    except DistributionError as error:
        raise CookError(**error.diagnostic) from error


def _plan(root, sdk, target, profile, abi, resources):
    if target not in ("windows", "web"):
        raise CookError("unsupported_target", target=target)
    plan = plan_project(root, target=target, profile=profile, abi=abi, tools=sdk / "tools")
    project = plan["index"].project
    supported = ["RuntimeCore", "Resources"] if resources else ["RuntimeCore"]
    missing = [name for name in project["modules"] if name not in supported]
    if missing:
        raise CookError("unavailable_modules", target=target, modules=missing)
    if resources and "Resources" not in project["modules"]:
        raise CookError("undeclared_module", field="modules", module="Resources")
    if project["host"] != "custom" or project.get("metadata"):
        raise CookError("unsupported_host", path="nova.project.json", target=target)
    return plan


def _hash(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _executable(name):
    path = shutil.which(str(name))
    if not path:
        raise CookError("missing_tool", path=str(name))
    return Path(path).resolve(strict=True)


def _environment():
    # Keep the developer command prompt's SDK and runtime, discard flags,
    # compiler launchers and package paths injected by an unrelated build.
    hidden = {"CL", "_CL_", "LINK", "_LINK_", "CC", "CXX", "CPPFLAGS", "CFLAGS",
              "CXXFLAGS", "LDFLAGS", "CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH",
              "PYTHONPATH", "PYTHONHOME", "EMCC_CFLAGS", "EMMAKEN_CFLAGS", "EMCC_FORCE_STDLIBS",
              "NOVARUNTIME_ROOT", "NOVARUNTIME_DIR", "DESTDIR", "NINJAFLAGS"}
    return {k: v for k, v in os.environ.items()
            if k.upper() not in hidden and not k.upper().startswith("CMAKE_")}


def _run(work, env, commands, name, command, *, cwd=None):
    log = work / (name + ".log")
    args = [str(item) for item in command]
    record = {"args": args, "log": log.name, "exit": None, "cwd": str(cwd or work)}
    commands.append(record)
    try:
        with log.open("xb") as output:
            proc = subprocess.run(args, cwd=cwd or work, env=env, stdin=subprocess.DEVNULL,
                                  stdout=output, stderr=subprocess.STDOUT, check=False)
        record["exit"] = proc.returncode
    finally:
        (work / "commands.json").write_bytes(canonical(commands))
    if proc.returncode:
        raise CookError("host_" + name, path=str(log), status=proc.returncode)


def _compiler(build):
    matches = list((build / "CMakeFiles").glob("*/CMakeCXXCompiler.cmake"))
    if len(matches) != 1:
        raise CookError("host_inputs", path="CMakeCXXCompiler.cmake")
    data = matches[0].read_text(encoding="utf-8")
    fields = dict(re.findall(r'^set\(CMAKE_CXX_(COMPILER(?:_ID|_VERSION)?) "([^"]+)"\)', data, re.M))
    if fields.keys() != {"COMPILER", "COMPILER_ID", "COMPILER_VERSION"}:
        raise CookError("host_inputs", path=str(matches[0]))
    return Path(fields["COMPILER"]).resolve(strict=True), fields["COMPILER_ID"], fields["COMPILER_VERSION"]


def _web_dependencies(log, build, units):
    # Ninja writes native newlines on Windows. The number of files must match
    # its own count, including the TU on Emscripten.
    groups = {}
    for line in log.read_text(encoding="utf-8-sig").splitlines():
        if not line.strip():
            continue
        if line.startswith("    "):
            if not groups:
                raise CookError("host_inputs", path=str(log))
            entries.append(Path(line[4:]))
            continue
        match = re.fullmatch(r"(.+\.(?:cpp|cc|cxx))\.o: #deps (\d+), .+ \(VALID\)", line)
        if not match or match[1] in groups:
            raise CookError("host_inputs", path=str(log), value=line)
        entries = []
        groups[match[1]] = (int(match[2]), entries)
    if any(count != len(items) for count, items in groups.values()):
        raise CookError("host_inputs", path=str(log))
    result = {}
    for _, items in groups.values():
        sources = {(build / path).resolve() for path in items} & units.keys()
        if len(sources) != 1 or next(iter(sources)) in result:
            raise CookError("host_inputs", path=str(log))
        result[sources.pop()] = items
    return result


def _native_dependencies(build, sources):
    groups = {}
    for source in sources:
        name = source.name
        if source.is_relative_to(build.parent / "source/project"):
            name = digest(source.relative_to(build.parent / "source").as_posix().encode())
        report = build / (name + ".json")
        data = json.loads(report.read_text(encoding="utf-8-sig"))["Data"]
        if Path(data["Source"]) != source:
            raise CookError("host_inputs", path=str(report))
        groups[source] = [source, *(Path(name) for name in data["Includes"])]
    return groups


def _audit(work, prefix, target, compiler, env, sources, resources):
    build = work / "build"
    include = prefix / "include"
    archive = prefix / "lib" / ("nova_runtime.lib" if target == "windows" else "libnova_runtime.a")
    headers = {name: include / "nova" / (name + ".hpp") for name in _HEADERS}
    if resources:
        for name in ("resources", "resources_change"):
            headers[name] = resources / "include/nova" / (name + ".hpp")
    project = {work / "source" / name for name in sources}
    units = {path: None for path in project if path.suffix in (".cc", ".cpp", ".cxx")}
    for name in headers:
        unit = build / ("include_nova_" + name + "_hpp.cpp")
        if unit.read_text(encoding="utf-8") != f"#include <nova/{name}.hpp>\n":
            raise CookError("host_inputs", path=str(unit))
        units[unit] = headers[name]
    inputs = (build / "runtime-inputs.txt").read_text(encoding="utf-8").splitlines()
    if list(map(Path, inputs)) != [include, archive]:
        raise CookError("host_inputs", path="runtime-inputs.txt")
    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    if (len(commands) != len(units) or {Path(cmd["file"]) for cmd in commands} != units.keys()
            or any(Path(cmd["directory"]) != build for cmd in commands)):
        raise CookError("host_inputs", path="compile_commands.json")
    if target == "windows":
        deps = _native_dependencies(build, units)
        system = [Path(p).resolve() for p in env.get("INCLUDE", "").split(os.pathsep) if p]
    else:
        deps = _web_dependencies(work / "ninja-deps.log", build, units)
        tools = compiler.parent.parent
        cache = Path(env.get("EM_CACHE", compiler.parent / "cache")).resolve()
        system = [cache / "sysroot/include", tools / "lib/clang", tools / "emscripten/system/include"]
    if deps.keys() != units.keys():
        raise CookError("host_inputs", path="dependencies")
    consumed = set()
    for source, required in units.items():
        files = {(build / item).resolve(strict=True) for item in deps[source]}
        if source not in files or (required and required not in files):
            raise CookError("host_inputs", path=str(source), expected=str(required))
        if source in project:
            consumed.update(files)
            files -= project
        for item in files - {source, *headers.values()}:
            if not any(item.is_relative_to(path) for path in system):
                raise CookError("host_dependency", path=str(item), source=source.name)
    if headers["runtime"] not in consumed or (resources and headers["resources"] not in consumed):
        raise CookError("host_inputs", path="project", reason="missing module headers")
    # An archive on the link line alone does not establish that a module was
    # linked. Require each entry point and its originating archive together.
    link_map = (build / "nova_host.map").read_text(encoding="utf-8", errors="replace").replace("\\", "/")
    if target == "windows":
        runtime_symbol = r"\?CreateRuntime@nova@@.*\snova_runtime:"
        resource_symbol = r"\?ResourceService@resources@nova@@.*\snova_resources:"
    else:
        runtime_symbol = re.escape(archive.as_posix()) + r"\([^)]+\):\(_ZN4nova13CreateRuntimeE"
        if resources:
            resource_archive = resources / "lib/libnova_resources.a"
            resource_symbol = re.escape(resource_archive.as_posix()) + r"\([^)]+\):\(_ZN4nova9resources15ResourceServiceE"
    if not re.search(runtime_symbol, link_map) or (resources and not re.search(resource_symbol, link_map)):
        raise CookError("host_inputs", path="nova_host.map")
    (work / "dependencies.json").write_bytes(canonical({
        source.relative_to(work).as_posix(): list(map(str, paths)) for source, paths in deps.items()}))


def _compile(work, sdk, target, cmake, ninja, toolchain, sources=("game.cpp",), resources=None,
             profile="development"):
    env = _environment()
    cache = None
    if target == "web" and env.get("EM_CACHE"):
        # Resolve before CMake and Ninja change directories. Both must
        # consume the cache selected by the caller, including relative paths.
        env["EM_CACHE"] = str(Path(env["EM_CACHE"]).resolve())
    if target == "web" and os.name == "nt":
        cache = Path(env.get("EM_CACHE") or toolchain.parent.parent.parent.parent / "cache").resolve()
    with cmake_work(work, cache=cache) as cwd:
        if cache is not None and not str(cache).isascii():
            if not (cache / "sysroot").is_dir():
                raise CookError("host_inputs", path=str(cache))
            shutil.copytree(cache, cwd / "cache", copy_function=shutil.copyfile)
            env["EM_CACHE"] = str(cwd / "cache")
        return _compile_in(work, sdk, target, cmake, ninja, toolchain, sources, resources, profile, env, cwd)


def _compile_in(work, sdk, target, cmake, ninja, toolchain, sources, resources, profile, env, cwd):
    prefix = sdk / "runtime" / target
    build = work / "build"
    commands = []
    tools = {"cmake": cmake, "ninja": ninja}
    configure = [cmake, "-S", work / "source", "-B", build, "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_MAKE_PROGRAM=" + ninja.as_posix(),
                 "-DNovaRuntime_DIR=" + (prefix / "lib/cmake/NovaRuntime").as_posix(),
                 "-DNOVA_TARGET=" + target]
    if resources:
        configure.extend(["-DNOVA_RESOURCES_PREFIX=" + resources.as_posix(),
                          "-DNOVA_RESOURCES_STRIP=" + ("ON" if profile == "shipping" else "OFF")])
    if toolchain:
        tools["toolchain"] = toolchain
        configure.append("-DCMAKE_TOOLCHAIN_FILE=" + toolchain.as_posix())
    pinned = {name: _hash(path) for name, path in tools.items()}
    _run(work, env, commands, "configure", configure, cwd=cwd)
    compiler, family, version = _compiler(build)
    tools["compiler"] = compiler
    pinned["compiler"] = _hash(compiler)
    _run(work, env, commands, "build",
         [cmake, "--build", build, "--target", "nova_host", "--parallel", "2", "--verbose"], cwd=cwd)
    _run(work, env, commands, "ninja-deps", [ninja, "-C", build, "-t", "deps"])
    try:
        _audit(work, prefix, target, compiler, env, sources, resources)
    except CookError:
        raise
    except (KeyError, TypeError, ValueError, OSError) as error:
        raise CookError("host_inputs", path=str(build), reason=str(error)) from error
    if (_compiler(build) != (compiler, family, version)
            or pinned != {name: _hash(path) for name, path in tools.items()}):
        raise CookError("source_changed", path="toolchain")
    record = canonical({"id": family, "version": version, "sha256": pinned})
    (work / "toolchain.json").write_bytes(record)
    return digest(record)


def link_host(sdk, root, out, work, *, target, profile, abi, cmake, ninja, toolchain, resources=None):
    """Build in a fresh work tree. A failed build never replaces an existing application."""
    root, sdk = Path(root).resolve(), Path(sdk).resolve()
    manifest = checked_sdk(sdk)
    plan = _plan(root, sdk, target, profile, abi, resources)
    out = _fresh(out, sdk, root)
    work = _fresh(work, sdk, root)
    if _overlap(work, out):
        raise CookError("output_overlap", path=str(work))
    if resources:
        resources = Path(resources).resolve()
        if any(_overlap(resources, path) for path in (out, work, root, sdk)):
            raise CookError("output_overlap", path=str(resources))
        resource_files = _resources(resources, target)
    if (target == "web") != (toolchain is not None):
        raise CookError("invalid_toolchain", target=target, field="toolchain")
    if toolchain is not None:
        if not toolchain.is_file():
            raise CookError("missing_tool", path=str(toolchain))
        toolchain = toolchain.resolve(strict=True)
    cmake, ninja = _executable(cmake), _executable(ninja)
    sources = {}
    for name in plan["sources"]:
        # Keep paths for relative includes. CMake treats these characters as
        # list separators or generator expressions even in quoted arguments.
        if any(char in name for char in ";$<>\r\n"):
            raise CookError("host_inputs", path=name)
        raw = _read(root, name, MAX_FILE_BYTES)
        if digest(raw) != plan["extra"][name]:
            raise CookError("source_changed", path=name)
        sources["game.cpp" if len(plan["sources"]) == 1 else "project/" + name] = raw
    inputs = {**sources, "CMakeLists.txt": (sdk / _TEMPLATE).read_bytes()}
    if digest(inputs["CMakeLists.txt"]) != manifest["files"][_TEMPLATE]:
        raise CookError("source_changed", path=_TEMPLATE)
    work.mkdir(parents=True)
    source = work / "source"
    source.mkdir()
    for name, data in inputs.items():
        (source / name).parent.mkdir(parents=True, exist_ok=True)
        (source / name).write_bytes(data)
    tool_id = _compile(work, sdk, target, cmake, ninja, toolchain, sources, resources, profile)
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".nova-host-", dir=out.parent) as temp:
        stage = Path(temp) / "app"
        stage.mkdir()
        binaries = ("nova_host.exe",) if target == "windows" else ("nova_host.js", "nova_host.wasm")
        for name in binaries:
            binary = work / "build" / name
            if _aliased(binary) or not binary.is_file():
                raise CookError("host_inputs", path=str(binary))
            shutil.copyfile(binary, stage / name)
        receipt = {"schema": "nova.library.host.v1", "linked": True, "target": target,
                   "profile": profile, "abi": abi, "modules": ["RuntimeCore"], "host": "custom",
                   "contentRevision": None, "planId": plan["buildId"], "sdkSha256": digest(canonical(manifest)),
                   "toolchainSha256": tool_id, "files": inventory(stage, target)}
        if resources:
            receipt.update(schema="nova.library.host.v2", modules=["RuntimeCore", "Resources"],
                           resourcesSha256=digest(canonical(resource_files)))
        receipt["buildId"] = digest(canonical(receipt))
        (stage / "app.json").write_bytes(canonical(receipt))
        # Re-read data only. Planning again would execute a generator that
        # may have been replaced during the external compiler invocation.
        if checked_sdk(sdk) != manifest:
            raise CookError("source_changed", path="distribution.json")
        if resources and _resources(resources, target) != resource_files:
            raise CookError("source_changed", path=str(resources))
        stamps = _input_stamps(root, plan, sdk / "tools")
        expected = {source / name for name in inputs}
        expected |= {parent for file in expected for parent in file.parents if parent.is_relative_to(source)}
        expected.discard(source)
        if (scan_project(root).inputs != plan["index"].inputs
                or _fingerprint(root, plan["extra"]) != plan["extra"]
                or _aliased(source) or any(_aliased(path) for path in expected)
                or set(source.rglob("*")) != expected
                or any((source / name).read_bytes() != data for name, data in inputs.items())
                or _fingerprint(sdk / "tools", plan["generators"]) != plan["generators"]
                or stamps != _input_stamps(root, plan, sdk / "tools")):
            raise CookError("source_changed", path=str(root))
        if inspect_host(stage, target=target, build_id=receipt["buildId"]) != receipt:
            raise CookError("candidate_changed", path="app.json")
        _fresh(out, sdk, root)
        stage.rename(out)
    return receipt
