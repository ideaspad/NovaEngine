"""Build a WebGL2 host with either a native game or a trimmed .NET browser-wasm game."""
from __future__ import annotations

import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

from .cmake_work import cmake_work
from .platform import _has_halo

_SOURCE_MAP_DIRECTIVE_RE = re.compile(r"(?://[#@]|/\*[#@])[ \t]*sourceMappingURL[ \t]*=")
_LINE_SOURCE_MAP_RE = re.compile(r"^[ \t]*//[#@][ \t]*sourceMappingURL[ \t]*=[^\r\n]*(?:\r?\n|$)", re.MULTILINE)
_BLOCK_LINE_SOURCE_MAP_RE = re.compile(
    r"^[ \t]*/\*[#@][ \t]*sourceMappingURL[ \t]*=[^\r\n]*?\*/[ \t]*(?:\r?\n|$)", re.MULTILINE
)
_BLOCK_INLINE_SOURCE_MAP_RE = re.compile(r"[ \t]*/\*[#@][ \t]*sourceMappingURL[ \t]*=[^\r\n]*?\*/")
_SHIPPING_TEXT_SUFFIXES = (".js", ".mjs", ".cjs", ".html", ".htm", ".json", ".css")
_BROTLI_RECOMPRESS_SCRIPT = (
    "const fs=require('fs'),zlib=require('zlib');"
    "const raw=fs.readFileSync(process.argv[1]);"
    "const br=zlib.brotliCompressSync(raw,{params:{[zlib.constants.BROTLI_PARAM_QUALITY]:11}});"
    "fs.writeFileSync(process.argv[2],br);"
    "const back=zlib.brotliDecompressSync(fs.readFileSync(process.argv[2]));"
    "if(!back.equals(raw)||back.includes(Buffer.from('sourceMappingURL'))){process.exit(2);}"
)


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
        ("world_resources", resources), ("world", "world"), ("resources", resources), ("runtime", "runtime"))
        if name != "halo" or _has_halo(manifest)]
    if not paths or paths[0] != manifest["buildId"] or selected != expected:
        raise ValueError("link inputs outside the selected Web SDK")
    return {p.relative_to(sdk).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest() for p in selected}


def _link(linkmap: Path, managed: bool, *, halo: bool = True) -> None:
    symbols = linkmap.read_text(encoding="utf-8", errors="replace")
    expected = {"runtime", "language", "world", "resources", "world_resources", "graphics"}
    if halo:
        expected.add("halo")
    if managed:
        expected.add("web_bridge")
    archives = set(re.findall(r"(?:lib)?nova_([a-z_]+)\.a\(", symbols))
    entries = set(re.findall(r"^\s*-\s+[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+(\w+)[ \t]*$", symbols, re.MULTILINE))
    if archives != expected or any(name.startswith("mono_wasm_") for name in entries) != managed:
        raise ValueError(f"Web link does not match the requested runtime and SDK: {linkmap}")
    for symbol in ("NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop", "NovaLangBind"):
        if symbol not in entries:
            raise ValueError(f"missing Web entry {symbol} in {linkmap}")


