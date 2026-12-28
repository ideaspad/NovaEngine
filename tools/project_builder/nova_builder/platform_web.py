"""Build a WebGL2 host with either a native game or a trimmed .NET browser-wasm game."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess


def _environment(work: Path, options: dict) -> dict:
    """Keep Emscripten and .NET writes local even when reusing an installed toolchain."""
    em, node = options["emscripten"], options["build_node"]
    home, temp = work / "home", work / "temp"
    home.mkdir()
    temp.mkdir()
    shutil.copytree(options["cache"], work / "cache", copy_function=shutil.copyfile)
    env = os.environ.copy()
    for name in ("CMAKE_PREFIX_PATH", "CMAKE_TOOLCHAIN_FILE", "CXXFLAGS", "LDFLAGS", "EMCC_CFLAGS", "EM_CONFIG",
                 "CPLUS_INCLUDE_PATH", "CPATH", "LIBRARY_PATH", "NODE_OPTIONS", "NODE_PATH"):
        env.pop(name, None)
    env.update(HOME=str(home), USERPROFILE=str(home), APPDATA=str(home), LOCALAPPDATA=str(home),
               TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp), PYTHONDONTWRITEBYTECODE="1",
               EM_CACHE=str(work / "cache"), EMCC_CORES=str(options["jobs"]), BINARYEN_CORES=str(options["jobs"]),
               DOTNET_PROCESSOR_COUNT=str(options["jobs"]), DOTNET_CLI_HOME=str(home), DOTNET_NOLOGO="1",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1", DOTNET_CLI_USE_MSBUILD_SERVER="0",
               MSBUILDDISABLENODEREUSE="1", UseSharedCompilation="false",
               NUGET_PACKAGES=str(work / "packages"), NUGET_HTTP_CACHE_PATH=str(work / "http"),
               NUGET_PLUGINS_CACHE_PATH=str(work / "plugins"))
    if (em / ".emscripten").is_file():
        env["EM_CONFIG"] = str(em / ".emscripten")
    if (em.parent / "bin/wasm-ld.exe").is_file():
        env.update(DOTNET_EMSCRIPTEN_LLVM_ROOT=str(em.parent / "bin"),
                   DOTNET_EMSCRIPTEN_BINARYEN_ROOT=str(em.parent), DOTNET_EMSCRIPTEN_NODE_JS=str(node))
    env["PATH"] = os.pathsep.join((str(em), str(em.parent / "bin"), str(node.parent), env["PATH"]))
    return env


def _dispatch(app: Path, manifest: dict) -> dict:
    """Check indirect calls after trimming. A valid P/Invoke table alone is insufficient."""
    headers = list((app / "obj/Release").glob("*/wasm/for-publish/wasm_m2n_invoke.g.h"))
    if len(headers) != 1:
        raise ValueError("missing or ambiguous browser-wasm interpreter table")
    data = headers[0].read_bytes()
    entries = re.findall(r'\{\s*"([VILFD]+)",\s*wasm_invoke_([vilfd]+)\s*\}', data.decode("utf-8"))
    actual = [key for key, thunk in entries if key.lower() == thunk]
    if not actual or len(entries) != len(actual) or actual != sorted(set(actual)):
        raise ValueError("invalid browser-wasm interpreter table")

    def code(field):
        if field.endswith("*"):
            return "I"
        return {"void": "V", "u32": "I", "u64": "L", "f32": "F"}[field]

    required = {"bind": "IIIII"}
    for name, signature in manifest["functions"]["Api"].items():
        required[name] = "".join(map(code, signature))
    missing = [name for name, shape in required.items() if shape not in actual]
    if missing:
        raise ValueError(f"browser-wasm has no interpreter dispatch for {missing}")
    return {"required": required, "sha256": hashlib.sha256(data).hexdigest()}


def _packages(sdk: Path, directory: Path, manifest: dict, development: bool) -> dict:
    paths = (directory / "packages.txt").read_text(encoding="utf-8").splitlines()
    resources = "resources" if development else "resources/ship"
    if not development:
        original = sdk / "resources/lib/libnova_resources.a"
        stripped = sdk / resources / "lib/libnova_resources.a"
        bridge = sdk / resources / "lib/libnova_world_resources.a"
        if not (original.is_file() and stripped.is_file() and bridge.is_file()):
            raise ValueError("incomplete Web shipping resources SDK")
        if stripped.read_bytes() == original.read_bytes():
            raise ValueError("shipping resources reuse the development archive")
    selected = [Path(name).resolve(strict=True) for name in paths[1:]]
    profile = "dev" if development else "ship"
    expected = [sdk / folder / "lib" / f"libnova_{name}.a" for name, folder in (
        ("graphics", "graphics/" + profile), ("language", "language"), ("halo", "ship"),
        ("world_resources", resources), ("world", "world"), ("resources", resources), ("runtime", "runtime"))]
    if not paths or paths[0] != manifest["buildId"] or selected != expected:
        raise ValueError("link inputs outside the selected Web SDK")
    return {p.relative_to(sdk).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest() for p in selected}


def _link(linkmap: Path, managed: bool) -> None:
    symbols = linkmap.read_text(encoding="utf-8", errors="replace")
    expected = {"runtime", "language", "halo", "world", "resources", "world_resources", "graphics"}
    if managed:
        expected.add("web_bridge")
    archives = set(re.findall(r"(?:lib)?nova_([a-z_]+)\.a\(", symbols))
    entries = set(re.findall(r"^\s*-\s+[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+(\w+)[ \t]*$", symbols, re.MULTILINE))
    if archives != expected or any(name.startswith("mono_wasm_") for name in entries) != managed:
        raise ValueError(f"Web link does not match the requested runtime and SDK: {linkmap}")
    for symbol in ("NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop", "NovaLangBind"):
        if symbol not in entries:
            raise ValueError(f"missing Web entry {symbol} in {linkmap}")


def _check_paths(output: Path, roots) -> None:
    """Reject local filenames in generated code and manifests before publication."""
    prefixes = {root.as_posix().rstrip("/").casefold() + "/" for root in roots}
    prefixes.discard("/")
    # Scan the originals. The SDK also ships gzip and Brotli encodings of these files.
    for path in output.rglob("*"):
        if path.suffix.lower() not in (".wasm", ".js", ".html", ".json") or not path.is_file():
            continue
        text = path.read_bytes().decode("utf-8", errors="replace").casefold()
        text = text.replace("\\\\", "/").replace("\\/", "/").replace("\\", "/")
        if re.search(r"(?<![a-z0-9])[a-z]:/(?!/)", text) or any(prefix in text for prefix in prefixes):
            raise ValueError(f"local build path in {path.relative_to(output)}")


def build(*, source: Path, sdk: Path, work: Path, output: Path, managed: bool,
          development: bool, build_id: str, options: dict) -> dict:
    """Consume the driver's isolated sources and SDK. Publish only the selected host."""
    if (type(managed) is not bool or type(development) is not bool or
            not isinstance(build_id, str) or not re.fullmatch("[0-9a-f]{64}", build_id)):
        raise ValueError("invalid Web build identity")
    if type(options["jobs"]) is not int or options["jobs"] < 1:
        raise ValueError("invalid build parallelism")
    source, sdk, work, output = (p.resolve(strict=True) for p in (source, sdk, work, output))
    if any(work.iterdir()) or {p.name for p in output.iterdir()} - {"p", "q"}:
        raise ValueError("use a fresh work and deployment directory")
    manifest = json.loads((sdk / "language/share/NovaLanguage/manifest.json").read_text(encoding="utf-8"))
    if (not isinstance(manifest, dict) or manifest.get("platform") != "web" or
            type(manifest.get("abiVersion")) is not int or manifest["abiVersion"] != 1 or
            manifest.get("callConvention") != "cdecl" or not isinstance(manifest.get("buildId"), str) or
            not re.fullmatch("[0-9a-f]{64}", manifest["buildId"])):
        raise ValueError("unexpected Web language SDK")
    env = _environment(work, options)
    logs = work / "logs"
    logs.mkdir()

    def run(label, *argv, cwd=work):
        command = list(map(str, argv))
        log = logs / (label + ".log")
        with log.open("wb") as stream:
            try:
                status = subprocess.run(command, cwd=cwd, env=env, stdout=stream,
                                        stderr=subprocess.STDOUT, timeout=1800).returncode
            except (OSError, subprocess.TimeoutExpired) as error:
                stream.write(str(error).encode("utf-8"))
                status = None
        record = {"argv": command, "cwd": str(cwd), "returncode": status, "log": log.relative_to(work).as_posix()}
        with (work / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(record, ensure_ascii=False), file=stream)
        if status != 0:
            raise RuntimeError(f"{label} failed ({status}), see {log}")

    em = options["emscripten"]
    node = options["build_node"]
    toolchain = em / "cmake/Modules/Platform/Emscripten.cmake"
    directory = work / "cmake"
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    run("node", node, "--version")
    run("emcc", em / ("em++.bat" if os.name == "nt" else "em++"), "--version")
    run("configure", "cmake", "-G", "Ninja", "-S", source / "web", "-B", directory,
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}", f"-DCMAKE_CROSSCOMPILING_EMULATOR={node.as_posix()}",
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", f"-DNOVA_LIBRARY_SDK={sdk.as_posix()}",
        f"-DNOVA_LIBRARY_BUILD_ID={build_id}", f"-DNOVA_LIBRARY_DEVELOPMENT={int(development)}",
        f"-DNOVA_LIBRARY_MANAGED={int(managed)}")
    archives = _packages(sdk, directory, manifest, development)
    run("compile", "cmake", "--build", directory, "--parallel", options["jobs"], "--verbose")
    run("dependencies", "ninja", "-C", directory, "-t", "deps")

    site = directory / "site"
    linkmap = directory / "nova.map"
    result = {"entry": "index.html", "buildId": build_id, "languageBuildId": manifest["buildId"],
              "archives": archives,
              "runtime": "browser-wasm" if managed else "native", "backend": "webgl2"}
    if managed:
        app, publish = directory / "app", work / "publish"
        run("dotnet", options["dotnet"], "--info", cwd=app)
        run("publish", options["dotnet"], "publish", "NovaBrowser.csproj", "-c", "Release",
            "--source", options["feed"], "-o", publish, "-m:1", "-warnaserror", cwd=app)
        framework = publish / "wwwroot/_framework"
        if not (framework / "dotnet.js").is_file() or len(list(framework.glob("dotnet.native.*.wasm"))) != 1:
            raise ValueError("incomplete browser-wasm deployment")
        result["dispatch"] = _dispatch(app, manifest)
        linkmap = app / "nova.map"
    _link(linkmap, managed)
    result["map"] = linkmap.relative_to(work).as_posix()
    if managed:
        shutil.copytree(framework, output / "_framework")
    else:
        for name in ("nova.js", "nova.wasm"):
            shutil.copyfile(site / name, output / name)
    for name in ("index.html", "main.js", "bootstrap.js"):
        shutil.copyfile(site / name, output / name)
    roots = [source, sdk, work, output, em, node.parent, options["cache"]]
    if managed:
        roots.extend([options["dotnet"].parent, options["feed"]])
    _check_paths(output, roots)
    return result
