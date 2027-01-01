"""PLVIEW-03. Reproduce the two E4 failures and check the new Windows CPU path.
No display, OS input or GPU work. Use a fresh external output directory.
"""
import argparse
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
from types import SimpleNamespace


HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
AUDIT = REPO / "tests/refactor/effects/compose/native.py"
native = SimpleNamespace(**runpy.run_path(str(AUDIT)))
require, digest = native.require, native.digest


def write(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", "utf-8")


class Runner(native.embed.Run):
    """Reuse the installation probes and log format with the selected x64 MSVC toolset."""

    def __init__(self, work, vs, dotnet):
        self.work = work
        self.logs = work / "logs"
        self.logs.mkdir()
        temp = work / "temp"
        temp.mkdir()
        system = Path(os.environ["SystemRoot"])
        tools = [Path(shutil.which(x)).parent for x in ("cmake", "ninja")]
        self.env = {key: os.environ[key] for key in (
            "SYSTEMROOT", "COMSPEC", "WINDIR", "PROGRAMDATA", "PROGRAMFILES", "PROGRAMFILES(X86)",
            "PROGRAMW6432", "PATHEXT", "SYSTEMDRIVE", "PROCESSOR_ARCHITECTURE") if key in os.environ}
        self.env.update(PATH=os.pathsep.join(map(str, [system / "System32", system, *tools])),
                        TEMP=str(temp), TMP=str(temp), USERPROFILE=str(temp), VSLANG="1033",
                        NOVA_VCVARS=str(vs / "VC/Auxiliary/Build/vcvars64.bat"))
        variables = subprocess.check_output(
            '"%s" /d /u /c call "%%NOVA_VCVARS%%" >nul && set' % self.env["COMSPEC"],
            cwd=work, env=self.env, encoding="utf-16-le")
        for line in variables.splitlines():
            name, _, value = line.partition("=")
            if name.upper() in ("PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"):
                self.env[name.upper()] = value
        cl = Path(shutil.which("cl.exe", path=self.env["PATH"])).resolve(strict=True)
        require(cl.is_relative_to(vs) and cl.parent.name.lower() == "x64", "Wrong compiler or architecture")
        self.env.update(APPDATA=str(temp / "roaming"), LOCALAPPDATA=str(temp / "local"),
                        DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(temp / "dotnet"),
                        NUGET_PACKAGES=str(temp / "nuget"), NUGET_HTTP_CACHE_PATH=str(temp / "http"),
                        DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1", DOTNET_CLI_USE_MSBUILD_SERVER="0",
                        DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                        MSBUILDDISABLENODEREUSE="1", MSBuildEnableWorkloadResolver="false")
        (work / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
        self.versions = {"cl": str(cl), "vc": self.env["VCTOOLSVERSION"], "windows": self.env["WINDOWSSDKVERSION"],
                         "cmake": self("cmake", "cmake", "--version").splitlines()[0],
                         "ninja": self("ninja", "ninja", "--version").strip(),
                         "dotnet": self("dotnet", dotnet, "--version").strip()}
        require(self.versions["dotnet"].startswith("10."), "Choose a .NET 10 SDK")


def native_checks(run):
    out = run.work
    checks = native.gfx.lifetime
    sdk = out / "glyphs"
    for name, source, prefix, options in [
        ("glyph", REPO / "engine/rendering/glyphs", sdk, ["-DCMAKE_SHARED_LINKER_FLAGS=/MAP"]),
        ("ui", REPO / "engine/ui/library", out / "ui", ["-DNOVA_UI_BINDING=ON", "-DNOVA_UI_CONTROLS=ON",
            "-DNOVA_UI_TEXT_WIN32=ON", "-DNOVA_UI_IME_WIN32=ON"])]:
        build = out / (name + "-build")
        run(name + "-configure", "cmake", "-S", source, "-B", build, *checks.OPTIONS, *options)
        checks.compile_checked(run, name, build, source)
        run(name + "-install", "cmake", "--install", build, "--prefix", prefix)
    require(native.inventory(sdk).keys() == native.FILES, "Wrong glyph SDK contents")
    image = sdk / native.DLL
    exports = native.exports(run, "glyph", image, {"NovaGlyphRasterize", "NovaGlyphRasterizeLayout"})
    _, imports = native.imports(run, "glyph", image, {"kernel32.dll", "dwrite.dll"})
    require("__imp_DWriteCreateFactory" in (out / "glyph-build/NovaGlyphs.map").read_text(
        encoding="utf-8", errors="replace"), "Missing DirectWrite factory")
    app = out / "consumer"
    app.mkdir()
    (app / "CMakeLists.txt").write_text(native.SMOKE_PROJECT, "utf-8")
    for language in ("c", "cpp"):
        (app / f"only.{language}").write_text("#include <nova/glyphs.h>\n", "utf-8")
    (app / "probe.c").write_text(native.SMOKE, "utf-8")
    legacy = native.probe(run, sdk, "single")
    shutil.copyfile(HERE / "layout.c", app / "probe.c")
    paragraphs = native.probe(run, sdk, "paragraphs")
    return dict(exports=exports, imports=imports, single=legacy, paragraphs=paragraphs,
                glyphs=digest(image), ui=digest(out / "ui/bin/NovaUiBinding.dll"))


def managed_checks(run, kit, sdk, dotnet):
    out = run.work
    old = kit / "sdk"
    project = out / "TextProbe.csproj"
    shutil.copyfile(HERE / project.name, project)
    for name, source, ui, glyphs in (
            ("old", old, old, old), ("new", sdk / "bin", out / "ui/bin", out / "glyphs/bin")):
        dest = out / name
        run("build-" + name, dotnet, "build", project, "-c", "Release", "-o", dest, "-v:q",
            "-p:UseSharedCompilation=false", "-p:NuGetAudit=false", f"-p:Repo={REPO}", f"-p:Kit={kit}",
            f"-p:TypeBin={source}", f"-p:Baseline={str(name == 'old').lower()}",
            f"-p:BaseIntermediateOutputPath={out / ('obj-' + name)}/")
        shutil.copyfile(ui / "NovaUiBinding.dll", dest / "NovaUiBinding.dll")
        shutil.copyfile(glyphs / "NovaGlyphs.dll", dest / "NovaGlyphs.dll")

    shutil.copyfile(kit / "project/types.json", out / "types.json")
    old_results = {}
    for key, text, width, size, lines in (("two", "完成任务领取奖励", 100, 24, 2),
                                         ("long", "完成每日任务领取额外奖励", 84, 20, 3)):
        raw = run("before-" + key, dotnet, out / "old/TextProbe.dll", text, width, size, 4)
        reports = json.loads(raw)["report"]
        fail = reports[1]
        require(fail["exception"].startswith("NotSupportedException: Expected one line") and
                fail["rows"][0]["Lines"] == lines and fail["shown"] == 1 and fail["callback"] == 1 and
                fail["simulatedReceipt"] == "NotPresented", "Old failure did not reproduce")
        old_results[key] = reports
    args = [sdk / "types.json"]
    fresh = json.loads(run("after", dotnet, out / "new/TextProbe.dll", *args))
    cases = {case["name"]: case for case in fresh["cases"]}
    for key in ("two", "long"):
        original = old_results[key][1]
        require(cases[key]["Text"] == original["chunks"][0] and cases[key]["Width"] == original["boxWidth"] and
                len(cases[key]["Lines"]) == original["rows"][0]["Lines"] and cases[key]["ink"] > 0 and
                cases[key]["receipt"] == "Ok", "E4 comparison changed source or geometry")
    mixed = out / "mixed"
    shutil.copytree(out / "new", mixed)
    shutil.copyfile(old / "NovaGlyphs.dll", mixed / "NovaGlyphs.dll")
    prior = json.loads(run("mixed", dotnet, mixed / "TextProbe.dll", *args, "--legacy-glyphs"))
    require(prior["coverage"] == cases["wide"]["coverage"] == old_results["two"][0]["maskSha"],
            "Single-line raster changed")
    return dict(before=old_results, after=fresh, mixed=prior, shipped=native.inventory(out / "new"))


def check_deployment(run, deployed, sdk, dotnet, native_report, managed):
    """Load copies of the window host's two DLLs, keeping the managed client identical."""
    app = run.work / "deployed"
    shutil.copytree(run.work / "new", app)
    for name in ("NovaGlyphs.dll", "NovaUiBinding.dll"):
        shutil.copyfile(deployed / name, app / name)
        require(digest(deployed / name) == digest(app / name), f"Deployment changed during copy: {name}")
    native.exports(run, "deployed", app / "NovaGlyphs.dll", set(native_report["exports"]))
    native.imports(run, "deployed", app / "NovaGlyphs.dll", {"kernel32.dll", "dwrite.dll"})
    for label in ("single", "paragraphs"):
        command = app / f"{label}.exe"
        shutil.copyfile(run.work / label / "glyphs.exe", command)
        require(json.loads(run("deployed-" + label, command)) == native_report[label]["result"],
                f"Deployment changed {label} results")
    actual = json.loads(run("deployed", dotnet, app / "TextProbe.dll", sdk / "types.json"))
    require(actual == managed["after"], "Deployment changed glyphs, events, clipping or recovery")
    return dict(files=native.inventory(app), matchesRebuild=True, result=digest(run.logs / "deployed.log"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("kit", "sdk", "dotnet", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="MSVC x64 installation, defaults to latest Build Tools")
    parser.add_argument("--deployed", type=Path, help="Compare the host's NovaGlyphs.dll and NovaUiBinding.dll")
    args = parser.parse_args()
    kit, sdk, dotnet = [p.resolve(strict=True) for p in (args.kit, args.sdk, args.dotnet)]
    vs = args.vs_root
    if vs is None:
        where = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        path = subprocess.check_output([where, "-latest", "-products", "*", "-utf8", "-requires",
            "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"], encoding="utf-8")
        require(path.strip(), "Specify --vs-root")
        vs = Path(path.strip())
    vs = vs.resolve(strict=True)
    out = args.out.resolve()
    deployed = args.deployed.resolve(strict=True) if args.deployed else None
    require(not any(out.is_relative_to(p) for p in (REPO, sdk, kit, vs, dotnet.parent, deployed) if p),
            "Use a fresh external directory")
    out.mkdir(parents=True, exist_ok=False)
    run = Runner(out, vs, dotnet)
    inputs = [AUDIT, Path(__file__), REPO / "reports/architecture-639675f/probes/TextProbe.cs",
              kit / "project/types.json", sdk / "types.json", *kit.glob("sdk/*.dll"), *sdk.glob("bin/*.dll"),
              *HERE.glob("*.cs"), HERE / "layout.c", HERE / "TextProbe.csproj"]
    if deployed:
        inputs.extend([deployed / "NovaGlyphs.dll", deployed / "NovaUiBinding.dll"])
    for folder in ("engine/rendering/glyphs", "engine/ui/library", "sdk/presentation/ui", "sdk/presentation/vfx/compose"):
        inputs.extend(p for p in (REPO / folder).rglob("*")
                      if p.suffix in {".cs", ".cpp", ".h", ".hpp", ".props", ".in", ".txt"})
    pins = {str(p): digest(p) for p in sorted(inputs)}
    native_report = native_checks(run)
    managed = managed_checks(run, kit, sdk, dotnet)
    host = check_deployment(run, deployed, sdk, dotnet, native_report, managed) if deployed else None
    require(all(pin == digest(Path(p)) for p, pin in pins.items()), "Input changed during execution")
    report = out / "report.json"
    write(report, dict(toolchain=run.versions, inputs=pins, native=native_report, managed=managed, deployed=host,
                       commands=digest(out / "commands.jsonl")))
    frame_pairs = managed["after"]["crossFrame"]
    print(json.dumps(dict(report=str(report), sha256=digest(report), cases=len(managed["after"]["cases"]),
                          clicks=managed["after"]["Clicks"], crossFrameCases=len(frame_pairs),
                          crossFrameClicks=sum(row["Clicks"] for row in frame_pairs),
                          rejected=native_report["paragraphs"]["result"]["rejected"])))


if __name__ == "__main__":
    main()
