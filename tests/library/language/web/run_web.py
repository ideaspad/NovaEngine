"""Build a standalone .NET browser-wasm consumer of three installed Nova packages.

Requires Python 3.11+, CMake, Ninja, .NET 10's WebAssembly toolchain and a local
ILLink package feed. Reuse the same Game.cs and V04 inputs as the CoreCLR test.
Only publish and offline link checks run here. Use verify.py for CPU execution.
"""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from signatures import audit
from verify import digest, inventory, require


HERE = Path(__file__).resolve().parent
SOURCE = ("Browser.cs", "Browser.csproj", "CMakeLists.txt", "web_host.cpp", "wwwroot/index.html", "wwwroot/main.js")


@contextmanager
def cmake_work(work, *, cache):
    # A detached consumer with explicit --game and --vectors is also supported.
    # Do not require or search for an engine checkout when running that copy.
    if HERE.parts[-4:] == ("tests", "library", "language", "web"):
        builder = HERE.parents[3] / "tools/project_builder"
        if (builder / "nova_builder/cmake_work.py").is_file():
            sys.path.insert(0, str(builder))
            try:
                from nova_builder.cmake_work import cmake_work as checkout_work
            finally:
                sys.path.pop(0)
            with checkout_work(work, cache=cache) as scratch:
                yield scratch
            return
    if os.name != "nt" or str(work).isascii():
        yield work
        return
    # In detached mode EM_CACHE is copied below this same scratch directory.
    for base in (Path(tempfile.gettempdir()).resolve(), *work.parents):
        if not str(base).isascii() or base.is_relative_to(cache):
            continue
        try:
            temp = tempfile.TemporaryDirectory(prefix="nova-web-", dir=base)
        except OSError:
            continue
        with temp as scratch:
            yield Path(scratch)
        return
    raise OSError("No writable temporary directory usable by Windows CMake")


def write(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def parse():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("runtime", "halo", "language", "emscripten", "build-node", "cache", "feed", "work"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--game", type=Path, default=HERE.parent / "coreclr/Game.cs")
    parser.add_argument("--vectors", type=Path, default=HERE.parent.parent / "embed/contract")
    parser.add_argument("--strict", action="store_true", help="fail on publish warnings and missing managed lines")
    args = parser.parse_args()
    for key, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, key, value.resolve())
    for parent in (HERE, args.runtime, args.halo, args.language, args.cache, args.feed, args.emscripten, args.vectors):
        if args.work.is_relative_to(parent):
            parser.error("use a fresh --work outside the inputs")
    return args


def setup(args, scratch):
    work, em = args.work, args.emscripten
    home, temp = work / "home", work / "temp"
    home.mkdir()
    temp.mkdir()
    cache = scratch / "cache"
    require(not cache.resolve().is_relative_to(args.cache.resolve()), "cache copy would overlap its input")
    shutil.copytree(args.cache, cache)
    env = os.environ.copy()
    for key in ("CMAKE_PREFIX_PATH", "CMAKE_TOOLCHAIN_FILE", "CXXFLAGS", "LDFLAGS", "EMCC_CFLAGS",
                "CPLUS_INCLUDE_PATH", "CPATH", "LIBRARY_PATH", "NODE_OPTIONS", "NODE_PATH"):
        env.pop(key, None)
    env.update(HOME=str(home), USERPROFILE=str(home), APPDATA=str(home), LOCALAPPDATA=str(home),
               TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp), PYTHONDONTWRITEBYTECODE="1",
               EM_CACHE=str(cache), EMCC_CORES="1", BINARYEN_CORES="1", DOTNET_PROCESSOR_COUNT="1",
               DOTNET_CLI_HOME=str(home), DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               DOTNET_CLI_USE_MSBUILD_SERVER="0", MSBUILDDISABLENODEREUSE="1", UseSharedCompilation="false",
               NUGET_PACKAGES=str(work / "packages"), NUGET_HTTP_CACHE_PATH=str(work / "http"),
               NUGET_PLUGINS_CACHE_PATH=str(work / "plugins"))
    if (em / ".emscripten").is_file():
        env["EM_CONFIG"] = str(em / ".emscripten")
    if (em.parent / "bin/wasm-ld.exe").is_file():
        env.update(DOTNET_EMSCRIPTEN_LLVM_ROOT=str(em.parent / "bin"),
                   DOTNET_EMSCRIPTEN_BINARYEN_ROOT=str(em.parent),
                   DOTNET_EMSCRIPTEN_NODE_JS=str(args.build_node))
    env["PATH"] = os.pathsep.join((str(em), str(em.parent / "bin"), str(args.build_node.parent), env["PATH"]))
    return env


