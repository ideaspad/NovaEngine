"""Run LBMOD-02 on a clean copy with the isolated SDK from LBBASE or LBFRAME."""

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--vs-root", type=Path, help="Absolute VS 2022 installation path if absent from vswhere")
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    root = source.parents[3]
    out = args.out.resolve()
    sdk = out / "sdk"
    extension = out / "extension"
    consumer = out / "consumer"
    build = out / "build"
    if out.is_relative_to(root) or out.is_relative_to(args.sdk.resolve()):
        parser.error("--out must be outside the repository and SDK")
    out.mkdir(parents=True, exist_ok=False)
    shutil.copytree(args.sdk, sdk)
    inputs = [root / "engine/extension/public/nova/services.hpp", root / "engine/extension/services.cpp",
              root / "tests/library/embed/contract/events.hpp"]
    for path in inputs[:2]:
        target = extension / path.relative_to(root / "engine/extension")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    consumer.mkdir()
    shutil.copy2(inputs[2], consumer)
    for name in ("CMakeLists.txt", "main.cpp", "fixture.hpp"):
        inputs.append(source / name)
        shutil.copy2(source / name, consumer)
    inputs.extend([source / "run_services.py", root / "tests/library/embed/run_isolated.py"])

    spec = importlib.util.spec_from_file_location("embed", inputs[-1])
    embed = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(embed)
    run = embed.Run(out, vs_root=args.vs_root)
    run("configure", "cmake", "-S", consumer, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        f"-DNovaRuntime_DIR={(sdk / 'lib/cmake/NovaRuntime').as_posix()}",
        f"-DNOVA_EXTENSION={extension.as_posix()}", f"-DNOVA_EVENTS={consumer.as_posix()}")
    run("compile", "cmake", "--build", build, "--parallel", "2", "--verbose")
    tests = run("ctest", "ctest", "--test-dir", build, "-V", "--no-tests=error")
    embed.require("Test #1: service_consumer" in tests and "100% tests passed" in tests, "CTest discovery")
    imports = run("imports", "dumpbin", "/dependents", build / "service_consumer.exe")
    symbols = (build / "services.map").read_text(encoding="utf-8", errors="replace")
    embed.require("ServiceSet" in symbols and "CreateRuntime@nova" in symbols, "missing linked implementation")
    for name in ("CoreCLR", "Runtime2D", "Renderer2D", "OpenGL32", "D3D12", "USER32"):
        embed.require(name.lower() not in (symbols + imports).lower(), f"unexpected dependency {name}")

    def digest(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    outputs = [build / "service_consumer.exe", build / "nova_services.lib", build / "services.map",
               sdk / "lib/nova_runtime.lib"]
    summary = {"ctest": "1/1", "python": sys.version,
               "inputs": {str(p.relative_to(root)): digest(p) for p in inputs},
               "outputs": {str(p.relative_to(out)): digest(p) for p in outputs}}
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
