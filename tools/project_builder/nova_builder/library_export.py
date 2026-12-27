"""Link a single project-owned entry against a verified, relocatable RuntimeCore."""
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

from .library_artifact import inspect_host, inventory
from .library_distribution import DistributionError, verify_sdk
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


def _plan(root, sdk, target, profile, abi):
    plan = plan_project(root, target=target, profile=profile, abi=abi, tools=sdk / "tools")
    project = plan["index"].project
    missing = [name for name in project["modules"] if name != "RuntimeCore"]
    if missing:
        raise CookError("unavailable_modules", target=target, modules=missing)
    if (project["host"] != "custom" or any(project.get(k) for k in
            ("assetRoots", "identityFiles", "groups", "collections", "metadata"))):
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


def _run(work, env, commands, name, command):
    log = work / (name + ".log")
    args = [str(item) for item in command]
    record = {"args": args, "log": log.name, "exit": None}
    commands.append(record)
    try:
        with log.open("xb") as output:
            proc = subprocess.run(args, cwd=work, env=env, stdin=subprocess.DEVNULL,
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


def _web_dependencies(log):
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
        match = re.fullmatch(r".*[/\\]([^/\\]+\.cpp)\.o: #deps (\d+), .+ \(VALID\)", line)
        if not match or match[1] in groups:
            raise CookError("host_inputs", path=str(log), value=line)
        entries = []
        groups[match[1]] = (int(match[2]), entries)
    if any(count != len(items) for count, items in groups.values()):
        raise CookError("host_inputs", path=str(log))
    return {k: items for k, (_, items) in groups.items()}


def _native_dependencies(build, sources):
    groups = {}
    for source in sources:
        report = build / (source.name + ".json")
        data = json.loads(report.read_text(encoding="utf-8-sig"))["Data"]
        if Path(data["Source"]) != source:
            raise CookError("host_inputs", path=str(report))
        groups[source.name] = [source, *(Path(name) for name in data["Includes"])]
    return groups


def _audit(work, prefix, target, compiler, env):
    build = work / "build"
    include = prefix / "include"
    archive = prefix / "lib" / ("nova_runtime.lib" if target == "windows" else "libnova_runtime.a")
    headers = {name: include / "nova" / (name + ".hpp") for name in _HEADERS}
    units = {work / "source/game.cpp": headers["runtime"]}
    for name in _HEADERS:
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
        deps = _web_dependencies(work / "ninja-deps.log")
        tools = compiler.parent.parent
        cache = Path(env.get("EM_CACHE", compiler.parent / "cache")).resolve()
        system = [cache / "sysroot/include", tools / "lib/clang", tools / "emscripten/system/include"]
    if deps.keys() != {source.name for source in units}:
        raise CookError("host_inputs", path="dependencies")
    for source, required in units.items():
        files = {(build / item).resolve(strict=True) for item in deps[source.name]}
        if source not in files or required not in files:
            raise CookError("host_inputs", path=str(source), expected=str(required))
        for item in files - {source, *headers.values()}:
            if not any(item.is_relative_to(path) for path in system):
                raise CookError("host_dependency", path=str(item), source=source.name)
    link_map = (build / "nova_host.map").read_bytes()
    if b"CreateRuntime" not in link_map or b"nova_runtime" not in link_map:
        raise CookError("host_inputs", path="nova_host.map")
    (work / "dependencies.json").write_bytes(canonical({name: list(map(str, paths))
                                                       for name, paths in deps.items()}))


def _compile(work, sdk, target, cmake, ninja, toolchain):
    prefix = sdk / "runtime" / target
    build = work / "build"
    commands = []
    env = _environment()
    tools = {"cmake": cmake, "ninja": ninja}
    configure = [cmake, "-S", work / "source", "-B", build, "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_MAKE_PROGRAM=" + ninja.as_posix(),
                 "-DNovaRuntime_DIR=" + (prefix / "lib/cmake/NovaRuntime").as_posix(),
                 "-DNOVA_TARGET=" + target]
    if toolchain:
        tools["toolchain"] = toolchain
        configure.append("-DCMAKE_TOOLCHAIN_FILE=" + toolchain.as_posix())
    pinned = {name: _hash(path) for name, path in tools.items()}
    _run(work, env, commands, "configure", configure)
    compiler, family, version = _compiler(build)
    tools["compiler"] = compiler
    pinned["compiler"] = _hash(compiler)
    _run(work, env, commands, "build",
         [cmake, "--build", build, "--target", "nova_host", "--parallel", "2", "--verbose"])
    _run(work, env, commands, "ninja-deps", [ninja, "-C", build, "-t", "deps"])
    try:
        _audit(work, prefix, target, compiler, env)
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


def link_host(sdk, root, out, work, *, target, profile, abi, cmake, ninja, toolchain):
    """Build in a fresh work tree. A failed build never replaces an existing application."""
    root, sdk = Path(root).resolve(), Path(sdk).resolve()
    manifest = checked_sdk(sdk)
    plan = _plan(root, sdk, target, profile, abi)
    out = _fresh(out, sdk, root)
    work = _fresh(work, sdk, root)
    if _overlap(work, out):
        raise CookError("output_overlap", path=str(work))
    if (target == "web") != (toolchain is not None):
        raise CookError("invalid_toolchain", target=target, field="toolchain")
    if toolchain is not None:
        if not toolchain.is_file():
            raise CookError("missing_tool", path=str(toolchain))
        toolchain = toolchain.resolve(strict=True)
    cmake, ninja = _executable(cmake), _executable(ninja)
    entry = plan["index"].project["application"]["entry"]
    inputs = {"game.cpp": _read(root, entry, MAX_FILE_BYTES),
              "CMakeLists.txt": (sdk / _TEMPLATE).read_bytes()}
    if (digest(inputs["game.cpp"]) != plan["extra"][entry]
            or digest(inputs["CMakeLists.txt"]) != manifest["files"][_TEMPLATE]):
        raise CookError("source_changed", path=entry)
    work.mkdir(parents=True)
    source = work / "source"
    source.mkdir()
    for name, data in inputs.items():
        (source / name).write_bytes(data)
    tool_id = _compile(work, sdk, target, cmake, ninja, toolchain)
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
        receipt["buildId"] = digest(canonical(receipt))
        (stage / "app.json").write_bytes(canonical(receipt))
        # Re-read data only. Planning again would execute a generator that
        # may have been replaced during the external compiler invocation.
        if checked_sdk(sdk) != manifest:
            raise CookError("source_changed", path="distribution.json")
        stamps = _input_stamps(root, plan, sdk / "tools")
        if (scan_project(root).inputs != plan["index"].inputs
                or _fingerprint(root, plan["extra"]) != plan["extra"]
                or set(source.iterdir()) != {source / name for name in inputs}
                or any(_aliased(source / name) or (source / name).read_bytes() != data
                       for name, data in inputs.items())
                or _fingerprint(sdk / "tools", plan["generators"]) != plan["generators"]
                or stamps != _input_stamps(root, plan, sdk / "tools")):
            raise CookError("source_changed", path=str(root))
        if inspect_host(stage, target=target, build_id=receipt["buildId"]) != receipt:
            raise CookError("candidate_changed", path="app.json")
        _fresh(out, sdk, root)
        stage.rename(out)
    return receipt
