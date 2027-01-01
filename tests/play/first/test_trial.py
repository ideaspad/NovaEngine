"""Run outside the checkout. Set NovaLanguageDir to test the installed SDK with dotnet."""

from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
TRIAL = Path(__file__).with_name("trial.py").resolve()
BUILDER = ROOT / "tools/project_builder/nova_game.py"
FEATURE = "Scripts/Features/TrialChange.cs"
CASES = {
    "Starfall": ("Scripts/Hud.cs", 36, b"8u, Mint", b"8u, TrialChange.TitleAccent()", b"0xff7a45ffu"),
    "Starport": ("Scripts/Game.cs", 46, b"h * .2f * lift", b"h * TrialChange.LiftRatio() * lift", b".18f"),
}


def snapshot(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


class TrialTests(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        self.original = self.work / "原版 工程"
        self.out = self.work / "修改 后"

    def run_cli(self, script, *args, success=True):
        proc = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", script, *args],
                              cwd=self.work, capture_output=True, timeout=120)
        self.assertEqual(proc.returncode, 0 if success else 2, (proc.stdout, proc.stderr))
        reply = json.loads(proc.stdout)
        self.assertIs(reply["ok"], success)
        if script == TRIAL:
            self.assertEqual(reply["stage"], "trial")
        if success:
            return reply["result"]
        self.assertNotIn("result", reply)
        self.assertTrue(reply["error"]["reason"])
        return reply["error"]["code"]

    def test_both_copies_change_only_the_documented_bytes(self):
        originals = {game: snapshot(ROOT / "games" / game) for game in CASES}
        for game, (path, line, old, new, value) in CASES.items():
            for eol in (b"\n", b"\r\n"):
                with self.subTest(game=game, eol=eol):
                    name = f"副本 {game} {len(eol)}"
                    base = shutil.copytree(ROOT / "games" / game, self.work / name)
                    caller = base / path
                    data = eol.join(caller.read_bytes().splitlines())
                    caller.write_bytes(b"\xef\xbb\xbf" + data.replace(eol, b"\n", 1))
                    before = snapshot(base)
                    out = self.work / (name + " 改")
                    result = self.run_cli(TRIAL, "--project", name, "--out", out.name)
                    self.assertEqual(snapshot(base), before)
                    self.assertEqual(result["namespace"], game.lower())
                    self.assertEqual(result["caller"], f"{path}:{line}")
                    self.assertEqual(result["breakpoint"], FEATURE + ":10")
                    self.assertEqual(result["eol"], "CRLF" if len(eol) == 2 else "LF")
                    after = snapshot(out)
                    self.assertEqual(before[path].count(old), 1)
                    self.assertEqual(after, {**before, path: before[path].replace(old, new),
                                             FEATURE: after[FEATURE]})
                    self.assertIn(b"[MethodImpl(MethodImplOptions.NoInlining)]", after[FEATURE])
                    self.assertEqual(after[FEATURE].split(eol)[9], b"        return " + value + b";")
                    self.assertEqual(result["files"], {
                        key: {"before": sha256(before[key]).hexdigest() if key in before else None,
                              "after": sha256(after[key]).hexdigest()} for key in (path, FEATURE)})
        for game, baseline in originals.items():
            self.assertEqual(snapshot(ROOT / "games" / game), baseline)

    def test_refuse_missing_or_ambiguous_call_site_then_retry(self):
        shutil.copytree(ROOT / "games/Starfall", self.original)
        path = self.original / "Scripts/Hud.cs"
        original = path.read_bytes()
        for data in (original.replace(b"8u, Mint", b"8u, Gold"), original + original):
            path.write_bytes(data)
            self.run_cli(TRIAL, "--project", self.original, "--out", self.out, success=False)
            self.assertFalse(self.out.exists())
            self.assertEqual(path.read_bytes(), data)
        path.write_bytes(original)
        self.run_cli(TRIAL, "--project", self.original, "--out", self.out)
        self.assertTrue((self.out / FEATURE).is_file())

    def test_protect_existing_project_feature_and_destination(self):
        shutil.copytree(ROOT / "games/Starport", self.original)
        self.run_cli(TRIAL, "--project", self.original, "--out", self.out)
        before = snapshot(self.work)
        for source, target in ((self.original, self.out), (self.original, self.original / "nested"),
                               (self.original, self.out / "nested"), (self.out, self.work / "second")):
            with self.subTest(target=target):
                self.run_cli(TRIAL, "--project", source, "--out", target, success=False)
                self.assertEqual(snapshot(self.work), before)

    @unittest.skipUnless(os.environ.get("NovaLanguageDir"), "set NovaLanguageDir to an installed SDK")
    def test_msbuild_assembly_symbols_missing_source_and_recovery(self):
        language = Path(os.environ["NovaLanguageDir"]).resolve()
        common = ["-p:NuGetAudit=false", f"-p:NovaLanguageDir={language}"]

        def dotnet(*args, success=True):
            proc = subprocess.run(["dotnet", *args], cwd=self.work, capture_output=True, timeout=180,
                                  env={**os.environ, "DOTNET_CLI_UI_LANGUAGE": "en-US", "DOTNET_NOLOGO": "1"})
            self.assertEqual(proc.returncode == 0, success, (proc.stdout, proc.stderr))
            return proc.stdout

        def build(project, label, success=True):
            artifacts = self.work / label
            log = dotnet("build", project, "--artifacts-path", artifacts, "--disable-build-servers",
                         "-c", "Debug", *common, success=success)
            if success:
                return artifacts / "bin" / project.stem / "debug" / (project.stem + ".dll")
            self.assertFalse(list(artifacts.rglob(project.stem + ".dll")))
            return log

        probe = self.work / "symbols/Probe.csproj"
        probe.parent.mkdir()
        probe.write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
                         '<TargetFramework>net10.0</TargetFramework></PropertyGroup></Project>', encoding="utf-8")
        (probe.parent / "Program.cs").write_text(PDB_PROBE, encoding="utf-8")
        reader = build(probe, "probe-build")
        for game, (path, line, *_) in CASES.items():
            with self.subTest(game=game):
                out = self.work / (game + " 项目")
                self.run_cli(TRIAL, "--project", ROOT / "games" / game, "--out", out)
                project = out / (game + ".csproj")
                items = json.loads(dotnet("msbuild", project, "-getItem:Compile", *common))["Items"]["Compile"]
                sources = [Path(i["FullPath"]).relative_to(out).as_posix() for i in items
                           if Path(i["FullPath"]).is_relative_to(out)]
                prepared = self.work / (game + " 组装")
                result = self.run_cli(BUILDER, "prepare", "--project", out, "--language", language,
                                      "--target", "windows", "--profile", "development", "--out", prepared)
                self.assertCountEqual(sources, result["sources"])
                self.assertIn(FEATURE, sources)
                for name in sources:
                    staged = prepared / "game" / Path(name).relative_to("Scripts")
                    self.assertEqual(staged.read_bytes(), (out / name).read_bytes())
                feature = out / FEATURE
                dotnet(reader, build(project, game + "-good"), feature)
                moved = feature.rename(self.work / (game + ".saved"))
                error = build(project, game + "-missing", success=False)
                self.assertIn(f"{Path(path).name}({line},".encode(), error)
                self.assertRegex(error, rb"CS0103.*TrialChange")
                moved.rename(feature)
                dotnet(reader, build(project, game + "-restored"), feature)


