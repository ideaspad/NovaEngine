"""Rebuild and audit the LBBASE-01 external consumer on Windows x64.

Run with Python 3.11+, CMake 3.23+, Ninja and VS 2022 C++ Build Tools.
The argument must be a new absolute directory outside the checkout.
All commands, logs, artifacts and the negative build are retained there.
For an unregistered VS 2022 v143 installation pass --vs-root <absolute path>.
"""

import argparse
from contextlib import nullcontext
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/project_builder"))
try:
    from nova_builder.cmake_work import cmake_work
finally:
    sys.path.pop(0)


def command_work(work, command):
    # CMake uses absolute source, build and install paths. Other programs
    # (including application tests) must retain their original cwd.
    if Path(command).name.casefold() in ("cmake", "cmake.exe"):
        return cmake_work(work)
    return nullcontext(work)


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inventory(directory):
    return {p.relative_to(directory).as_posix(): digest(p)
            for p in sorted(directory.rglob("*")) if p.is_file()}


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def toolchain(work, vs_root=None):
    """Use only the selected tools and the compiler's own SDK environment."""
    require(os.name == "nt", "This acceptance run requires Windows x64")
    if vs_root is None:
        vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        vs = subprocess.check_output([
            vswhere, "-latest", "-products", "*", "-version", "[17,18)", "-utf8",
            "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"
        ], encoding="utf-8").strip()
    else:
        require(vs_root.is_absolute(), "--vs-root must be an absolute installation path")
        vs = vs_root.resolve(strict=True)
    vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
    require(vs and vcvars.is_file(), "VS 2022 x64 toolchain missing")
    system = Path(os.environ["SystemRoot"])
    tools = [shutil.which(name) for name in ("cmake", "ctest", "ninja")]
    require(all(tools), "cmake, ctest and ninja must be on PATH")
    paths = [str(system / "System32"), str(system), str(system / "System32/Wbem")]
    paths.extend(dict.fromkeys(str(Path(tool).parent) for tool in tools))
    env = {k: os.environ[k] for k in (
        "SYSTEMROOT", "COMSPEC", "WINDIR", "PROGRAMDATA", "PROGRAMFILES", "PROGRAMFILES(X86)",
        "PROGRAMW6432", "PATHEXT", "SYSTEMDRIVE", "PROCESSOR_ARCHITECTURE"
    ) if k in os.environ}
    tmp = work / "temp"
    tmp.mkdir()
    env.update(PATH=os.pathsep.join(paths), TEMP=str(tmp), TMP=str(tmp), USERPROFILE=str(tmp),
               NOVA_VCVARS=str(vcvars), VSLANG="1033")
    result = subprocess.check_output(
        f'"{env["COMSPEC"]}" /d /u /c call "%NOVA_VCVARS%" >nul && set',
        cwd=work, env=env, encoding="utf-16-le")
    for line in result.splitlines():
        name, _, value = line.partition("=")
        if name.upper() in {"PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"}:
            env[name.upper()] = value
    require("INCLUDE" in env and "LIB" in env, "vcvars64 failed to set include and library paths")
    if vs_root is not None:
        require(env.get("VCTOOLSVERSION", "").startswith(("14.3", "14.4")), "expected a VS 2022 v143 toolset")
        cl = shutil.which("cl.exe", path=env["PATH"])
        require(cl and Path(cl).resolve().is_relative_to(vs), "wrong compiler for --vs-root")
    write_json(work / "toolchain.json", {"vcvars": str(vcvars), "tools": tools, "python": sys.version,
                                        "environment": env})
    return env


