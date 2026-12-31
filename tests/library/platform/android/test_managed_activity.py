"""Run MainActivity on the host with deterministic Android and native imports."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

HERE = Path(__file__).resolve().parent
ACTIVITY = HERE.parents[3] / "engine/modules/managed/android/MainActivity.cs"


class ManagedActivityTests(unittest.TestCase):
    def test_activity_lifecycle(self):
        self.run_activity()

    def test_startup_only_and_asymmetric_content(self):
        self.run_activity(slots={"p": False})
        self.run_activity(slots={"p": False, "q": True})
        self.run_activity(slots={"p": True, "q": False})

    def test_project_orientation(self):
        for names in (("Portrait",), ("Landscape",), ("Portrait", "Landscape")):
            with self.subTest(names=names):
                self.run_activity(*names)

    def test_touch_trace_requires_development_and_marker(self):
        self.run_activity("Portrait", "TouchTrace")
        self.run_activity("Portrait", "TouchTrace", development=False)

    def run_activity(self, *markers, development=True, slots=None):
        with tempfile.TemporaryDirectory(prefix="nova_android_activity_") as directory:
            work = Path(directory)
            env = dict(os.environ, DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1",
                       DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true")
            major = int(subprocess.check_output(
                ["dotnet", "--version"], cwd=work, text=True, env=env, timeout=60).split(".")[0])
            self.assertGreaterEqual(major, 10)
            # Evaluate the actual Android marker conditions in the host build.
            project = ET.parse(ACTIVITY.with_name("NovaAndroid.csproj"))
            defines = "\n".join(ET.tostring(node, encoding="unicode") for node in
                                project.findall("./PropertyGroup/DefineConstants"))
            (work / "project").mkdir()
            expected = set()
            for slot, demand in (slots or {"p": True, "q": True}).items():
                directory = work / "assets" / slot
                directory.mkdir(parents=True)
                files = ["delivery.json", "catalog.json", "startup.pack"]
                if demand:
                    files.append("onDemand.pack")
                for name in files:
                    (directory / name).touch()
                    expected.add(f"{slot}/{name}")
            for name in markers:
                (work / "project" / f"Game.{name}.cs").touch()
            (work / "Activity.csproj").write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    {defines}
    <TargetFramework>net{major}.0</TargetFramework>
    <OutputType>Exe</OutputType>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
    <NuGetAudit>false</NuGetAudit>
    <RestoreSources>$(MSBuildProjectDirectory)</RestoreSources>
  </PropertyGroup>
</Project>""", encoding="utf-8")
            # Replace only the extern declarations. Exercise production callback
            # bodies, asset extraction, and frame scheduling in the same assembly.
            activity, imports = re.subn(
                r"\[DllImport\([^\]]+\)\]\s*private static extern [^;]+;",
                "", ACTIVITY.read_text(encoding="utf-8"))
            self.assertEqual(imports, 7)
            (work / "MainActivity.cs").write_text(
                "using static MockHost;\n" + activity, encoding="utf-8")
            shutil.copyfile(HERE / "managed_activity/ActivityContracts.cs", work / "ActivityContracts.cs")
            build = subprocess.run(
                ["dotnet", "build", "--configuration", "Release", "--disable-build-servers", "-o", "out",
                 f"-p:NovaDevelopment={str(development).lower()}", f"-p:NovaContentDir={work / 'assets'}"],
                cwd=work, capture_output=True, text=True, timeout=300, env=env)
            if {"Portrait", "Landscape"}.issubset(markers):
                self.assertNotEqual(build.returncode, 0)
                self.assertIn("Game.Landscape.cs and Game.Portrait.cs are mutually exclusive",
                              build.stdout + build.stderr)
                return
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            result = subprocess.run(
                ["dotnet", str(work / "out/Activity.dll")],
                cwd=work, capture_output=True, text=True, timeout=30, env=env)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS managed activity", result.stdout)
            extracted = work / "nova_content"
            self.assertEqual({p.relative_to(extracted).as_posix() for p in extracted.rglob("*") if p.is_file()},
                             expected)
            self.assertIn("orientation=" + ("Sensor" + markers[0] if markers else "Unspecified"), result.stdout)
            trace = development and "TouchTrace" in markers
            assembly = (work / "out/Activity.dll").read_bytes()
            self.assertEqual("NOVA_TOUCH".encode("utf-16-le") in assembly, trace)
            lines = [line for line in result.stdout.splitlines() if line.startswith("NOVA_TOUCH")]
            if not trace:
                self.assertFalse(lines)
                return
            self.assertIn("NOVA_TOUCH enabled", lines)
            self.assertIn("NOVA_TOUCH reject reason=outside", lines)
            self.assertIn("NOVA_TOUCH reject reason=release-pending", lines)
            self.assertIn("NOVA_TOUCH capture status=6", lines)
            self.assertEqual(lines[-10:], [
                "NOVA_TOUCH dispatch action=Down",
                "NOVA_TOUCH return action=Down handled=True",
                "NOVA_TOUCH dispatch action=Down",
                "NOVA_TOUCH callback action=Down",
                "NOVA_TOUCH capture status=0",
                "NOVA_TOUCH return action=Down handled=True",
                "NOVA_TOUCH dispatch action=Up",
                "NOVA_TOUCH callback action=Up",
                "NOVA_TOUCH release status=0",
                "NOVA_TOUCH return action=Up handled=True",
            ])


if __name__ == "__main__":
    unittest.main()
