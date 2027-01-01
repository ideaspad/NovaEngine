"""Windows x64 backend for the installed Nova library project builder.

The driver supplies isolated inputs and publishes app/ only on success. Build
the two profiles with equally optimized native code. The selected SDK and game
configuration distinguish them. A native package never needs a dotnet tool.
"""
from __future__ import annotations

from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

from .cmake_work import cmake_work
from .platform import _has_halo, _plain


_ENTRY_CHECK = """// Bind by signature at compile time before exposing the unmanaged entry to CoreCLR.
internal static unsafe class NovaEntryContract
{
    internal static delegate* unmanaged[Cdecl]<nint, Nova.Language.NovaLangGame*, uint> Resolve()
        => &Desktop.Game.Enter;
}
"""
_MANAGED_FILES = ("Game.dll", "Game.runtimeconfig.json", "Game.deps.json")
_SHIPPING_EXCLUDED_EXACT = frozenset({
    "createdump.exe",
    "mscordbi.dll",
    "mscordaccore.dll",
    "clretwrc.dll",
    "clrgcexp.dll",
    "msquic.dll",
    "system.io.compression.native.dll",
})
_SHIPPING_EXCLUDED_PREFIXES = (
    "mscordaccore_",
    "microsoft.diasymreader.native",
)


def is_shipping_excluded_runtime_file(name: str) -> bool:
    """Return True if a Microsoft.NETCore.App file is excluded from shipping builds."""
    leaf = Path(name).name.casefold()
    if leaf in _SHIPPING_EXCLUDED_EXACT:
        return True
    return any(leaf.startswith(prefix) and leaf.endswith(".dll")
               for prefix in _SHIPPING_EXCLUDED_PREFIXES)


def expected_framework_files(source_files: dict[str, str], development: bool) -> dict[str, str]:
    """Return the expected framework file digest map for development or shipping."""
    if development:
        return dict(source_files)
    return {
        rel: digest
        for rel, digest in source_files.items()
        if not is_shipping_excluded_runtime_file(rel)
    }


def _shipping_ignore(_directory: str, names: list[str]) -> set[str]:
    return {name for name in names if is_shipping_excluded_runtime_file(name)}


def _verify_shipping_runtime_clean(runtime_dir: Path) -> None:
    forbidden = sorted(
        path.relative_to(runtime_dir).as_posix()
        for path in runtime_dir.rglob("*")
        if path.is_file() and is_shipping_excluded_runtime_file(path.name)
    )
    _require(not forbidden,
             f"shipping dotnet runtime contains excluded debug/diagnostic binaries: {forbidden}")


def _require(ok, message):
    if not ok:
        raise ValueError(message)


def _tools(work, jobs):
    env = os.environ.copy()
    temporary = work / "temp"
    temporary.mkdir()
    env.update(TMP=str(temporary), TEMP=str(temporary), VSLANG="1033", DOTNET_PROCESSOR_COUNT=str(jobs))

    def invoke(label, *args, cwd=work):
        command = list(map(str, args))
        log = work / (label + ".log")
        with log.open("xb") as output:
            result = subprocess.run(command, cwd=cwd, env=env, stdout=output, stderr=subprocess.STDOUT)
        with (work / "commands.jsonl").open("a", encoding="utf-8") as stream:
            stream.write(json.dumps({"argv": command, "cwd": str(cwd), "log": log.name,
                                     "returncode": result.returncode}) + "\n")
        if result.returncode:
            raise RuntimeError(f"{label} exited {result.returncode}, see {log}")
        return log.read_text(encoding="utf-8-sig", errors="replace")

    return env, invoke


def _package_paths(sdk, managed, development):
    resources = "resources" if development else "resources/ship"
    if not development:
        original = sdk / "resources/lib/nova_resources.lib"
        stripped = sdk / resources / "lib/nova_resources.lib"
        bridge = sdk / resources / "lib/nova_world_resources.lib"
        _require(original.is_file() and stripped.is_file() and bridge.is_file(),
                 "incomplete Windows shipping resources SDK")
        _require(stripped.read_bytes() != original.read_bytes(), "shipping resources reuse the development archive")
    folders = {"Graphics": "graphics/dev" if development else "graphics/ship",
               "World": "world", "Resources": resources, "Runtime": "runtime",
               "Halo": "ship", "Language": "language"}
    manifest = json.loads((sdk / "language/share/NovaLanguage/manifest.json").read_bytes())
    if not _has_halo(manifest):
        del folders["Halo"]
    if managed:
        folders["CoreClr"] = "coreclr"
    flags = []
    for name, folder in folders.items():
        location = sdk / folder / "lib/cmake" / ("Nova" + name)
        _require((location / f"Nova{name}Config.cmake").is_file(), f"missing Nova{name} SDK")
        flags.append(f"-DNova{name}_DIR:PATH={location.as_posix()}")
    archives = [sdk / folder / "lib" / ("nova_" + name.lower() + ".lib") for name, folder in folders.items()]
    archives.insert(1, sdk / resources / "lib/nova_world_resources.lib")
    return flags, archives


