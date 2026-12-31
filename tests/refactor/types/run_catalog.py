"""RFTYPE-02: exercise a versioned CLR rename, schema, completion and direct read."""
import argparse
from decimal import Decimal
import json
from pathlib import Path
import shutil
import sys

from run_types import ATTRIBUTES, INPUTS, NATIVE, ROOT, TEST, TOOLS, Runner, digest, require, save


EXTRA = (TOOLS / "type_catalog.py", TOOLS / "type_schema.py", TEST / "run_catalog.py", TEST / "test_type_catalog.py")

# Executed under the system PowerShell with external schema resolution disabled.
VALIDATE = r"""
$ErrorActionPreference = "Stop"
$schema = Get-Content -LiteralPath $env:NOVA_SCHEMA -Encoding utf8 -Raw
$cases = Get-Content -LiteralPath $env:NOVA_CASES -Encoding utf8 -Raw | ConvertFrom-Json
foreach ($item in $cases) {
    $valid = Test-Json -Json $item.json -Schema $schema -ErrorAction SilentlyContinue
    if ($valid -ne $item.accept) { throw "Unexpected Test-Json result for $($item.json)" }
    Write-Output "$($item.json) accepted=$valid"
}
"""

# Copy this reader, only its dependency-free module, and declaration bytes to
# another directory. There is no project, generator or compiled content here.
PREVIEW = r"""
from decimal import Decimal
from pathlib import Path
import sys
root = Path(__file__).resolve().parent
sys.path.insert(0, str(root))
from type_catalog import Catalog, CatalogError

catalog = Catalog.from_bytes((root / "types.json").read_bytes(), digest=sys.argv[1], version=2)
sample = root / "fields.json"
sample.write_bytes(b'{"maxHp":150}')
live = catalog.read_fields("Health", sample.read_bytes())
assert live["1"].name == "hitPoints" and live["1"].source_name == "maxHp" and live["1"].runtime == 150
assert not live["2"].supplied and live["2"].value == Decimal("0.1")
assert live["2"].runtime == 0.10000000149011612
token = catalog.field("Health", "recoverySpeed")["defaultText"]
assert token == "0.1"
sample.write_bytes(('{"hitPoints":150,"recoverySpeed":' + token + '}').encode())
live = catalog.read_fields("Health", sample.read_bytes())
assert live["2"].supplied and live["2"].runtime == 0.10000000149011612
for invalid in (b'{"recoverySpeed":0.10000000149011612}', b'{"maxHp":1,"hitPoints":1}'):
    sample.write_bytes(invalid)
    try:
        live = catalog.read_fields("Health", sample.read_bytes())
    except CatalogError as error:
        print(error)
    else:
        raise RuntimeError("invalid reload unexpectedly accepted")
    assert live["1"].runtime == 150 and live["2"].runtime == 0.10000000149011612
sample.write_bytes(b'{"hitPoints":175,"recoverySpeed":0.05}')
live = catalog.read_fields("Health", sample.read_bytes())
assert live["1"].runtime == 175 and live["2"].value == Decimal("0.05")
assert "library_metadata" not in sys.modules and "declared_types" not in sys.modules
print("direct field read passed")
"""

CS = r"""
using System;
using Demo;
using Nova.Declarations;

var health = new Health { CurrentHp = 73 };
Catalog.ApplyDefaults(health);
if (Catalog.Version != 2 || health.MaxHp != 100 || health.CurrentHp != 73 ||
    BitConverter.SingleToUInt32Bits(health.RecoverySpeed) != 0x3dcccccdu)
    throw new InvalidOperationException("typed default mismatch");
int found = 0;
foreach (var entry in Catalog.Fields)
{
    if (entry.TypeName != "Health") continue;
    if (entry.Id == 1 && entry.Name == "hitPoints" && entry.Member == "MaxHp") found++;
    if (entry.Id == 2 && entry.DefaultText == "0.1" && entry.MaximumText == "0.1") found++;
}
if (found != 2) throw new InvalidOperationException("field mismatch");
Console.WriteLine(Catalog.Digest);
"""


