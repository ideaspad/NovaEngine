"""Build against two immutable Play installations, never engine-private headers."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from capture import HERE, ROOT, compiler, project, project_sdk, require, save, sdk_manifest, sha

sys.path.insert(0, str(ROOT / "tests/refactor/native"))
from link_audit import audit


PROGRAM_FILES = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)"))
VCVARS = PROGRAM_FILES / "Microsoft Visual Studio/18/BuildTools/VC/Auxiliary/Build/vcvars64.bat"
LAYOUT = {
    "direct": ("direct", "resources", "runtime"),
    "Bridge": ("direct", "resources", "runtime"),
    "native": ("world", "runtime"),
    "observe": ("graphics/dev", "resources", "world", "runtime"),
}


def environment(work, vcvars):
    require(vcvars.is_file(), f"vcvars64.bat required: {vcvars}")
    env = {k: v for k, v in os.environ.items() if k.upper() not in {
        "CL", "_CL_", "LINK", "_LINK_", "LIB", "LIBPATH", "INCLUDE", "VSCMD_VER"}}
    env.update(TEMP=str(work), TMP=str(work), VSLANG="1033", VSCMD_SKIP_SENDTELEMETRY="1")
    env["BATCH_VC"] = str(vcvars)
    # Only SET emits UTF-16. Changing the code page for vcvars itself can break kit discovery.
    command = 'cmd.exe /d /c call "%BATCH_VC%" >nul && "%SystemRoot%\\System32\\cmd.exe" /d /u /c set'
    result = subprocess.run(command, cwd=work,
                            env=env, capture_output=True, timeout=90)
    require(result.returncode == 0, f"vcvars64.bat failed: {result.stderr!r}")
    values = (row.split("=", 1) for row in result.stdout.decode("utf-16le").splitlines()
              if "=" in row and not row.startswith("="))
    ready = {key.upper(): value for key, value in values}
    require(ready["TEMP"] == ready["TMP"] == str(work), "temporary directory encoding changed")
    # Build Tools may be installed independently of Windows Kits registration.
    kit = PROGRAM_FILES / "Windows Kits/10"
    for key, paths in (("INCLUDE", ["Include/10.0.26100.0/" + p for p in ("shared", "ucrt", "um")]),
                       ("LIB", ["Lib/10.0.26100.0/" + p + "/x64" for p in ("ucrt", "um")])):
        ready[key] += ";" + ";".join(str(kit / item) for item in paths)
    return ready


def run_tool(work, env, command, *, reject=False):
    exe = shutil.which(command[0], path=env["PATH"])
    require(exe, f"{command[0]} missing after vcvars64")
    step = subprocess.run([exe, *command[1:]], cwd=work, env=env, capture_output=True, timeout=180)
    text = (step.stdout + step.stderr).decode("utf-8", errors="replace")
    require(bool(step.returncode) == reject, f"{command[0]} exited {step.returncode}\n{text}")
    return text


def audit_links(folder):
    proof = {}
    for name in LAYOUT:
        command = (folder / f"{name}.link.txt").read_text(encoding="utf-8")
        imports = (folder / f"{name}.imports.txt").read_text(encoding="utf-8")
        mapping = (folder / f"{name}.map").read_bytes().decode("ascii", errors="replace")
        deps = json.loads((folder / f"{name}.deps.json").read_bytes())["Data"]["Includes"]
        paths = [Path(file.replace("\\", "/")) for file in deps]
        headers = sorted({path.name for path in paths if path.parent.name.lower() == "nova"})
        direct = name in ("direct", "Bridge")
        violations = audit(command, mapping, imports)
        uses_store = "Store@world@" in mapping or any("@world@nova@@" in line and "UStore@12@" in line
                                                      for line in mapping.splitlines())
        has_direct = "?Draw@direct@nova@@" in mapping
        require(uses_store != direct and has_direct == direct, f"unexpected linkage: {name}")
        if direct:
            require(not violations and "direct.hpp" in headers and "world.hpp" not in headers,
                    f"{name}: {violations}, {headers}")
        else:
            require("world.hpp" in headers and "nova_world.lib" in command, f"lost World: {name}")
            require(not [item for item in violations if "world" not in item.lower()], f"{name}: {violations}")
            symbol = "?Draw@graphics@nova@@" if name == "observe" else "?StageTransform@world@nova@@"
            require(symbol in mapping, f"missing {symbol}")
        proof[name] = dict(headers=headers, worldStore=uses_store, directDraw=has_direct,
                           refCore01Diagnostics=violations,
                           files={tail: sha(folder / f"{name}.{tail}") for tail in
                                  ("map", "deps.json", "link.txt", "imports.txt", "obj",
                                   "dll" if name == "Bridge" else "exe")})
    missing = (folder / "observe.without-world.txt").read_text(encoding="utf-8")
    require("LNK" in missing and "world" in missing.lower(), "missing control link evidence")
    return proof


def native(sdk, folder, vcvars):
    env = environment(folder, vcvars)
    for name, components in LAYOUT.items():
        root = sdk / ("native-sdk" if "direct" in components else "kit/sdk")
        includes = ["/I" + str(root / item / "include") for item in components]
        libraries = [str(root / item / "lib" / ("nova_" + item.split("/")[0] + ".lib")) for item in components]
        if name == "observe":
            libraries.append(str(root / "resources/lib/nova_world_resources.lib"))
        if name != "native":
            libraries.extend(["d3d12.lib", "dxgi.lib", "user32.lib"])
        source = HERE / ("observe.cpp" if name == "observe" else "batch.cpp")
        obj = name + ".obj"
        flags = ["cl.exe", "/nologo", "/std:c++20", "/O2", "/MD", "/EHs-c-", "/GR-", "/permissive-",
                 "/utf-8", "/W4", "/WX", "/D_HAS_EXCEPTIONS=0", "/D_WIN32_WINNT=0x0a00",
                 "/DNOVA_" + name.upper(), "/c", "/Fo" + obj, "/sourceDependencies", name + ".deps.json"]
        command = [*flags, *includes, str(source)]
        if name == "native":
            for header in ("packet.hpp", "world_probe.hpp", "heap_probe.hpp"):
                unit = (folder / (header + ".cpp"))
                unit.write_bytes(f'#include "{header}"\n'.encode("ascii"))
                run_tool(folder, env, [*flags[:flags.index("/c")], "/Zs", *includes, "/I" + str(HERE), str(unit)])
        run_tool(folder, env, command)
        binary = name + (".dll" if name == "Bridge" else ".exe")
        link = ["link.exe", "/NOLOGO", "/MACHINE:X64", "/OPT:REF", "/INCREMENTAL:NO", "/OUT:" + binary,
                "/MAP:" + name + ".map", obj, *libraries]
        if name == "Bridge":
            link.append("/DLL")
        if name == "observe":
            subset = [arg for arg in link if not arg.endswith("nova_world.lib")]
            log = run_tool(folder, env, subset, reject=True)
            (folder / "observe.without-world.txt").write_text(subprocess.list2cmdline(subset) + "\n" + log,
                                                             encoding="utf-8")
        run_tool(folder, env, link)
        imports = run_tool(folder, env, ["dumpbin.exe", "/imports", binary])
        for key, value in (("link", subprocess.list2cmdline(link)), ("compile", subprocess.list2cmdline(command)),
                           ("imports", imports)):
            (folder / f"{name}.{key}.txt").write_text(value, encoding="utf-8")
    return audit_links(folder)


def managed(typesdk, out, dotnet):
    work = out / "work/managed"
    work.mkdir(parents=True)
    refs = ("Nova.Scene", "Nova.Language")
    for name in refs:
        shutil.copyfile(typesdk / (name + ".dll"), work / (name + ".dll"))
    shutil.copyfile(HERE / "Managed.cs", work / "Managed.cs")
    release = project(work, "Managed", ["Managed.cs"], refs)
    (work / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    compiler._version(work, dotnet, target=True)
    compiler._compile(work, dotnet, release, "managed_build")
    for name in ("Managed.dll", "Managed.runtimeconfig.json", "Managed.deps.json", "Nova.Language.dll", "Nova.Scene.dll"):
        shutil.copyfile(work / "bin/Release/net10.0" / name, out / "bin" / name)


def build(sdk, typesdk, out, dotnet, vcvars):
    old = sdk_manifest.verify(sdk)
    info = project_sdk.verify(typesdk)
    require(info["sourcePin"] == old["installPin"], "incompatible Play SDKs")
    folder = out / "bin"
    folder.mkdir()
    links = native(sdk, folder, vcvars)
    managed(typesdk, out, dotnet)
    for file in ("Nova.Scene.dll", "Nova.Language.dll"):
        require(sha(folder / file) == info["files"][file], f"mismatched runtime assembly {file}")
    require(sdk_manifest.verify(sdk) == old and project_sdk.verify(typesdk) == info, "changed SDK")
    save(out / "dependencies.json", dict(native=links, sdkPin=old["installPin"], projectPin=sha(typesdk / "project-sdk.json"),
                                         managed={f.name: sha(f) for f in sorted(folder.glob("*.dll"))}))
