"""PLTYPE-02/03. Exercise generated code with a separate multi-field project."""
from copy import deepcopy
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from xml.etree import ElementTree as xml


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT))
from tools.binding_generator import declaration_bindings, declared_types, factory_bindings, library_metadata as lib
sys.path.pop(0)


def field(key, name, member, kind, default=None, aliases=(), *, prefab=True):
    permissions = ["create", "read"]
    if prefab:
        permissions.append("prefab")
    return dict(stableId=str(key), name=name, member=member, type=kind, unit="units",
                permissions=permissions, aliases=list(aliases), defaultText=default,
                minimumText=None, maximumText=None)


def declarations(root):
    # The exported CLR member and serialized field may have different names.
    gauge = dict(guid="a200000000000001", name="Meter", provider="Lab", managedType="Lab.@base.Gauge",
                 isValueType=False, retiredIds=["4"], fields=[
                     field(1, "pace", "class", "float32", "2.5", ["oldPace"]),
                     field(2, "offset", "Bias", "int32", "-2147483648"),
                     field(3, "seed", "Seed", "uint32", "4294967295", prefab=False)])
    marker = dict(guid="a200000000000002", name="Marker", provider="Lab", managedType="Lab.Tag",
                  isValueType=False, retiredIds=[], fields=[
                      field(2**64 - 1, "number", "Number", "uint32")])
    path = root / "managed.json"
    path.write_bytes(lib.canonical(dict(schemaVersion=1, types=[marker, gauge])).encode())
    return declared_types.build_catalog(managed=[path])


def pin(catalog):
    return lib.checksum(lib.canonical(catalog))


def generate(catalog):
    return factory_bindings.generate(catalog, pin(catalog))


class FactoryTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.catalog = declarations(self.root)

    def test_pinned_catalog(self):
        original = deepcopy(self.catalog)
        source = generate(self.catalog)
        self.assertEqual(self.catalog, original)
        self.assertEqual(generate(original), source)
        self.assertIn(pin(original), source)
        self.assertIn("AddComponent<global::@Lab.@base.@Gauge>()", source)
        self.assertIn("target.@class =", source)
        self.assertIn("node.Evaluate(", source)
        self.assertIn("public static object ReadValue(", source)
        self.assertIn('"1" => (object)target.@class', source)
        self.assertIn('"18446744073709551615" => (object)target.@Number', source)
        self.assertNotIn("=> (object)target.@Seed", source)
        for text in ("Reflection", "Activator", "GetType(", "GetProperty(\"pace\")",
                     "oldPace", "ApplyDefaults(", "dynamic "):
            self.assertNotIn(text, source)
        with self.assertRaisesRegex(ValueError, "catalog_digest_mismatch"):
            factory_bindings.generate(self.catalog, "0" * 64)
        self.catalog["development"] = True
        with self.assertRaisesRegex(ValueError, "catalog_profile_mismatch"):
            generate(self.catalog)

    def test_conflicting_types(self):
        first, other = self.catalog["types"]
        for patch, reason in [
                (dict(guid=other["guid"]), "ambiguous type"),
                (dict(name=other["name"]), "ambiguous type"),
                (dict(managedType="@Lab.@Tag"), "duplicate managed type"),
                (dict(managedType="Lab.@Tag>();"), "invalid managed type"),
                (dict(isValueType=True), "missing scene factory")]:
            with self.subTest(patch=patch), self.assertRaisesRegex(ValueError, reason):
                generate(dict(self.catalog, types=[dict(first, **patch), other]))
        native = dict(first, origin="native")
        del native["managedType"], native["isValueType"]
        with self.assertRaisesRegex(ValueError, "missing scene factory"):
            generate(dict(self.catalog, types=[native]))

    def test_conflicting_fields(self):
        for patch, reason in [
                (dict(stableId="2"), "ambiguous field ID"),
                (dict(stableId="4"), "ambiguous field ID"),
                (dict(aliases=["offset"]), "ambiguous field name"),
                (dict(aliases=["pace"]), "ambiguous field name"),
                (dict(member="Bias"), "duplicate managed member"),
                (dict(member="x = 0;"), "invalid managed member"),
                (dict(required=True, defaultText=None, permissions=["create", "read"]), "no prefab permission")]:
            with self.subTest(patch=patch), self.assertRaisesRegex(ValueError, reason):
                broken = deepcopy(self.catalog)
                broken["types"][0]["fields"][0].update(patch)
                generate(broken)

    def test_scene(self):
        requested = os.environ.get("NOVA_FACTORY_DOTNET")
        exe = shutil.which(requested or "dotnet")
        if not exe and not requested:
            self.skipTest("A local .NET 10 or 11 SDK is needed for the Scene test")
        self.assertIsNotNone(exe, f"NOVA_FACTORY_DOTNET not found: {requested}")
        home = self.root / "home"
        home.mkdir()
        env = dict(os.environ, DOTNET_ROOT=str(Path(exe).parent), DOTNET_CLI_HOME=str(home),
                   TEMP=str(home), TMP=str(home), TMPDIR=str(home), NUGET_PACKAGES=str(home / "packages"),
                   DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                   DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", MSBUILDDISABLENODEREUSE="1")

        def run(*args):
            result = subprocess.run(args, env=env, cwd=self.root, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, timeout=180)
            output = result.stdout.decode("utf-8", "replace").strip()
            self.assertEqual(result.returncode, 0, output)
            return output

        (self.root / "global.json").write_text('{"sdk":{"allowPrerelease":false}}', encoding="utf-8")
        version = run(exe, "--version").split(".")[0]
        if version not in ("10", "11") and not requested:
            self.skipTest(f"Expected .NET 10 or 11 SDK, found {version}")
        self.assertIn(version, ("10", "11"))
        lang = ROOT / "sdk/csharp"
        run(sys.executable, "-I", "-B", "-S", lang / "generate.py", "--no-halo", "--platform", "windows",
            "--build-id", pin(self.catalog), "--out", self.root)
        run(sys.executable, "-I", "-B", "-S", ROOT / "engine/asset/preview/install.py", "--prefix", "install")
        self.write_factories()
        project = xml.Element("Project", Sdk="Microsoft.NET.Sdk")
        group = xml.SubElement(project, "PropertyGroup")
        framework = f"net{version}.0"
        for key, value in dict(TargetFramework=framework, OutputType="Exe", AllowUnsafeBlocks="true",
                               UseAppHost="false", Nullable="enable", TreatWarningsAsErrors="true",
                               EnableDefaultCompileItems="false", NuGetAudit="false").items():
            xml.SubElement(group, key).text = value
        files = xml.SubElement(project, "ItemGroup")
        for source in ("*.cs", "install/share/NovaAssets/Nova.Declarations.cs", HERE / "Probe.cs",
                       lang / "Nova.Game.cs", lang / "Nova.Spatial.cs"):
            xml.SubElement(files, "Compile", Include=str(source))
        for props in ("install/share/NovaAssets/Nova.Assets.props", ROOT / "sdk/scene/Nova.Scene.props",
                      ROOT / "sdk/scene/assets/Nova.SceneAssets.props"):
            xml.SubElement(project, "Import", Project=str(props))
        xml.ElementTree(project).write(self.root / "Probe.csproj", encoding="utf-8")
        (self.root / "empty").mkdir()
        run(exe, "build", "Probe.csproj", "-c", "Release", "--disable-build-servers", "--source", "empty",
            "-m:1", "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false")
        self.assertEqual(run(exe, self.root / f"bin/Release/{framework}/Probe.dll"), "factory scene passed")

    def write_factories(self):
        digest = pin(self.catalog)
        (self.root / "types.json").write_bytes(lib.canonical(self.catalog).encode())
        bindings = declaration_bindings.bindings(self.catalog, digest)["Nova.Types.g.cs"]
        (self.root / "Types.g.cs").write_bytes(bindings.encode())
        (self.root / "Factory.g.cs").write_bytes(generate(self.catalog).encode())
        # The stale case keeps its own pin. For the two damaged outputs, keep the
        # expected pin to exercise the remaining guards independently of the digest.
        conflict = deepcopy(self.catalog)
        conflict["types"][1]["fields"][0]["stableId"] = "1"
        for name, catalog in [("Stale", dict(self.catalog, version=2)), ("Conflict", conflict),
                              ("Incomplete", dict(self.catalog, types=self.catalog["types"][:1]))]:
            source = generate(catalog).replace("namespace Nova.Generated;", f"namespace {name};")
            if name != "Stale":
                source = source.replace(pin(catalog), digest)
            (self.root / (name + ".g.cs")).write_bytes(source.encode())


if __name__ == "__main__":
    unittest.main()