def _strip_shipping_source_map_directives(framework: Path, build_node: Path) -> list[str]:
    """Strip dangling sourceMappingURL directives from shipping _framework JS and compressed siblings."""
    if not framework.is_dir():
        raise ValueError(f"missing _framework directory: {framework}")
    map_files = sorted(
        p.relative_to(framework).as_posix()
        for p in framework.rglob("*")
        if p.is_file() and p.name.lower().endswith((".map", ".map.gz", ".map.br"))
    )
    if map_files:
        raise ValueError(f"shipping _framework contains source map file(s): {map_files}")

    loader = framework / "dotnet.js"
    if not loader.is_file():
        raise ValueError("missing _framework/dotnet.js")
    loader_text = loader.read_text(encoding="utf-8")
    blocks = re.findall(r"/\*json-start\*/(.*?)/\*json-end\*/", loader_text, re.DOTALL)
    if len(blocks) != 1:
        raise ValueError("missing or ambiguous boot config in _framework/dotnet.js")
    try:
        boot = json.loads(blocks[0])
    except json.JSONDecodeError as error:
        raise ValueError("invalid boot config JSON in _framework/dotnet.js") from error
    if not isinstance(boot, dict) or not isinstance(boot.get("resources"), dict):
        raise ValueError("invalid resources section in _framework/dotnet.js")
    resources = boot["resources"]
    js_runtime = resources.get("jsModuleRuntime")
    if not isinstance(js_runtime, list) or not js_runtime or not all(isinstance(item, dict) for item in js_runtime):
        raise ValueError("missing or invalid resources.jsModuleRuntime in _framework/dotnet.js")
    for entry in js_runtime:
        if "hash" in entry:
            raise ValueError(f"integrity hash declared on jsModuleRuntime entry in dotnet.js: {entry.get('name')!r}")

    hashed_resources: set[str] = set()
    for items in resources.values():
        if isinstance(items, list):
            for item in items:
                if isinstance(item, dict) and "hash" in item and isinstance(item.get("name"), str):
                    hashed_resources.add(item["name"])

    node_env = os.environ.copy()
    node_env.pop("NODE_OPTIONS", None)
    node_env.pop("NODE_PATH", None)

    stripped_files: list[str] = []
    for js_path in sorted(p for p in framework.rglob("*.js") if p.is_file()):
        original_text = js_path.read_bytes().decode("utf-8")
        if not _SOURCE_MAP_DIRECTIVE_RE.search(original_text):
            continue
        if js_path.name in hashed_resources:
            raise ValueError(f"cannot strip {js_path.name}: integrity hash declared in _framework/dotnet.js")
        stripped = _LINE_SOURCE_MAP_RE.sub("", original_text)
        stripped = _BLOCK_LINE_SOURCE_MAP_RE.sub("", stripped)
        stripped = _BLOCK_INLINE_SOURCE_MAP_RE.sub("", stripped)
        if stripped == original_text or "sourceMappingURL" in stripped:
            raise ValueError(f"failed to strip sourceMappingURL cleanly from {js_path.name}")
        stripped_bytes = stripped.encode("utf-8")
        js_path.write_bytes(stripped_bytes)
        if b"sourceMappingURL" in js_path.read_bytes():
            raise ValueError(f"residual sourceMappingURL in {js_path.name}")

        gz_path = js_path.with_name(js_path.name + ".gz")
        if gz_path.is_file():
            gz_path.write_bytes(gzip.compress(stripped_bytes, compresslevel=9, mtime=0))
            decompressed_gz = gzip.decompress(gz_path.read_bytes())
            if decompressed_gz != stripped_bytes or b"sourceMappingURL" in decompressed_gz:
                raise ValueError(f"gzip round-trip verification failed for {gz_path.name}")

        br_path = js_path.with_name(js_path.name + ".br")
        if br_path.is_file():
            proc = subprocess.run(
                [str(build_node), "-e", _BROTLI_RECOMPRESS_SCRIPT, str(js_path), str(br_path)],
                env=node_env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=120,
            )
            if proc.returncode != 0:
                detail = proc.stderr.decode("utf-8", errors="replace").strip()
                raise RuntimeError(f"brotli recompression failed for {br_path.name} ({proc.returncode}): {detail}")

        stripped_files.append(js_path.relative_to(framework).as_posix())
    return stripped_files