def main():
    args = parse()
    args.work.mkdir(parents=True)
    with cmake_work(args.work, cache=args.cache) as scratch:
        return build_consumer(args, scratch)


def build_consumer(args, scratch):
    work = args.work
    env = setup(args, scratch)
    logs = work / "logs"
    logs.mkdir()

    def run(label, *args, cwd=work, reject=None):
        cmd = list(map(str, args))
        if cmd[0] == "cmake":
            cwd = scratch
        result = subprocess.run(cmd, cwd=cwd, env=env, timeout=1800, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = logs / (label + ".log")
        log.write_bytes(result.stdout)
        with (work / "commands.jsonl").open("a", encoding="utf-8") as stream:
            row = dict(cmd=cmd, cwd=str(cwd), exit=result.returncode, log=log.name)
            stream.write(json.dumps(row) + "\n")
        print(label, result.returncode, flush=True)
        text = result.stdout.decode("utf-8", errors="replace")
        if reject is not None:
            require(result.returncode != 0 and "NovaLanguage file mismatch" in text and reject in text,
                    f"wrong negative result: {log}")
        else:
            require(result.returncode == 0, f"{log}\n{text[-1600:]}")
        return text

    for label, command in (("cmake", "cmake"), ("ninja", "ninja"), ("node", args.build_node),
                           ("emcc", args.emscripten / ("em++.bat" if os.name == "nt" else "em++"))):
        run(label, command, "--version")
    run("dotnet", "dotnet", "--info")
    prefixes = {"NovaRuntime": args.runtime, "NovaHalo": args.halo, "NovaLanguage": args.language}
    sdk, src, build = work / "sdk", work / "inputs", work / "build"
    for name, package in prefixes.items():
        shutil.copytree(package, sdk / name)
    pins = inventory(sdk)
    game, vectors = args.game, args.vectors
    source = {name: HERE / name for name in SOURCE}
    source.update({"game/Game.cs": game, "v04/vectors.h": vectors / "vectors.h", "v04/v04.h": vectors / "v04.h"})
    for relative, path in source.items():
        target = src / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
    frozen = inventory(src)
    write(work / "inputs.json", dict(sdk=pins, source=frozen,
          tools={path.name: digest(path) for path in (Path(__file__), HERE / "verify.py", HERE / "signatures.py")},
          feed={p.name: digest(p) for p in args.feed.glob("*.nupkg")}))
    toolchain = args.emscripten / "cmake/Modules/Platform/Emscripten.cmake"
    config = ["cmake", "-G", "Ninja", "-S", src, "-B", build,
              f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}",
              f"-DCMAKE_CROSSCOMPILING_EMULATOR={args.build_node.as_posix()}",
              "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_FLAGS_RELEASE=-O1 -g2 -DNDEBUG",
              "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
              "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
              f"-DNOVA_GAME={(src / 'game/Game.cs').as_posix()}", f"-DNOVA_V04={(src / 'v04').as_posix()}"]
    config.extend(f"-D{key}_DIR={(sdk / key / 'lib/cmake' / key).as_posix()}" for key in prefixes)
    run("configure", *config)
    rejected = []
    for i, key in enumerate(("share/NovaLanguage/Nova.Language.g.cs", "include/nova/language.h",
                             "lib/libnova_language.a")):
        path = sdk / "NovaLanguage" / key
        original = path.read_bytes()
        try:
            path.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
            run(f"reject-{i}", *config, reject=path.name)
            rejected.append({"path": key, "sha256": digest(path)})
        finally:
            path.write_bytes(original)
        require(inventory(sdk) == pins, "SDK restoration failed")
        run(f"recover-{i}", *config)
    write(work / "rejected.json", rejected)
    run("compile", "cmake", "--build", build, "--parallel", "1", "--verbose")
    run("dependencies", "ninja", "-C", build, "-t", "deps")
    app = work / "consumer"
    (build / "app").rename(app)
    for name, pin in pins.items():
        if name in {"NovaLanguage/share/NovaLanguage/manifest.json", "NovaLanguage/share/NovaLanguage/Nova.Language.g.cs",
                    "NovaLanguage/share/NovaLanguage/Nova.Language.cs", "NovaLanguage/lib/libnova_language.a",
                    "NovaRuntime/lib/libnova_runtime.a", "NovaHalo/lib/libnova_halo.a"}:
            require(digest(app / "sdk" / Path(name).name) == pin, f"staging mismatch: {name}")
    require(digest(app / "Game.cs") == frozen["game/Game.cs"], "different managed source")
    staged = inventory(app)
    write(work / "staged.json", staged)
    sdk.rename(work / "archived-sdk")
    src.rename(work / "archived-source")
    output = run("publish", "dotnet", "publish", "Browser.csproj", "-c", "Release", "--source", args.feed,
                 "-o", work / "publish", "-m:1", *(["-warnaserror"] if args.strict else []), cwd=app)
    if args.strict:
        require(not re.search(r"warning [A-Z]+[0-9]+", output), "unexpected publish warning")
    shapes = audit(app)
    write(work / "signatures.json", shapes)
    require(not shapes["missing"], f"missing wasm dispatch: {shapes['missing']}")
    files = inventory(work / "publish/wwwroot")
    write(work / "manifest.json", files)
    native = [name for name in files if name.startswith("_framework/dotnet.native.") and name.endswith(".wasm")]
    require(len(native) == 1 and "main.js" in files and "index.html" in files, "incomplete application")
    linkmap = app / "web.map"
    symbols = linkmap.read_text(encoding="utf-8", errors="replace")
    archives = sorted(set(re.findall(r"(?:lib)?nova_([a-z_]+)\.a\(", symbols)))
    require(archives == ["halo", "language", "runtime", "web_bridge"], f"wrong archives {archives}")
    for symbol in ("NovaWebRun", "NovaLangBind", "nova::RunHeadlessFrame(", "nova::halo::"):
        require(symbol in symbols, "missing linked " + symbol)
    require(inventory(work / "archived-sdk") == pins and inventory(work / "archived-source") == frozen,
            "inputs changed during compilation")
    require(all(digest(path) == frozen[key] for key, path in source.items()), "source drift")
    require(all(inventory(prefixes[name]) == inventory(work / "archived-sdk" / name) for name in prefixes),
            "upstream SDK changed during compilation")
    require(all(digest(app / name) == checksum for name, checksum in staged.items()),
            "consumer inputs changed during publish")
    receipt = dict(buildId=shapes["buildId"], game=digest(game), inputs=digest(work / "inputs.json"),
                   dispatch=digest(work / "signatures.json"), rejected=digest(work / "rejected.json"),
                   strict=args.strict, map=digest(linkmap), archives=archives, native=files[native[0]],
                   manifest=digest(work / "manifest.json"), logs=inventory(logs), commands=digest(work / "commands.jsonl"))
    write(work / "published.json", receipt)
    print("published.json", digest(work / "published.json"))


if __name__ == "__main__":
    main()
