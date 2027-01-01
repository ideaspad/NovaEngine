"""Stage a new Direct prefix and audit the external consumer. No GPU execution."""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
NATIVE = ROOT / "tests/refactor/native"
sys.path.insert(0, str(NATIVE))
try:
    spec = importlib.util.spec_from_file_location("rfcore_native", NATIVE / "run.py")
    native = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(native)
finally:
    sys.path.pop(0)

gfx = native.gfx
digest, require, write, inventory = gfx.digest, gfx.require, gfx.write, gfx.inventory


class Compiler(gfx.embed.Run):
    """Honor an already selected x64 Native Tools console, including VS 18."""
    def __init__(self, work):
        self.work = work
        self.logs = work / "logs"
        self.logs.mkdir()
        temporary = work / "temp"
        temporary.mkdir()
        self.env = {key: os.environ[key] for key in (
            "SYSTEMROOT", "COMSPEC", "WINDIR", "PROGRAMDATA", "PROGRAMFILES", "PROGRAMFILES(X86)",
            "PROGRAMW6432", "PATHEXT", "SYSTEMDRIVE", "PROCESSOR_ARCHITECTURE", "INCLUDE",
            "PATH", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION") if key in os.environ}
        self.env.update(TMP=str(temporary), TEMP=str(temporary), PYTHONDONTWRITEBYTECODE="1", VSLANG="1033")
        require(all(shutil.which(tool, path=self.env["PATH"]) for tool in
                    ("cl", "link", "cmake", "ninja", "dxc.exe", "rc.exe", "dumpbin")),
                "use a Windows x64 Native Tools console with the SDK, DXC, CMake and Ninja")


def build(out, sdk):
    require(not out.is_relative_to(ROOT) and not out.is_relative_to(sdk), "use a fresh external output")
    out.mkdir(parents=True)
    compiler = Compiler(out)
    for label, cmd in (("compiler", ["cl"]), ("cmake", ["cmake", "--version"]),
                       ("ninja", ["ninja", "--version"]), ("dxc", ["dxc.exe", "--version"])):
        compiler(label, *cmd)
    (out / "records.cmake").write_text(
        'string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n', "utf-8")
    source = out / "source"
    gfx.stage_provider(source)
    for folder in ("cmake/library", "engine/library/direct", "engine/scene/library/public"):
        shutil.copytree(ROOT / folder, source / folder)
    shutil.copyfile(ROOT / "cmake/NovaMsvcIncludes.cmake", source / "cmake/NovaMsvcIncludes.cmake")
    provider = inventory(source)
    require(all(digest(ROOT / p) == pin for p, pin in provider.items()), "provider drift")

    prefix = out / "sdk"
    roots = [prefix / name for name in ("runtime", "resources", "direct")]
    for name in ("runtime", "resources"):
        path = sdk / "native-sdk" / name
        shutil.copytree(path, prefix / name)
        require(inventory(path) == inventory(prefix / name), f"input changed in {name}")
    direct = out / "direct-build"
    dxc = Path(shutil.which("dxc.exe")).resolve(strict=True)
    native.configure(compiler, "direct", source / "engine/library/direct", direct, roots[:2],
                     f"-DNOVA_DXC={dxc.as_posix()}", f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}",
                     "-DCMAKE_COMPILE_WARNING_AS_ERROR=ON")
    gfx.compile_checked(compiler, "direct", direct, source, *(p / "include" for p in roots[:2]))
    compiler("install", "cmake", "--install", direct, "--prefix", roots[2])
    files = inventory(prefix)
    require({Path(p).name for p in files if p.endswith(".lib")} ==
            {"nova_runtime.lib", "nova_resources.lib", "nova_direct.lib"}, "unexpected SDK archive")

    app = out / "app"
    app.mkdir()
    inputs = [HERE / name for name in ("CMakeLists.txt", "flight_queue.hpp", "main.cpp")]
    inputs.extend(ROOT / "tests/library/resources/project" / name for name in ("io.hpp", "io.cpp"))
    for path in inputs:
        shutil.copyfile(path, app / path.name)
    build_dir = out / "bin"
    native.configure(compiler, "consumer", app, build_dir, roots)
    units, _ = gfx.compile_checked(compiler, "consumer", build_dir, app, *(p / "include" for p in roots))
    require(roots[2] / "include/nova/direct.hpp" in units[build_dir / "include_direct.cpp"],
            "standalone Direct header missing")
    commands = compiler("commands", "ninja", "-C", build_dir, "-t", "commands", "inflight")
    exe = build_dir / "inflight.exe"
    imports = compiler("imports", "dumpbin", "/imports", exe)
    mapped = (build_dir / "inflight.map").read_text("utf-8", errors="replace")
    errors = native.audit(commands.strip().splitlines()[-1], mapped, imports)
    require(not errors, errors)
    for needle in ("Completed@direct@nova", "Draw@direct@nova", "AcquireBatch@resources@nova",
                   "CreateRuntime@nova", "__imp_D3D12CreateDevice", "__imp_CreateDXGIFactory2"):
        require(needle in mapped, f"missing symbol {needle}")
    require(inventory(prefix) == files and inventory(source) == provider, "compiler changed staged inputs")
    require(all(digest(p) == digest(app / p.name) for p in inputs), "consumer drift")
    write(out / "inputs.json", dict(provider=provider, consumer=inventory(app), sdk=files))
    write(out / "build.json", dict(exe=digest(exe), inputs=digest(out / "inputs.json"),
                                   commands=digest(out / "commands.jsonl"), dxc=digest(dxc), linkErrors=errors))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    build(args.out.resolve(), args.sdk.resolve(strict=True))