class Run:
    def __init__(self, work, *, vs_root=None):
        self.work = work
        self.env = toolchain(work, vs_root)
        self.logs = work / "logs"
        self.logs.mkdir()

    def __call__(self, name, *command, expected_error=None):
        args = [str(arg) for arg in command]
        args[0] = shutil.which(args[0], path=self.env["PATH"]) or args[0]
        with command_work(self.work, args[0]) as cwd:
            result = subprocess.run(args, cwd=cwd, env=self.env,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = self.logs / (name + ".log")
        log.write_bytes(result.stdout)
        with (self.work / "commands.jsonl").open("a", encoding="utf-8") as out:
            out.write(json.dumps({"argv": args, "cwd": str(cwd), "exit": result.returncode, "log": log.name,
                                  "_CL_": self.env.get("_CL_"),
                                  "expected_error": expected_error}) + "\n")
        output = result.stdout.decode("utf-8", errors="replace")
        print(name, result.returncode, flush=True)
        if expected_error:
            require(result.returncode != 0 and expected_error in output, f"unexpected result, see {log}")
        else:
            require(result.returncode == 0, f"command failed, see {log}\n{output[-1000:]}")
        return output


def normalized(text):
    return text.replace("\\", "/").casefold()


def audit(run, source, sdk, build, forbidden):
    deps = run("consumer-dependencies", "ninja", "-C", build, "-t", "deps")
    commands = run("consumer-commands", "ninja", "-C", build, "-t", "commands")
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    configs = "".join(p.read_text(encoding="utf-8") for p in sdk.rglob("*.cmake"))
    for location in forbidden:
        require(normalized(str(location)) + "/" not in normalized(deps + commands + cache + configs),
                f"consumer refers to hidden location {location}")
    allowed = [source, sdk / "include", build]
    allowed.extend(Path(p).resolve() for p in run.env["INCLUDE"].split(os.pathsep) if p)
    compile_db = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    translation_units = {(Path(row["directory"]) / row["file"]).resolve() for row in compile_db}
    # Ninja's /showIncludes parser can miss localized MSVC lines. Use cl's machine-readable
    # records and require one dependency record for every unit in the compilation database.
    records = [json.loads(p.read_text(encoding="utf-8-sig"))["Data"]
               for p in (build / "compiler-inputs").glob("*.json")]
    require(len(records) == len(translation_units) and
            {Path(row["Source"]).resolve() for row in records} == translation_units, "unexpected compiler inputs")
    inputs = {Path(name).resolve() for row in records for name in row["Includes"]}
    for path in inputs | translation_units:
        require(any(path.is_relative_to(root) for root in allowed), f"unexpected include {path}")
    headers = sorted(p for p in (sdk / "include").rglob("*") if p.is_file())
    for header in headers:
        include = "#include <" + header.relative_to(sdk / "include").as_posix() + ">"
        require(header in inputs, f"not compiled from installed SDK: {header}")
        require(any(p in translation_units and p.read_text(encoding="utf-8").strip() == include
                    for p in build.glob("include_*.cpp")), f"missing independent compile of {header}")
    lib = sdk / "lib/nova_runtime.lib"
    exe = build / "nova_embed.exe"
    require(normalized(str(lib)) in normalized(commands), "linker did not use the relocated library")
    symbols = run("archive-symbols", "dumpbin", "/symbols", lib)
    imports = run("exe-dependents", "dumpbin", "/dependents", exe)
    run("exe-imports", "dumpbin", "/imports", exe)
    link_map = (build / "nova_embed-Release.map").read_text(encoding="utf-8", errors="replace")
    require("CreateRuntime@nova" in link_map, "missing Runtime symbols in consumer map")
    denied = re.compile(r"Runtime2D|Renderer2D|GameApplication|AI_?Probe|CoreCLR|daScript|RmlUi|"
                        r"(?:Scene|World)@nova|D3D12|vulkan|OpenGL32|hostfxr", re.I)
    hit = denied.search(symbols + link_map + imports)
    require(not hit, f"unexpected dependency: {hit}")
    dlls = re.findall(r"^\s*([\w.-]+\.dll)\s*$", imports, re.M | re.I)
    require(dlls and all(re.fullmatch(
        r"(?:KERNEL32|VCRUNTIME[\d_]+|MSVCP[\d_]+|api-ms-win-crt-[\w-]+|ucrtbase)\.dll", name, re.I)
        for name in dlls), f"unexpected runtime dependencies: {dlls}")
    return {"library": digest(lib), "executable": digest(exe), "link_map": digest(build / "nova_embed-Release.map"),
            "imports": dlls, "independent_headers": len(headers), "compiler_inputs": len(inputs)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("workdir", type=Path)
    parser.add_argument("--vs-root", type=Path)
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    root = here.parents[2]
    work = args.workdir.resolve()
    require(args.workdir.is_absolute() and not work.is_relative_to(root), "use an external absolute path")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    run("cmake-version", "cmake", "--version")
    run("ninja-version", "ninja", "--version")
    run("cl-version", "cl")
    staging = work / "src"
    # Compile byte-for-byte copies. The compiler's source tree and private headers
    # can then be made unavailable without modifying anything in the checkout.
    for part in ("engine/library", "cmake/library"):
        shutil.copytree(root / part, staging / part)
        require(inventory(root / part) == inventory(staging / part), f"source changed during copy: {part}")
    helper = Path("cmake/NovaMsvcIncludes.cmake")
    shutil.copyfile(root / helper, staging / helper)
    require(digest(root / helper) == digest(staging / helper), "changed MSVC dependency helper")
    private_test = staging / "tests/library/embed/internal.cpp"
    private_test.parent.mkdir(parents=True)
    shutil.copyfile(here / "internal.cpp", private_test)
    write_json(work / "source.json", inventory(staging))
    provider = work / "provider"
    original = work / "P"
    sdk = work / "Q"
    source = work / "C"
    build = work / "consumer"
    options = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
               "-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON", "-DCMAKE_UNITY_BUILD=OFF"]
    run("configure", "cmake", "-S", staging / "cmake/library", "-B", provider, *options,
        "-DNOVA_RUNTIME_TESTS=ON")
    run("build", "cmake", "--build", provider, "--verbose")
    run("private-test", "ctest", "--test-dir", provider, "--no-tests=error", "-V")
    run("provider-dependencies", "ninja", "-C", provider, "-t", "deps")
    run("install", "cmake", "--install", provider, "--prefix", original)
    files = inventory(original)
    write_json(work / "install.json", files)
    shutil.copytree(original, sdk)
    source.mkdir()
    for name in ("main.cpp", "CMakeLists.txt"):
        shutil.copyfile(here / name, source / name)
    local_helper = source / helper.name
    shutil.copyfile(staging / helper, local_helper)
    # Nothing outside this fresh run is renamed, removed or permission-modified.
    original.rename(work / "retired-prefix")
    provider.rename(work / "retired-build")
    staging.rename(work / "retired-source")
    options += [f"-DCMAKE_PROJECT_NovaEmbed_INCLUDE:FILEPATH={local_helper.as_posix()}",
                f"-DCMAKE_PREFIX_PATH={sdk}", f"-DCMAKE_FIND_ROOT_PATH={sdk}",
                "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
                "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF",
                "-DCMAKE_EXE_LINKER_FLAGS=/VERBOSE:LIB"]
    header = sdk / "include/nova/runtime.hpp"
    omitted = work / "omitted.hpp"
    header.rename(omitted)
    try:
        run("missing-header", "cmake", "-S", source, "-B", work / "negative", *options,
            expected_error="missing its public header")
    finally:
        omitted.rename(header)
    require(files == inventory(sdk), "relocated SDK differs after recovery")
    compiler_inputs = build / "compiler-inputs"
    compiler_inputs.mkdir(parents=True)
    run("reconfigure", "cmake", "-S", source, "-B", build, *options, "--debug-find-pkg=NovaRuntime",
        f"-DNOVA_EMBED_COMPILER_INPUTS:PATH={compiler_inputs.as_posix()}", f"--graphviz={work / 'links.dot'}")
    run("rebuild", "cmake", "--build", build, "--verbose")
    report = audit(run, source, sdk, build, [root, original, provider, staging])
    run("test", "ctest", "--test-dir", build, "--no-tests=error", "-V")
    report.update(consumer=inventory(source), script=digest(Path(__file__)),
                  sdk_manifest=digest(work / "install.json"), result="passed")
    write_json(work / "summary.json", report)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
