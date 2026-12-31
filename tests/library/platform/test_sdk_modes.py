"""Host-side selection tests only. No target compiler, workload or device required."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from xml.etree import ElementTree as ET


ROOT = Path(__file__).resolve().parents[3]
TEMPLATES = ROOT / "templates/library"
MANAGED = ROOT / "engine/modules/managed"
PROJECTS = {
    "windows": TEMPLATES / "windows/Game.csproj",
    "web": MANAGED / "web/NovaBrowser.csproj",
    "android": MANAGED / "android/NovaAndroid.csproj",
    "ios": MANAGED / "ios/NovaIos.csproj",
}


class PlatformSdkModes(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cmake"), "CMake needed to evaluate archive lists")
    def test_archive_order(self):
        # Evaluate the host's actual packages.txt generation against imported
        # archive names. Missing targets fail generation, including a stray
        # reference to Nova::Halo in a package with no sample installed.
        for platform in PROJECTS:
            cmake = (TEMPLATES / platform / "CMakeLists.txt").read_text("utf-8")
            self.assertNotIn("NovaHalo", cmake.partition("foreach(package IN ITEMS")[2].partition(")")[0])
            windows = platform == "windows"
            if windows:
                archives = cmake[cmake.index("set(archives "):].splitlines()[0]
                snippet = archives + "\n" + cmake[cmake.index("set(resolved "):]
                order = "Graphics WorldResources World Resources Runtime Halo Language"
            else:
                begin = cmake.index("set(packages ")
                snippet = cmake[begin:cmake.index("\n", cmake.index("file(GENERATE", begin))]
                order = "Graphics Language Halo WorldResources World Resources Runtime"
            for halo in (False, True):
                with self.subTest(platform=platform, halo=halo), tempfile.TemporaryDirectory() as tmp:
                    work = Path(tmp).resolve()
                    names = [name for name in order.split() if halo or name != "Halo"]
                    lines = ["cmake_minimum_required(VERSION 3.24)", "project(Select NONE)",
                             f"set(NovaLanguage_HAS_HALO {int(halo)})", "set(NovaLanguage_BUILD_ID fixture)"]
                    for name in names:
                        lines.extend([f"add_library(Nova::{name} STATIC IMPORTED)",
                                      f'set_property(TARGET Nova::{name} PROPERTY IMPORTED_LOCATION '
                                      f'"${{CMAKE_CURRENT_SOURCE_DIR}}/{name}.a")'])
                    (work / "CMakeLists.txt").write_text("\n".join([*lines, snippet]), "utf-8")
                    command = ["cmake", "-S", ".", "-B", "build"]
                    if shutil.which("ninja"):
                        command += ["-G", "Ninja"]
                    result = subprocess.run(command, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                    self.assertEqual(result.returncode, 0, result.stdout)
                    output = (work / "build/packages.txt").read_text("utf-8").splitlines()
                    self.assertEqual(output, ["fixture", *[(work / f"{name}.a").as_posix() for name in names]])

    @unittest.skipUnless(shutil.which("dotnet"), ".NET SDK needed for MSBuild item evaluation")
    def test_managed_sources(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp).resolve()
            for platform, template in PROJECTS.items():
                for mode in ("legacy", "sdk", "override", "without-spatial"):
                    with self.subTest(platform=platform, mode=mode):
                        self._evaluate(home / f"{platform} {mode}", platform, template, mode)

    def _evaluate(self, work, platform, template, mode):
        app = work / "app"
        project = (work if platform == "windows" else app) / "project"
        sdk = app / "sdk"
        sdk.mkdir(parents=True)
        project.mkdir()
        modules = ("Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs")
        for name in modules:
            if mode == "without-spatial" and name == "Nova.Spatial.cs":
                continue
            (sdk / name).touch()
        if mode != "legacy":
            (project / "Nova.Game.cs").touch()
        if mode == "override":
            (project / "nested").mkdir()
            (project / "nested/Nova.UI.cs").touch()
            (project / "nested/Nova.Spatial.cs").touch()
            (project / "Nova.Vfx.cs").touch()
            (project / "Game.Landscape.cs").touch()

        # Evaluate only project declarations. SDK imports would load unrelated
        # target workloads (e.g. iOS tasks on the Windows test host).
        xml = template.read_text("utf-8").replace("@NOVA_WEB_HALO@", "ON" if mode == "legacy" else "OFF")
        root = ET.fromstring(xml)
        del root.attrib["Sdk"]
        ET.ElementTree(root).write(app / "items.proj", encoding="utf-8")
        env = dict(os.environ, DOTNET_CLI_HOME=str(work.parent), DOTNET_NOLOGO="1",
                   DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_TELEMETRY_OPTOUT="1")
        command = ["dotnet", "msbuild", "items.proj", "-nologo", "-p:NovaSdkDir=sdk",
                   "-p:NovaContentDir=content", "-p:NovaEntryCheck=Entry.g.cs", "-p:NovaHostLibrary=host",
                   "-getItem:Compile,NativeFileReference", "-getProperty:DefineConstants"]
        result = subprocess.run(command, cwd=app, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(result.returncode, 0, result.stdout)
        output = json.loads(result.stdout)
        sources = [Path(item["FullPath"]) for item in output["Items"]["Compile"]]
        for name in modules:
            matches = [p for p in sources if p.name == name]
            included = mode != "legacy" and not (mode == "without-spatial" and name == "Nova.Spatial.cs")
            self.assertEqual(len(matches), int(included), sources)
            if matches:
                self.assertEqual(matches[0].parent == sdk, mode != "override")
        defines = output["Properties"]["DefineConstants"].split(";")
        if platform == "web":
            archives = [Path(item["FullPath"]).name for item in output["Items"]["NativeFileReference"]]
            self.assertEqual("libnova_halo.a" in archives, mode == "legacy")
            self.assertEqual("NOVA_WEB_HALO" in defines, mode == "legacy")
        if platform == "android":
            self.assertEqual("NOVA_GAME_LANDSCAPE" in defines, mode == "override")


if __name__ == "__main__":
    unittest.main()