# Confirm a real, non-hidden sequence point and its source checksum without starting the game.
PDB_PROBE = """
using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Security.Cryptography;

using var pe = new PEReader(File.OpenRead(args[0]));
using var provider = MetadataReaderProvider.FromPortablePdbStream(File.OpenRead(Path.ChangeExtension(args[0], "pdb")));
var dll = pe.GetMetadataReader();
var pdb = provider.GetMetadataReader();
var type = dll.TypeDefinitions.Select(dll.GetTypeDefinition).Single(t => dll.GetString(t.Name) == "TrialChange");
var method = type.GetMethods().Single();
if (!dll.GetMethodDefinition(method).ImplAttributes.HasFlag(MethodImplAttributes.NoInlining))
    throw new Exception("TrialChange can be inlined");
var point = pdb.GetMethodDebugInformation(method).GetSequencePoints().Single(p => !p.IsHidden && p.StartLine == 10);
var document = pdb.GetDocument(point.Document);
if (Path.GetFullPath(pdb.GetString(document.Name)) != Path.GetFullPath(args[1]) ||
    !pdb.GetBlobBytes(document.Hash).SequenceEqual(SHA256.HashData(File.ReadAllBytes(args[1]))))
    throw new Exception("TrialChange.cs:10 belongs to another source");
"""


if __name__ == "__main__":
    unittest.main()