def _verify_packages(sdk, native, archives):
    selected = (native / "packages.txt").read_text(encoding="utf-8").splitlines()
    metadata = json.loads((sdk / "language/share/NovaLanguage/manifest.json").read_bytes())
    _require(len(selected) == 1 + len(archives) and re.fullmatch("[0-9a-f]{64}", selected[0])
             and metadata.get("platform") == "windows" and metadata.get("callConvention") == "cdecl"
             and metadata.get("buildId") == selected[0], "incompatible Windows language SDK")
    _require([Path(name).resolve(strict=True) for name in selected[1:]] == archives,
             "link inputs outside the selected Windows SDK")
    return selected[0]


def _runtime(root):
    # The x64 dotnet distribution installs one versioned framework and host
    # resolver per patch. Use the newest matching .NET 10 pair, without PATH
    # lookup or an unversioned global runtime dependency at game startup.
    shared = root / "shared/Microsoft.NETCore.App"
    versions = [p.name for p in shared.iterdir()
                if p.is_dir() and re.fullmatch(r"10\.0\.\d+", p.name)]
    _require(versions, "missing Microsoft.NETCore.App 10.0 runtime")
    version = max(versions, key=lambda value: int(value.split(".")[-1]))
    fxr = Path("host/fxr") / version / "hostfxr.dll"
    framework = Path("shared/Microsoft.NETCore.App") / version
    for name in (fxr, framework / "hostpolicy.dll", framework / "coreclr.dll",
                 framework / "System.Private.CoreLib.dll", framework / "clrjit.dll",
                 "LICENSE.txt", "ThirdPartyNotices.txt"):
        _require((root / name).is_file(), f"incomplete app-local .NET runtime at {name}")
    return version, fxr, framework


def _check_host(link_map, imports, managed):
    """Keep the CLR loader optional. The managed adapter loads app-local hostfxr explicitly."""
    symbols = link_map.read_bytes()
    for marker in (b"nova_coreclr:coreclr.cpp.obj", b"coreclr_launcher.cpp.obj"):
        _require((marker in symbols) == managed, "CoreCLR linker selection mismatch")
    dependencies = {line.strip().lower() for line in imports.splitlines()}
    _require(not dependencies.intersection({"hostfxr.dll", "hostpolicy.dll", "coreclr.dll",
                                            "clr.dll", "mscoree.dll"}), "unexpected direct CLR import")


def _game_identity(output, fxr):
    lines = ['#pragma once', 'namespace nova::coreclr {',
             f'inline constexpr wchar_t kHostFxrRelative[] = L"dotnet/{fxr.as_posix()}";']
    for name, field in zip(_MANAGED_FILES, ("Assembly", "Settings", "Dependencies"), strict=True):
        digest = sha256((output / name).read_bytes()).digest()
        lines.append(f"inline constexpr unsigned char k{field}Digest[] = {{")
        for start in range(0, len(digest), 16):
            lines.append("    " + ", ".join(f"0x{i:02x}" for i in digest[start:start + 16]) + ",")
        lines.append("};")
    lines.append("} // namespace nova::coreclr")
    return "\n".join(lines) + "\n"


