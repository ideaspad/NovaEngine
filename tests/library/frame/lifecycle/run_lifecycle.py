"""Build the LBFRAME-03 application and service sample against a relocated Windows SDK."""

import argparse
import importlib.util
import json
from pathlib import Path
import shutil


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--vs-root", type=Path, help="Absolute VS 2022 installation path if absent from vswhere")
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    root = source.parents[3]
    output = args.out.resolve()
    origin = args.sdk.resolve()
    if output.is_relative_to(root) or output.is_relative_to(origin):
        parser.error("--out must be outside both the repository and the original SDK")
    helper = root / "tests/library/embed/run_isolated.py"
    spec = importlib.util.spec_from_file_location("embed", helper)
    embed = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(embed)
    output.mkdir(parents=True, exist_ok=False)
    sdk = output / "sdk"
    build = output / "build"
    app = output / "app"
    extension = output / "extension"
    shutil.copytree(origin, sdk)
    inputs = {
        source / name: app / name for name in ("main.cpp", "throwing.cpp", "CMakeLists.txt")
    }
    inputs[root / "tests/library/embed/contract/events.hpp"] = app / "events.hpp"
    inputs[root / "tests/library/modules/services/fixture.hpp"] = app / "fixture.hpp"
    for name in ("public/nova/services.hpp", "services.cpp"):
        inputs[root / "engine/extension" / name] = extension / name
    for path, destination in inputs.items():
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, destination)
    hashes = {path.relative_to(root).as_posix(): embed.digest(copy) for path, copy in inputs.items()}
    for path in (Path(__file__).resolve(), helper):
        hashes[path.relative_to(root).as_posix()] = embed.digest(path)
    embed.write_json(output / "inputs.json", {"files": hashes, "sdk": embed.inventory(sdk)})
    run = embed.Run(output, vs_root=args.vs_root)
    run("configure", "cmake", "-S", app, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DNovaRuntime_DIR={(sdk / 'lib/cmake/NovaRuntime').as_posix()}",
        f"-DNOVA_EXTENSION={extension.as_posix()}", f"-DNOVA_FIXTURES={app.as_posix()}")
    run("compile", "cmake", "--build", build, "--parallel", "2", "--verbose")
    units = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    embed.require({Path(unit["file"]).name for unit in units} == {"main.cpp", "services.cpp", "throwing.cpp"},
                  "unexpected translation units")
    for unit in units:
        command = unit["command"]
        private = Path(unit["file"]).name == "throwing.cpp"
        embed.require(("/EHsc" in command) == private and ("/EHs-c-" in command) != private,
                      f"exception policy drift: {command}")
    commands = run("commands", "ninja", "-C", build, "-t", "commands")
    deps = run("deps", "ninja", "-C", build, "-t", "deps")
    for hidden in (root, origin):
        embed.require(embed.normalized(str(hidden)) + "/" not in embed.normalized(commands + deps),
                      f"undeclared source dependency: {hidden}")
    executable = build / "nova_lifecycle.exe"
    imports = run("imports", "dumpbin", "/dependents", executable)
    symbols = (build / "lifecycle.map").read_text(encoding="utf-8", errors="replace")
    for name in ("ServiceSet", "RunPrivateUpdate", "QueryFailures", "EndFrame"):
        embed.require(name in symbols, f"missing implementation: {name}")
    for name in ("CoreCLR", "Runtime2D", "Renderer2D", "OpenGL32", "D3D12", "USER32"):
        embed.require(name.lower() not in (imports + symbols).lower(), f"unexpected dependency: {name}")
    result = run("ctest", "ctest", "--test-dir", build, "--no-tests=error", "-V")
    embed.require("Test #1: nova_lifecycle" in result and "100% tests passed" in result, "missing lifecycle test")
    embed.write_json(output / "summary.json", {"ctest": "1/1", "executable": embed.digest(executable),
                                               "map": embed.digest(build / "lifecycle.map"),
                                               "sdk": embed.digest(sdk / "lib/nova_runtime.lib")})


if __name__ == "__main__":
    main()