def _check_shipping_source_maps(output: Path) -> None:
    """Reject packaged .map files and sourceMappingURL directives in shipping web assets."""
    for path in sorted(output.rglob("*")):
        if not path.is_file():
            continue
        rel = path.relative_to(output)
        name_lower = path.name.lower()
        suffix = path.suffix.lower()
        if name_lower.endswith((".map", ".map.gz", ".map.br")):
            raise ValueError(f"source map file in shipping output: {rel}")
        if suffix in _SHIPPING_TEXT_SUFFIXES:
            decoded = path.read_bytes().decode("utf-8", errors="replace")
            if _SOURCE_MAP_DIRECTIVE_RE.search(decoded):
                raise ValueError(f"sourceMappingURL directive in shipping output: {rel}")
        elif suffix == ".gz":
            inner_suffix = Path(name_lower[:-3]).suffix
            if inner_suffix in _SHIPPING_TEXT_SUFFIXES:
                try:
                    decompressed = gzip.decompress(path.read_bytes()).decode("utf-8", errors="replace")
                except OSError as error:
                    raise ValueError(f"corrupt gzip file in shipping output: {rel}") from error
                if _SOURCE_MAP_DIRECTIVE_RE.search(decompressed):
                    raise ValueError(f"sourceMappingURL directive in shipping output: {rel}")


def _check_paths(output: Path, roots, *, development: bool = True) -> None:
    """Reject local filenames in generated code and manifests before publication.

    In shipping builds (development=False), also reject packaged .map files
    and sourceMappingURL directives in plain or gzipped web assets.
    """
    prefixes = {root.as_posix().rstrip("/").casefold() + "/" for root in roots}
    prefixes.discard("/")
    # Scan the originals. The SDK also ships gzip and Brotli encodings of these files.
    for path in sorted(output.rglob("*")):
        if not path.is_file():
            continue
        rel = path.relative_to(output)
        suffix = path.suffix.lower()
        if suffix in (".wasm", ".js", ".html", ".json"):
            decoded = path.read_bytes().decode("utf-8", errors="replace")
            text = decoded.casefold().replace("\\\\", "/").replace("\\/", "/").replace("\\", "/")
            if re.search(r"(?<![a-z0-9])[a-z]:/(?!/)", text) or any(prefix in text for prefix in prefixes):
                raise ValueError(f"local build path in {rel}")
    if not development:
        _check_shipping_source_maps(output)


def _demand_by_slot(output: Path) -> str:
    """One digit per staged delivery. The common driver validates catalog pins and pack contents."""
    digits = []
    for slot in ("p", "q"):
        folder = output / slot
        if slot == "q" and not folder.exists():
            break
        for name in ("delivery.json", "catalog.json", "startup.pack"):
            if not (folder / name).is_file():
                raise ValueError(f"missing Web content {slot}/{name}")
        digits.append("1" if (folder / "onDemand.pack").is_file() else "0")
    return "".join(digits)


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
    demand_by_slot = _demand_by_slot(output)
    with cmake_work(work, cache=options["cache"]) as scratch:
        return _build(source, sdk, work, output, managed, development, build_id, options, manifest, scratch,
                      demand_by_slot)


def _build(source, sdk, work, output, managed, development, build_id, options, manifest, scratch, demand_by_slot):
    env = _environment(scratch, options)
    logs = work / "logs"
    logs.mkdir()

    def run(label, *argv, cwd=scratch):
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
        f"-DNOVA_LIBRARY_MANAGED={int(managed)}", f"-DNOVA_WEB_DEMAND_BY_SLOT={demand_by_slot}")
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
    _link(linkmap, managed, halo=_has_halo(manifest))
    result["map"] = linkmap.relative_to(work).as_posix()
    if managed:
        shutil.copytree(framework, output / "_framework")
        if not development:
            _strip_shipping_source_map_directives(output / "_framework", node)
    else:
        for name in ("nova.js", "nova.wasm"):
            shutil.copyfile(site / name, output / name)
    for name in ("index.html", "main.js", "bootstrap.js"):
        shutil.copyfile(site / name, output / name)
    roots = [source, sdk, work, output, em, node.parent, options["cache"], scratch]
    if managed:
        roots.extend([options["dotnet"].parent, options["feed"]])
    _check_paths(output, roots)
    if not development:
        _check_shipping_source_maps(output)
    return result