class CatalogRun(Runner):
    def changed(self, original, mapped):
        marker = "mapped" if mapped else "unmapped"
        filename = self.work / (marker + ".cs")
        code = original.replace('"maxHp"', '"hitPoints"').replace(
            'Default = "5"', 'Maximum = "0.1", Default = "0.1"')
        if mapped:
            code = code.replace('Default = "100"', 'Default = "100", Aliases = new string[] { "maxHp" }')
        filename.write_text(code, encoding="utf-8")
        candidate = self.extract(marker + "-extract", filename)
        out = self.work / marker
        printed = self.run(marker, [sys.executable, "-B", self.snapshot / TOOLS / "declared_types.py",
                           "--native", self.snapshot / NATIVE, "--managed", candidate,
                           "--history", self.work / "public/types.json", "--version", "2", "--out", out],
                           error=None if mapped else "missing historical name mapping for field 1")
        if mapped:
            require(printed.strip() == digest(out / "types.json"), "mapped digest mismatch")
        else:
            require(not out.exists(), "unmapped rename produced output")
        return out

    def check_tools(self, catalog):
        args = [sys.executable, "-B", self.snapshot / TOOLS / "type_schema.py", "--catalog", catalog,
                "--digest", digest(catalog), "--version", "2", "--type", "Health"]
        schema = json.loads(self.run("schema", [*args, "schema"]), parse_float=Decimal)
        props = schema["properties"]
        require(schema["x-nova-digest"] == digest(catalog) and props["maxHp"]["deprecated"]
                and props["maxHp"]["x-nova-field-id"] == props["hitPoints"]["x-nova-field-id"] == "1"
                and props["recoverySpeed"]["default"] == props["recoverySpeed"]["maximum"] == Decimal("0.1"),
                "schema disagrees with mapped fields")
        completion = json.loads(self.run("complete", [*args, "complete", "--prefix", "max"]))
        hint, = completion["fields"]
        require(completion["digest"] == digest(catalog) and hint["stableId"] == "1"
                and hint["name"] == "hitPoints" and hint["member"] == "MaxHp", "incorrect alias completion")
        cases = []
        for name, text, code in (
            ("absent", "{}", None),
            ("old", '{"maxHp":150}', None),
            ("new", '{"hitPoints":150}', None),
            ("rewrite", '{"recoverySpeed":0.1}', None),
            ("both", '{"maxHp":150,"hitPoints":150}', "duplicate_field"),
            ("zero", '{"maxHp":0}', "field_out_of_range"),
            ("rounded", '{"recoverySpeed":0.10000000149011612}', "field_out_of_range"),
            ("unknown", '{"currentHp":12}', "unknown_field"),
            ("overflow", '{"hitPoints":2147483648}', "field_out_of_range"),
            ("fixed", '{"hitPoints":200,"recoverySpeed":0.05}', None),
        ):
            cases.append(dict(json=text, accept=code is None))
            path = self.work / (name + ".json")
            path.write_bytes(text.encode())
            raw = self.run(name, [*args, "check", "--fields", path], error=code)
            if code:
                message = json.loads(self.cases[name])
                if name == "rounded":
                    require(message["path"] == "fields.recoverySpeed" and message["stableId"] == "2",
                            "missing numeric diagnostic")
            else:
                response = json.loads(raw, parse_float=Decimal)
                fields = response["fields"]
                require(response["digest"] == digest(catalog) and fields["1"]["name"] == "hitPoints",
                        "checker did not use the pinned schema")
                if name in ("old", "new"):
                    require(fields["1"]["value"] == 150 and fields["1"]["supplied"], "alias value lost")
                if name in ("absent", "rewrite"):
                    require(fields["2"]["value"] == Decimal("0.1") and fields["2"]["supplied"] == (name == "rewrite"),
                            "default value or provenance mismatch")

        self.env["NOVA_CASES"] = str(self.work / "cases.json")
        self.env["NOVA_SCHEMA"] = str(self.logs / "schema.out")
        save(self.work / "cases.json", cases)
        pwsh = shutil.which("pwsh")
        require(pwsh, "PowerShell 7 Test-Json is required for the independent schema check")
        self.tools["powershell"] = self.run("pwsh", [pwsh, "--version"]).strip()
        self.run("independent-schema", [pwsh, "-NoProfile", "-NonInteractive", "-Command", VALIDATE])

    def check_consumers(self, catalog):
        reader = self.work / "direct"
        reader.mkdir()
        shutil.copyfile(self.snapshot / TOOLS / "type_catalog.py", reader / "type_catalog.py")
        shutil.copyfile(catalog, reader / "types.json")
        (reader / "preview.py").write_text(PREVIEW, encoding="utf-8")
        output = self.run("reader", [sys.executable, "-I", "-B", "-S", reader / "preview.py", digest(catalog)])
        require("direct field read passed" in output, "direct reader did not finish")

        project = self.work / "managed/Consumer.csproj"
        project.parent.mkdir()
        for file in (self.snapshot / ATTRIBUTES, self.work / "mapped.cs", catalog.parent / "Nova.Types.g.cs"):
            shutil.copyfile(file, project.parent / file.name)
        project.write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
                           '<TargetFramework>net11.0</TargetFramework><Nullable>enable</Nullable>'
                           '<TreatWarningsAsErrors>true</TreatWarningsAsErrors></PropertyGroup></Project>',
                           encoding="utf-8")
        (project.parent / "Program.cs").write_text(CS, encoding="utf-8")
        dll = self.dotnet_build("clr", project)
        require(self.run("clr-read", [self.dotnet, dll]).strip() == digest(catalog), "wrong CLR catalog")
        return digest(dll)

    def verify(self):
        for path in EXTRA:
            shutil.copyfile(ROOT / path, self.snapshot / path)
            self.sources[path.as_posix()] = digest(self.snapshot / path)
        save(self.work / "inputs.json", self.sources)
        self.run("unit", [sys.executable, "-B", self.snapshot / TEST / "test_type_catalog.py"])
        self.extractor = self.dotnet_build("extractor", self.snapshot / TOOLS / "managed/ExportDeclarations.csproj")
        health = self.snapshot / TEST / "Health.cs"
        before = self.produce("public", self.extract("health", health)) / "types.json"
        initial = digest(before)
        self.changed(health.read_text(encoding="utf-8"), False)
        after = self.changed(health.read_text(encoding="utf-8"), True) / "types.json"
        self.check_tools(after)
        managed = self.check_consumers(after)
        require(initial == digest(before) and initial != digest(after), "source catalog changed or stale refresh")
        require(self.sources == {p.as_posix(): digest(ROOT / p) for p in [*INPUTS, *EXTRA]}, "inputs changed")
        result = dict(task="RFTYPE-02", scenario="TEST-011-02", inputs=digest(self.work / "inputs.json"),
                      tools=self.tools, previous=initial, mapped=digest(after), schema=digest(self.logs / "schema.out"),
                      managed=managed, rejections=self.cases, directRead="old name, 0.1, 2 errors, correction")
        save(self.work / "summary.json", result)
        print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    CatalogRun(parser.parse_args().out).verify()
