"""Standalone RFTYPE-01 run. Keep frozen inputs, commands and rejected candidates."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
TEST = Path("tests/refactor/types")
TOOLS = Path("tools/binding_generator")
ATTRIBUTES = Path("engine/reflection/managed/Nova.Declarations.cs")
NATIVE = Path("tests/library/metadata/halo.json")
SCANNER = Path("scripts/library/check_lib_stl.py")
INPUTS = [TEST / n for n in ("Health.cs", "Consumer.cs", "consumer.cpp", "run_types.py", "test_declarations.py")]
INPUTS += [TOOLS / n for n in ("library_metadata.py", "declared_types.py", "declaration_bindings.py",
                               "managed/ExportDeclarations.cs", "managed/ExportDeclarations.csproj")]
INPUTS += [ATTRIBUTES, NATIVE, NATIVE.with_name("history.json"), SCANNER]


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def save(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


class Runner:
    def __init__(self, out):
        self.work = out.resolve()
        require(not self.work.is_relative_to(ROOT) and not self.work.exists(), "select a new external --out")
        self.work.mkdir(parents=True)
        self.snapshot = self.work / "inputs"
        self.logs = self.work / "logs"
        self.logs.mkdir()
        for path in INPUTS:
            target = self.snapshot / path
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / path, target)
        self.sources = {p.as_posix(): digest(self.snapshot / p) for p in INPUTS}
        save(self.work / "inputs.json", self.sources)
        self.temp = self.work / "temp"
        self.temp.mkdir()
        self.env = dict(os.environ, TMP=str(self.temp), TEMP=str(self.temp), TMPDIR=str(self.temp),
                        DOTNET_CLI_HOME=str(self.temp), NUGET_PACKAGES=str(self.temp / "packages"),
                        NUGET_HTTP_CACHE_PATH=str(self.temp / "http"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                        DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_NOLOGO="1",
                        DOTNET_GENERATE_ASPNET_CERTIFICATE="false", VSLANG="1033", PYTHONUTF8="1")
        self.dotnet = shutil.which("dotnet")
        require(self.dotnet, "missing local .NET SDK")
        self.cases = {}
        self.tools = dict(python=sys.version, host=platform.platform(), architecture=platform.machine(),
                          sdk=self.run("sdk", [self.dotnet, "--version"]).strip())
        if os.name == "nt":
            where = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
            vs = self.run("vs", [where, "-latest", "-products", "*", "-utf8", "-requires",
                                 "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property",
                                 "installationPath"]).strip()
            require(vs, "MSVC x64 not found")
            self.env["NOVA_VCVARS"] = str(Path(vs) / "VC/Auxiliary/Build/vcvars64.bat")
            result = subprocess.check_output(
                f'"{self.env["COMSPEC"]}" /d /u /c call "%NOVA_VCVARS%" >nul && set',
                env=self.env, cwd=self.work, encoding="utf-16-le")
            for line in result.splitlines():
                key, _, value = line.partition("=")
                if key.upper() in {"PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"}:
                    self.env[key.upper()] = value
            if not self.env.get("WINDOWSSDKVERSION", "").strip("\\"):
                # A standalone Build Tools install may omit the registered SDK
                # from vcvars. Select one complete installed header/library pair.
                kits = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10"
                available = [p for p in (kits / "Include").glob("10.*") if (p / "ucrt/stdio.h").is_file()
                             and (kits / "Lib" / p.name / "um/x64/kernel32.lib").is_file()
                             and (kits / "Lib" / p.name / "ucrt/x64/ucrt.lib").is_file()]
                require(available, "missing Windows SDK for x64")
                include = max(available, key=lambda p: tuple(map(int, p.name.split("."))))
                self.env["WINDOWSSDKVERSION"] = include.name
                for part in ("ucrt", "um", "shared"):
                    self.env["INCLUDE"] += os.pathsep + str(include / part)
                for part in ("ucrt", "um"):
                    self.env["LIB"] += os.pathsep + str(kits / "Lib" / include.name / part / "x64")
            self.compiler = shutil.which("cl.exe", path=self.env["PATH"])
            self.tools.update(msvc=self.env["VCTOOLSVERSION"], windowsSDK=self.env["WINDOWSSDKVERSION"])
        else:
            self.compiler = shutil.which(os.getenv("CXX", "c++"))
            self.tools["cxx"] = self.run("cxx", [self.compiler, "--version"]).splitlines()[0]
        require(self.compiler, "missing C++20 compiler")
        save(self.work / "environment.json", self.tools)

    def run(self, name, args, *, error=None):
        command = [str(arg) for arg in args]
        result = subprocess.run(command, env=self.env, cwd=self.work, capture_output=True)
        (self.logs / f"{name}.out").write_bytes(result.stdout)
        (self.logs / f"{name}.err").write_bytes(result.stderr)
        with (self.work / "commands.jsonl").open("a", encoding="utf-8") as log:
            print(json.dumps(dict(name=name, argv=command, expectedError=error, result=result.returncode)), file=log)
        output = result.stdout.decode("utf-8", "replace")
        diagnostic = result.stderr.decode("utf-8", "replace")
        expected = result.returncode == (2 if error else 0) and (not error or error in diagnostic)
        require(expected, f"{name} exited {result.returncode}\n{output}\n{diagnostic}")
        if error:
            self.cases[name] = diagnostic.strip()
        return output

    def dotnet_build(self, name, source):
        artifacts = self.work / (name + "-build")
        self.run(name, [self.dotnet, "build", source, "-c", "Release", "--disable-build-servers",
                        "--artifacts-path", artifacts, "--source", self.temp, "-p:NuGetAudit=false"])
        return artifacts / "bin" / source.stem / "release" / (source.stem + ".dll")

    def extract(self, name, source, error=None):
        self.run(name, [self.dotnet, self.extractor, source], error=error)
        return self.logs / (name + ".out")

    def produce(self, name, managed, *, development=False, error=None, previous=False):
        out = self.work / name
        args = [sys.executable, "-B", self.snapshot / TOOLS / "declared_types.py", "--native",
                self.snapshot / NATIVE, "--managed", managed, "--history",
                self.work / "public/types.json" if previous else self.snapshot / NATIVE.with_name("history.json"),
                "--out", out]
        if development:
            args.append("--development")
        printed = self.run(name, args, error=error)
        if error:
            require(not out.exists(), f"invalid declarations published to {out}")
        else:
            require(printed.strip() == digest(out / "types.json"), f"wrong {name} digest")
        return out

    def consumers(self, folder):
        name = folder.name
        digest_text = digest(folder / "types.json")
        expected = [f"1|{digest_text}"]
        dev = name == "development"
        expected.extend([
            "a001002003004005|1|Halo|texture|texture|Texture|asset|-|-|-|1|0|" + ("23" if dev else "7"),
            "a001002003004005|2|Halo|opacity|opacity|float32|ratio|1|0|1|0|0|" + ("63" if dev else "15")])
        if dev:
            expected.append("a001002003004005|3|Halo|submittedCount|submittedCount|uint32|commits|-|-|-|0|1|16")
        expected.extend([
            "d100000000000101|1|Health|maxHp|MaxHp|int32|hp|100|1|-|0|0|" + ("31" if dev else "15"),
            "d100000000000101|2|Health|recoverySpeed|RecoverySpeed|float32|hp/s|5|0|-|0|0|" +
            ("31" if dev else "15")])
        cpp = self.snapshot / TEST / "consumer.cpp"
        exe = self.work / (name + (".exe" if os.name == "nt" else ".bin"))
        if os.name == "nt":
            self.run(name + "-build-native", [self.compiler, "/nologo", "/std:c++20", "/W4", "/WX",
                     "/permissive-", "/utf-8", "/GR-", "/EHs-c-", "/O2", "/MD", "/I" + str(folder),
                     "/sourceDependencies", name + "-deps.json", cpp, "/Fo" + name + ".obj", "/Fe" + str(exe),
                     "/link", "/MAP:" + name + ".map"])
            dumpbin = Path(self.compiler).with_name("dumpbin.exe")
            imports = self.run(name + "-dependencies", [dumpbin, "/dependents", exe]).lower()
            require(not any(dep in imports for dep in ("hostfxr", "coreclr", "msvcp", "mscoree")),
                    "unexpected native dependency")
        else:
            self.run(name + "-build-native", [self.compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                     "-pedantic", "-fno-exceptions", "-fno-rtti", "-O2", "-MD", "-MF", name + ".d",
                     "-I", folder, cpp, "-o", exe])
        native = self.run(name + "-native", [exe])
        require(native.splitlines() == expected, f"native output mismatch:\n{native}")

        project = self.work / (name + "-managed") / "Consumer.csproj"
        project.parent.mkdir()
        for file in (self.snapshot / TEST / "Health.cs", self.snapshot / TEST / "Consumer.cs",
                     self.snapshot / ATTRIBUTES, folder / "Nova.Types.g.cs"):
            shutil.copyfile(file, project.parent / file.name)
        project.write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
                           '<TargetFramework>net11.0</TargetFramework><Nullable>enable</Nullable>'
                           '<TreatWarningsAsErrors>true</TreatWarningsAsErrors></PropertyGroup></Project>',
                           encoding="utf-8")
        dll = self.dotnet_build(name + "-build-managed", project)
        managed = self.run(name + "-managed", [self.dotnet, dll])
        require(managed.splitlines() == expected, f"managed output mismatch:\n{managed}")
        return dict(catalog=digest_text, native=digest(exe), managed=digest(dll), fields=len(expected) - 1,
                    header=digest(folder / "nova_types.hpp"), cs=digest(folder / "Nova.Types.g.cs"))

    def negative(self):
        template = self.health.read_text(encoding="utf-8")
        for name, before, after, error in (
            ("duplicate-name", '"recoverySpeed"', '"maxHp"', "duplicate field name or alias"),
            ("retired", '2, "recoverySpeed"', '3, "recoverySpeed"', "reused retired field 3"),
            ("duplicate-id", '2, "recoverySpeed"', '1, "recoverySpeed"', "duplicate field id"),
            ("type-name", '"Health"', '"Halo"', "duplicate serialized type name"),
            ("type-guid", "d100000000000101", "a001002003004005", "duplicate type GUID"),
            ("bad-default", 'Default = "100"', 'Default = "0"', "default outside range"),
            ("unsupported", "float RecoverySpeed", "double RecoverySpeed", "unsupported field type"),
            ("missing-setter", "get; set;", "get; private set;", "member must be readable and writable"),
            ("removed-tombstone", '2, "recoverySpeed"', '3, "recoverySpeed"', "reused historical retired field"),
        ):
            changed = template.replace(before, after, 1)
            if name == "removed-tombstone":
                changed = changed.replace("new ulong[] { 3 }", "new ulong[] { }")
            require(changed != template, f"{name} did not change the declaration")
            path = self.work / (name + ".cs")
            path.write_text(changed, encoding="utf-8")
            if name in ("unsupported", "missing-setter"):
                self.extract(name, path, error)
            else:
                probe = self.extract(name + "-extract", path)
                self.produce(name, probe, error=error, previous=True)

    def verify(self):
        self.run("unit", [sys.executable, "-B", self.snapshot / TEST / "test_declarations.py"])
        self.extractor = self.dotnet_build("extractor", self.snapshot / TOOLS / "managed/ExportDeclarations.csproj")
        self.health = self.snapshot / TEST / "Health.cs"
        managed = self.extract("health", self.health)
        # Roslyn must bind attribute symbols and constants without running
        # the game. Spelling-based scans and executing a constructor both fail.
        alternative = self.work / "semantic.cs"
        code = self.health.read_text(encoding="utf-8").replace(
            "using Nova.Declarations;", "using Nova.Declarations;\nusing Export = Nova.Declarations.DeclaredFieldAttribute;")
        code = code.replace("[DeclaredField(", "[Export(").replace('"maxHp"', '"max" + "Hp"')
        code = code.replace("public int CurrentHp", 'static Health() => throw new System.Exception();\n    public int CurrentHp')
        alternative.write_text(code, encoding="utf-8")
        require(self.extract("semantic", alternative).read_bytes() == managed.read_bytes(),
                "equivalent C# declarations produced different contracts")
        public = self.produce("public", managed)
        development = self.produce("development", managed, development=True)
        scanner = self.run("stl", [sys.executable, "-B", self.snapshot / SCANNER, "--root", self.work,
                                   "--target", Path("inputs") / TEST / "consumer.cpp", "--target",
                                   "public/nova_types.hpp", "--target", "development/nova_types.hpp", "--json"])
        require(json.loads(scanner)["files_scanned"] == 3, "missing C++ scan coverage")
        intact = {p.name: digest(p) for p in public.iterdir()}
        self.negative()
        repaired = self.produce("recovered", self.extract("health-recovered", self.health), previous=True)
        for directory in (public, repaired):
            require({p.name: digest(p) for p in directory.iterdir()} == intact, "recovery changed the accepted outputs")
        accepted = self.consumers(repaired)
        dev = self.consumers(development)
        require(self.sources == {p.as_posix(): digest(ROOT / p) for p in INPUTS}, "inputs changed during verification")
        result = dict(task="RFTYPE-01", scenario="TEST-011-02", inputs=digest(self.work / "inputs.json"),
                      tools=self.tools, public=accepted, development=dev, rejections=self.cases,
                      recovery="byte-identical catalog and bindings, both consumers passed")
        save(self.work / "summary.json", result)
        print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    Runner(parser.parse_args().out).verify()
