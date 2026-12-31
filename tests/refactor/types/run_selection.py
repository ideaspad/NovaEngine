"""RFTYPE-03: build real CLR providers, trim with offline ILLink, and bind from an isolated host."""
import argparse
import json
from pathlib import Path
import shutil
import sys
from xml.etree import ElementTree as XML
from zipfile import ZipFile

from run_types import ATTRIBUTES, INPUTS, NATIVE, ROOT, TEST, TOOLS, Runner, digest, require, save

BINDING = Path("engine/reflection/managed/Nova.TypeBinding.cs")
EXTRA = [BINDING, Path("engine/bridges/registration/generate.py"), TOOLS / "selected_types.py",
         TOOLS / "type_catalog.py", TOOLS / "type_schema.py", TEST / "Sprite.cs", TEST / "BoundConsumer.cs",
         TEST / "run_selection.py", TEST / "test_selection.py"]
LINKER_PIN = "134764dcc75bf66ab8e69ac8326eeb580df4ed6ac149a997db5e94bf38c38e45"
SPRITE = "d100000000000001"
MODULES = ("Glow", "Gameplay", "Display")


class SelectionRun(Runner):
    def select(self, label, managed, modules=MODULES, *, required=False, error=None):
        path = self.work / label
        args = [sys.executable, "-B", self.snapshot / TOOLS / "selected_types.py",
                "--native", self.snapshot / NATIVE, "--managed", managed, "--platform", "windows",
                "--history", self.snapshot / NATIVE.with_name("history.json"),
                "--version", "1", "--assembly", "ProjectComponents", "--out", path]
        for module in modules:
            args.extend(["--module", module])
        if required:
            args.extend(["--require", SPRITE])
        output = self.run(label, args, error=error)
        if error:
            require(not path.exists(), "published missing provider")
        else:
            require(output.strip() == digest(path / "contract.json"), "wrong contract pin")
        return path

    def build(self, label, name, files, *, executable=False):
        project = self.work / (label + "-sources") / (name + ".csproj")
        project.parent.mkdir()
        for source in files:
            shutil.copyfile(source, project.parent / source.name)
        output = "Exe" if executable else "Library"
        project.write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup>'
                           f'<OutputType>{output}</OutputType><TargetFramework>net10.0</TargetFramework>'
                           '<Nullable>enable</Nullable><TreatWarningsAsErrors>true</TreatWarningsAsErrors>'
                           '</PropertyGroup></Project>', encoding="utf-8")
        return self.dotnet_build(label, project)

    def provider(self, label, folder, sprite):
        return self.build(label, "ProjectComponents", [self.snapshot / ATTRIBUTES, self.snapshot / TEST / "Health.cs",
                          sprite, folder / "Nova.Types.g.cs", folder / "Nova.Factories.g.cs"])

    def linker(self, dotnet, package):
        require(digest(package) == LINKER_PIN, "expected frozen Microsoft.NET.ILLink.Tasks 10.0.16 package")
        self.dotnet = dotnet
        self.env["DOTNET_ROOT"] = str(dotnet.parent)
        self.env["DOTNET_ROOT_X64"] = str(dotnet.parent)
        self.tools["providerSdk"] = self.run("sdk10", [dotnet, "--version"]).strip()
        self.runtime = dotnet.parent / "shared/Microsoft.NETCore.App/10.0.16"
        require(self.runtime.is_dir(), "expected offline Microsoft.NETCore.App 10.0.16")
        with ZipFile(package) as archive:
            for name in archive.namelist():
                if name.startswith("tools/net/") and not name.endswith("/"):
                    archive.extract(name, self.work / "linker")
        self.illink = self.work / "linker/tools/net/illink.dll"
        self.tools.update(linkerPackage=digest(package), linkerDll=digest(self.illink))
        save(self.work / "environment.json", self.tools)

    def trim(self, label, provider, roots):
        target = self.work / label
        self.run(label, [self.dotnet, self.illink, "-x", roots, "-d", provider.parent,
                         "-d", self.runtime, "--action", "skip", "--trim-mode", "skip",
                         "--action", "link", provider.stem, "--skip-unresolved", "false",
                         "--deterministic", "-out", target])
        require((target / provider.name).is_file(), "missing linked assembly")
        return target / provider.name

    def verify(self, dotnet, package):
        for path in EXTRA:
            target = self.snapshot / path
            target.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(ROOT / path, target)
            self.sources[path.as_posix()] = digest(target)
        save(self.work / "inputs.json", self.sources)
        self.run("native-tests", [sys.executable, "-B", self.snapshot / TEST / "test_selection.py"])
        self.extractor = self.dotnet_build("extractor", self.snapshot / TOOLS / "managed/ExportDeclarations.csproj")
        sprite = self.snapshot / TEST / "Sprite.cs"
        health = self.snapshot / TEST / "Health.cs"
        changed = self.work / "ChangedSprite.cs"
        changed.write_text(sprite.read_text(encoding="utf-8").replace('Maximum = "1"', 'Maximum = "2"'),
                           encoding="utf-8")
        self.run("declarations", [self.dotnet, self.extractor, sprite, health])
        self.run("changed", [self.dotnet, self.extractor, health, changed])
        declarations = self.logs / "declarations.out"
        baseline = self.select("full", declarations, required=True)
        altered = self.select("altered", self.logs / "changed.out", required=True)
        compact = self.select("compact", declarations, ("Gameplay",))
        self.select("missing", declarations, ("Gameplay",), required=True, error="missing provider")
        compact_text = "".join(path.read_text(encoding="utf-8") for path in compact.iterdir())
        require("Health" in compact_text and "Sprite" not in compact_text and "Halo" not in compact_text,
                "unselected declarations leaked into generated artifacts")
        catalog = baseline / "types.json"
        pin = digest(catalog)
        query = [sys.executable, "-B", self.snapshot / TOOLS / "type_schema.py", "--catalog", catalog,
                 "--digest", pin, "--version", "1", "--type", "Sprite"]
        sample = self.work / "fields.json"
        for mode, text, value in (("defaults", "{}", 1), ("override", '{"opacity":0.5}', 0.5)):
            sample.write_text(text, encoding="utf-8")
            result = json.loads(self.run(mode, [*query, "check", "--fields", sample]))
            require(result["guid"] == SPRITE and result["fields"]["2"]["value"] == value,
                    f"wrong {mode} for Sprite")
        self.linker(dotnet, package)
        provider = self.provider("provider", baseline, sprite)
        wrong = self.provider("wrong", altered, changed)
        host = self.build("host", "Host", [self.snapshot / BINDING, self.snapshot / TEST / "BoundConsumer.cs",
                                            baseline / "Nova.Contract.g.cs"], executable=True)

        # Only the linker roots differ between the failed and repaired candidates.
        document = XML.parse(baseline / "linker.xml")
        assembly = document.find("assembly")
        assembly.remove(assembly.find(f"type[@fullname='Nova.Generated.Factory_{SPRITE}']"))
        dropped = self.work / "omitted.xml"
        document.write(dropped, encoding="utf-8")
        omitted = self.trim("omitted", provider, dropped)
        repaired = self.trim("repaired", provider, baseline / "linker.xml")
        require(len({digest(assembly) for assembly in (provider, omitted, repaired)}) == 3,
                "expected three distinct assembly images")
        output = self.run("bind", [self.dotnet, host, provider, wrong, omitted, repaired])
        require(output.count(f"ok Sprite=True Health=True created=1 {pin}") == 2
                and "missing_provider Gameplay/Health" in output
                and "signature_mismatch Display/Sprite" in output
                and "missing_type Display/Sprite" in output and "Sprite=False Health=True created=0" in output,
                "missing preflight evidence")
        require(self.sources == {p.as_posix(): digest(ROOT / p) for p in [*INPUTS, *EXTRA]}, "inputs changed")
        result = dict(task="RFTYPE-03", scenario="TEST-011-02", inputs=digest(self.work / "inputs.json"),
                      tools=self.tools, catalog=pin, contract=digest(baseline / "contract.json"),
                      compact=digest(compact / "types.json"), provider=digest(provider), altered=digest(wrong),
                      omitted=digest(omitted), repaired=digest(repaired), host=digest(host), checks=output.splitlines())
        save(self.work / "summary.json", result)
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--dotnet10", required=True, type=Path, help="local dotnet executable with SDK 10.0.405")
    parser.add_argument("--linker", required=True, type=Path, help="offline Microsoft.NET.ILLink.Tasks.10.0.16.nupkg")
    args = parser.parse_args()
    SelectionRun(args.out).verify(args.dotnet10.resolve(strict=True), args.linker.resolve(strict=True))