def _managed(source, sdk, work, native, output, options, env, invoke, development):
    dotnet = Path(options["dotnet"]).resolve(strict=True)
    _require(dotnet.is_file() and dotnet.name.lower() == "dotnet.exe", "expect the x64 dotnet.exe path")
    root = dotnet.parent
    version, fxr, framework = _runtime(root)
    home = work / "dotnet-home"
    home.mkdir()
    env.update(DOTNET_ROOT=str(root), DOTNET_CLI_HOME=str(home), DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_ADD_GLOBAL_TOOLS_TO_PATH="0", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
               MSBUILDDISABLENODEREUSE="1", NUGET_PACKAGES=str(home / "packages"),
               NUGET_HTTP_CACHE_PATH=str(home / "http"), APPDATA=str(home / "roaming"),
               LOCALAPPDATA=str(home / "local"))
    tool = invoke("dotnet", dotnet, "--version").strip()
    _require(re.fullmatch(r"10\.0\.\d+", tool), "expected a .NET 10 SDK")
    # All inputs come from the installed SDK. Restore never requires an
    # external package source, including the optional Web feed.
    config = work / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>\n", "utf-8")
    entry = work / "Entry.g.cs"
    entry.write_text(_ENTRY_CHECK, "utf-8")
    assemblies = work / "assemblies"
    # The shared template sets DebugType=none. Override it only for a development
    # build, keeping the original document paths under the package's src/project.
    debug_flags = ("-p:DebugType=portable", "-p:DebugSymbols=true", "-p:Optimize=false") if development else ()
    invoke("managed", dotnet, "build", source / "windows/Game.csproj",
           "--configuration", "Debug" if development else "Release", *debug_flags,
           "--output", assemblies, f"-p:RestoreConfigFile={config}", "--disable-build-servers", "-m:1",
           "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
           "-p:UseSharedCompilation=false", f"-p:BaseIntermediateOutputPath={(work / 'obj').as_posix()}/",
           f"-p:NovaSdkDir={(sdk / 'language/share/NovaLanguage').as_posix()}",
           f"-p:NovaRuntimeVersion={version}", f"-p:NovaEntryCheck={entry.as_posix()}")
    settings = json.loads((assemblies / "Game.runtimeconfig.json").read_bytes())["runtimeOptions"]
    _require(settings.get("rollForward") == "Disable"
             and settings.get("framework") == {"name": "Microsoft.NETCore.App", "version": version},
             "the game must require the packaged .NET runtime version")
    runtime = output / "dotnet"
    shutil.copytree(root / framework, runtime / framework,
                    ignore=None if development else _shipping_ignore)
    (runtime / fxr).parent.mkdir(parents=True)
    for path in (fxr, "LICENSE.txt", "ThirdPartyNotices.txt"):
        shutil.copyfile(root / path, runtime / path)
    if not development:
        _verify_shipping_runtime_clean(runtime)
    for name in _MANAGED_FILES:
        shutil.copyfile(assemblies / name, output / name)
    if development:
        shutil.copyfile(assemblies / "Game.pdb", output / "Game.pdb")
    (native / "game_identity.hpp").write_text(_game_identity(output, fxr), "utf-8")
    return {"version": version, "sdk": tool, "mode": "app-local-jit", "trimmed": False,
            "hostfxr": "dotnet/" + fxr.as_posix()}


def _check_staging(output: Path, development: bool) -> None:
    # The driver pins each delivery before and after compilation. Reject a
    # missing base or a partial second slot before starting any compiler.
    slots = {path.name for path in output.iterdir()}
    _require(slots in ({"p"}, {"p", "q"}), "use a fresh Windows content directory with a base delivery")
    required = {"delivery.json", "catalog.json", "startup.pack"}
    if development:
        required.add("sources.json")
    for slot in slots:
        folder = output / slot
        _plain(folder)
        _require(folder.is_dir(), f"invalid Windows content directory {slot}")
        names = set()
        for path in folder.iterdir():
            _plain(path)
            _require(path.is_file(), f"unexpected Windows content directory {path}")
            names.add(path.name)
        _require(names in (required, required | {"onDemand.pack"}), f"invalid Windows content files in {slot}")


def build(*, source: Path, sdk: Path, work: Path, output: Path, managed: bool,
          development: bool, build_id: str, options: dict) -> dict:
    """Compile exactly one Windows package. Do not execute it or open a window."""
    _require(type(managed) is bool and type(development) is bool and re.fullmatch("[0-9a-f]{64}", build_id),
             "invalid Windows build identity")
    jobs = options.get("jobs", 2)
    _require(type(jobs) is int and jobs > 0, "invalid build parallelism")
    source, sdk, work, output = (p.resolve(strict=True) for p in (source, sdk, work, output))
    _require(not any(work.iterdir()), "use a fresh work directory")
    _check_staging(output, development)
    flags, archives = _package_paths(sdk, managed, development)
    env, invoke = _tools(work, jobs)
    native = work / "native"
    with cmake_work(work) as cwd:
        invoke("configure", "cmake", "-S", source / "windows", "-B", native, "-G", "Ninja",
               "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
               f"-DNOVA_LIBRARY_BUILD_ID={build_id}", f"-DNOVA_LIBRARY_MANAGED={int(managed)}",
               f"-DNOVA_LIBRARY_DEVELOPMENT={int(development)}", *flags, cwd=cwd)
    language_id = _verify_packages(sdk, native, archives)
    runtime = (_managed(source, sdk, work, native, output, options, env, invoke, development)
               if managed else None)
    invoke("compile", "cmake", "--build", native, "--verbose", "--parallel", jobs)
    program = native / "NovaGame.exe"
    link_map = native / "NovaGame.map"
    _require(link_map.stat().st_size, "missing MSVC link map")
    imports = invoke("imports", "dumpbin", "/nologo", "/dependents", program)
    invoke("exports", "dumpbin", "/nologo", "/exports", program)
    _check_host(link_map, imports, managed)
    shutil.copyfile(program, output / program.name)
    return {"entry": program.name, "map": link_map.relative_to(work).as_posix(),
            "languageBuildId": language_id, "runtime": runtime, "backend": "d3d12",
            "archives": {p.relative_to(sdk).as_posix(): sha256(p.read_bytes()).hexdigest() for p in archives}}
