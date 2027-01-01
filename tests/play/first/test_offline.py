"""CPU-only PLFIRST-03 checks. Fixture bytes are deliberately non-executable."""
from contextlib import redirect_stdout
from hashlib import sha256
from io import StringIO
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


sys.path.insert(0, str(Path(__file__).resolve().parent))
import offline


VERSION = "10.0.16"
FRAMEWORK = "dotnet/shared/Microsoft.NETCore.App/" + VERSION
FXR = f"dotnet/host/fxr/{VERSION}/hostfxr.dll"


def encode(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":")).encode()


def write(path, obj):
    path.parent.mkdir(parents=True, exist_ok=True)
    data = obj if isinstance(obj, bytes) else encode(obj)
    path.write_bytes(data)
    return sha256(data).hexdigest()


def make_player(root, game, *, changed=True, kit="a" * 64, catalog=None):
    for name in ("LICENSE-Godot.txt", "THIRD_PARTY_NOTICES.md"):
        write(root / "licenses" / name, b"license fixture")
    app = root / "app"
    files = {}

    def add(name, obj):
        files[name] = write(app / name, obj)
        return files[name]

    add("dotnet/LICENSE.txt", b"license")
    add("dotnet/ThirdPartyNotices.txt", b"notice")
    add(FXR, b"host")
    native = {"coreclr.dll": {}, "clrjit.dll": {}, "hostpolicy.dll": {}}
    runtime = {"System.Private.CoreLib.dll": {}}
    for name in native.keys() | runtime.keys():
        add(f"{FRAMEWORK}/{name}", name.encode())
    deps = {f"Microsoft.NETCore.App.Runtime.win-x64/{VERSION}": dict(runtime=runtime, native=native)}
    add(f"{FRAMEWORK}/Microsoft.NETCore.App.deps.json",
        dict(targets={".NETCoreApp,Version=v10.0/win-x64": deps}))
    add(f"{FRAMEWORK}/.version", VERSION.encode())
    add(f"{FRAMEWORK}/Microsoft.NETCore.App.runtimeconfig.json", {})
    add("Game.dll", game.encode())
    add("Game.deps.json", {})
    config = dict(framework=dict(name="Microsoft.NETCore.App", version=VERSION), rollForward="Disable",
                  configProperties={"System.Reflection.Metadata.MetadataUpdater.IsSupported": False})
    add("Game.runtimeconfig.json", dict(runtimeOptions=config))
    content = {}
    for theme in ("p", "q"):
        data = (game + theme).encode()
        pack = add(f"{theme}/startup.pack", data)
        packs = dict(startup=dict(file="startup.pack", size=len(data), sha256=pack))
        assets = {str(i): dict(key=f"{(catalog or game).lower()}:art/{i}") for i in range(17)}
        revision = add(f"{theme}/catalog.json", dict(packs=packs, assets=assets))
        descriptor = dict(buildId=sha256(game.encode()).hexdigest(), compatibility="c" * 64,
                          contentRevision=revision)
        delivery = dict(target="windows", profile="shipping", packs=packs, catalog=dict(sha256=revision),
                        **descriptor)
        content[theme] = dict(delivery=add(f"{theme}/delivery.json", delivery), **descriptor)
    scripts = ["Game.cs", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"]
    scripts += (["Flight.cs", "Simulation.cs", "Hud.cs", "Game.Landscape.cs"]
                if game == "Starfall" else ["Game.Portrait.cs"])
    if changed:
        scripts.append("Features/TrialChange.cs")
    project = {name: sha256(name.encode()).hexdigest() for name in scripts}
    shared = dict(target="windows", language="managed", profile="shipping", content=content,
                  languageBuildId="b" * 64)
    inputs = dict(abi=3, kit=kit, sdkSha256="d" * 64, project=project,
                  sources={"project/" + key: value for key, value in project.items()},
                  tools=dict(runtime=VERSION, hostfxr=files[FXR]), **shared)
    build = sha256(encode(inputs)).hexdigest()
    image = (build + shared["languageBuildId"] + "".join(c["delivery"] for c in content.values())).encode()
    add("NovaGame.exe", image + b"".join(bytes.fromhex(files[key]) for key in
                                         ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json")))
    receipt = dict(schema="nova.platform.app.v1", entry="NovaGame.exe", backend="d3d12", linked=True,
                   buildId=build, sdkBuildId=shared["languageBuildId"], inputs=inputs, files=files,
                   runtime=dict(version=VERSION, mode="app-local-jit", hostfxr=FXR), **shared)
    return write(root / "receipt.json", receipt)


class OfflineTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix="离线 玩家 ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.fall, self.port = self.root / "星潮", self.root / "星港"
        self.a = make_player(self.fall, "Starfall")
        self.b = make_player(self.port, "Starport")

    def invoke(self, out, *extra, code=0):
        args = ["--starfall", str(self.fall), "--starfall-pin", self.a,
                "--starport", str(self.port), "--starport-pin", self.b, "--out", str(out), *extra]
        with redirect_stdout(StringIO()) as stdout:
            status = offline.main(args)
        reply = json.loads(stdout.getvalue())
        self.assertEqual(status, code, reply)
        self.assertEqual(reply["ok"], code == 0)
        return reply

    def test_relocates_both_packages_recovers_and_preserves_originals(self):
        out = self.root / "手工 拆包"
        with patch.object(subprocess, "run", side_effect=AssertionError("unexpected player")):
            reply = self.invoke(out)
        report = offline.load(Path(reply["result"]["report"]))
        self.assertFalse(reply["result"]["played"])
        self.assertFalse(report["networkDisconnectionVerified"])
        self.assertFalse(report["independentMachineVerified"])
        self.assertTrue(report["pairVerified"])
        for game, record in report["games"].items():
            self.assertEqual({row["case"] for row in record["rejections"]},
                             {"missingGame", "badContent", "swappedReceipt", "foreignPinAndReceipt",
                              "foreignTheme", "debugSymbols"})
            self.assertTrue(all(row["reason"] == row["expected"] for row in record["rejections"]))
            original, copy = Path(record["package"]), Path(record["recovered"])
            self.assertTrue(copy.is_relative_to(out / game))
            self.assertEqual(offline.inspect(game, copy, record["pin"], "changed"),
                             offline.inspect(game, original, record["pin"], "changed"))
            self.assertFalse((copy / "app/Game.dll").samefile(original / "app/Game.dll"))

    def test_rejects_mixed_pins_and_swapped_games_before_any_launch(self):
        with patch.object(subprocess, "run", side_effect=AssertionError("unexpected player")):
            self.a, self.b = self.b, self.a
            self.assertIn("receipt pin", self.invoke(self.root / "pin", "--play", code=2)["error"]["reason"])
            self.fall, self.port = self.port, self.fall
            self.assertIn("Starfall", self.invoke(self.root / "swap", "--play", code=2)["error"]["reason"])

    def test_mixed_kit_and_original_variant_fail_closed(self):
        self.b = make_player(self.port, "Starport", kit="e" * 64)
        self.assertIn("kit", self.invoke(self.root / "kit", code=2)["error"]["reason"])
        self.b = make_player(self.port, "Starport", changed=False)
        self.assertIn("variant", self.invoke(self.root / "mixed", code=2)["error"]["reason"])
        self.a = make_player(self.fall, "Starfall", changed=False)
        self.invoke(self.root / "wrong", "--variant", "changed", code=2)
        self.invoke(self.root / "original", "--variant", "original")

    def test_rejects_foreign_catalog_even_with_matching_receipt(self):
        self.b = make_player(self.port, "Starport", catalog="Starfall")
        self.assertIn("Starport", self.invoke(self.root / "foreign", code=2)["error"]["reason"])

    def test_no_development_payload_even_if_listed_in_receipt(self):
        for name in ("Game.pdb", "src/Game.cs", "dotnet/sdk/csc.dll", f"{FRAMEWORK}/mscordbi.dll"):
            with self.subTest(name=name):
                copy = shutil.copytree(self.port, self.root / ("test-" + Path(name).name))
                receipt = offline.load(copy / "receipt.json")
                path = copy / "app" / name
                receipt["files"][name] = write(path, b"not for players")
                pin = write(copy / "receipt.json", receipt)
                reason = "unexpected shipping symbols" if name == "Game.pdb" else "unexpected shipping file"
                with self.assertRaisesRegex(ValueError, reason):
                    offline.inspect("Starport", copy, pin, "changed")

    def test_prevents_extra_directories_missing_license_and_changed_license(self):
        (self.port / "app/cache").mkdir()
        self.assertIn("empty", self.invoke(self.root / "cache", code=2)["error"]["reason"])
        (self.port / "app/cache").rmdir()
        license_file = self.port / "licenses/LICENSE-Godot.txt"
        license_file.unlink()
        self.invoke(self.root / "missing", code=2)
        license_file.write_bytes(b"other")
        self.assertIn("licenses", self.invoke(self.root / "mixed", code=2)["error"]["reason"])

    def test_missing_local_framework_file_cannot_be_hidden_by_repinning(self):
        name = f"{FRAMEWORK}/hostpolicy.dll"
        (self.port / "app" / name).unlink()
        receipt = offline.load(self.port / "receipt.json")
        del receipt["files"][name]
        self.b = write(self.port / "receipt.json", receipt)
        self.assertIn("hostpolicy.dll", self.invoke(self.root / "missing-runtime", code=2)["error"]["reason"])

    def test_never_writes_to_a_package_or_existing_target(self):
        self.invoke(self.fall / "out", code=2)
        self.assertFalse((self.fall / "out").exists())
        existing = self.root / "used"
        write(existing / "offline.json", b"keep")
        self.invoke(existing, code=2)
        self.assertEqual((existing / "offline.json").read_bytes(), b"keep")

    @unittest.skipUnless(os.name == "nt", "Win32 process environment")
    def test_driver_programdata_survives_desktop_filter_outside_player(self):
        run = self.root / "独立 用户"
        with patch.dict(os.environ, dict(ProgramData="inherited", SystemDrive="Z:", DOTNET_ROOT="private")):
            env = offline._environment(run)
        cwd = run / "play/cwd"
        cwd.mkdir(parents=True)
        # Exercise the real second-stage filter without constructing a window.
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", "-c",
                   "import json, pathlib, sys; sys.path.insert(0, sys.argv[1]); import desktop; "
                   "print(json.dumps(desktop._environment(pathlib.Path.cwd())))",
                   str(offline.ACCEPTANCE)]
        result = subprocess.run(command, cwd=cwd, env=env, capture_output=True, check=True)
        child = {k.upper(): v for k, v in json.loads(result.stdout).items()}
        data = Path(child["PROGRAMDATA"])
        self.assertEqual(data, run / "ProgramData")
        self.assertTrue(data.is_dir())
        self.assertEqual(child["SYSTEMDRIVE"], Path(child["SYSTEMROOT"]).drive)
        self.assertEqual(child["PATH"], env["PATH"])
        self.assertEqual(Path(child["TEMP"]), cwd)
        self.assertEqual(Path(child["TMP"]), cwd)
        self.assertEqual(child["DOTNET_MULTILEVEL_LOOKUP"], "0")
        self.assertNotIn("DOTNET_ROOT", child)
        logs = Path("NVIDIA Corporation/umdlogs")
        (data / logs).mkdir(parents=True)
        offline.inspect("Starfall", self.fall, self.a, "changed")
        (self.fall / "app" / logs).mkdir(parents=True)
        with self.assertRaisesRegex(ValueError, "unexpected empty application directory"):
            offline.inspect("Starfall", self.fall, self.a, "changed")

    def _mock_play(self, command, **options):
        def arg(key):
            return command[command.index("--" + key) + 1]

        self.assertEqual(command[:6], [sys.executable, "-I", "-B", "-S", "-X", "utf8"])
        env = options["env"]
        self.assertTrue({"DOTNET_ROOT", "NUGET_PACKAGES", "PYTHONPATH", "INCLUDE"}.isdisjoint(env))
        self.assertEqual(env["DOTNET_MULTILEVEL_LOOKUP"], "0")
        self.assertEqual(env["PATH"].split(os.pathsep), [str(self.root / "Windows/System32"),
                                                         str(self.root / "Windows")])
        self.assertFalse(list(options["cwd"].iterdir()))
        self.assertFalse(list(Path(env["TEMP"]).iterdir()))
        package, out = Path(arg("package")), Path(arg("out"))
        self.assertEqual(Path(env["ProgramData"]), out.parent / "ProgramData")
        self.assertTrue(Path(env["ProgramData"]).is_dir())
        self.assertEqual(env["SystemDrive"], Path(env["SystemRoot"]).drive)
        app = package / "app"
        fields = dict(game=arg("game"), pin=arg("pin"), profile="shipping", variant=arg("variant"),
                      quick="--quick" in command, returncode=0)
        modules = {"novagame.exe": str(app / "NovaGame.exe"), "dxgi.dll": "dxgi.dll", "d3d12.dll": "d3d12.dll",
                   "coreclr.dll": str(app / FRAMEWORK / "coreclr.dll"), "game.dll": str(app / "Game.dll")}
        child = dict(PATH=env["PATH"], TEMP=str(out / "cwd"), TMP=str(out / "cwd"), DOTNET_MULTILEVEL_LOOKUP="0")
        host = dict(stdout=write(out / "stdout.log", b"stdout"), stderr=write(out / "stderr.log", b""),
                    trace=write(out / "trace.json", dict(childEnv=child)))
        frames = dict(first=dict(file="first.ppm", sha256=write(out / "first.ppm", b"frame fixture")))
        record = dict(ok=True, pid=123, postVerified=True, package=str(package), query=[0] * 4,
                      queryAgain=[0] * 4, host=host, modules=modules, inputs=[dict(name="click")], frames=frames,
                      identity=dict(receipt=arg("pin")), **fields)
        write(out / "play.json", record)
        reply = dict(ok=True, stage="play", result=dict(report=str(out / "play.json"), **fields))
        return subprocess.CompletedProcess(command, 0, stdout=encode(reply), stderr=b"")

    def test_isolates_each_child_and_rechecks_local_modules_and_evidence(self):
        out = self.root / "isolated"
        with patch.dict(os.environ, dict(SystemRoot=str(self.root / "Windows"), DOTNET_ROOT="private",
                                         PYTHONPATH="private", NUGET_PACKAGES="private", INCLUDE="private")), \
                patch.object(subprocess, "run", side_effect=self._mock_play) as child:
            self.invoke(out, "--play", "--quick")
        self.assertEqual(child.call_count, 2)
        self.assertNotEqual(*[call.kwargs["env"]["TEMP"] for call in child.call_args_list])
        self.assertNotEqual(*[call.kwargs["env"]["ProgramData"] for call in child.call_args_list])
        report = out / "Starport/play/play.json"
        package = out / "Starport/恢复 玩家包"
        expected = dict(pin=self.b, game="Starport", variant="changed")
        record = offline.load(report)
        system_path = child.call_args.kwargs["env"]["PATH"]
        with self.assertRaisesRegex(ValueError, "unexpected player environment"):
            offline._check_play(package, report, expected, "developer-path")
        record["modules"]["mscordbi.dll"] = "external"
        write(report, record)
        with self.assertRaisesRegex(ValueError, "debugging"):
            offline._check_play(package, report, expected, system_path)
        del record["modules"]["mscordbi.dll"]
        record["modules"]["game.dll"] = str(self.port / "app/Game.dll")
        write(report, record)
        with self.assertRaisesRegex(ValueError, "external module"):
            offline._check_play(package, report, expected, system_path)
        record["modules"]["game.dll"] = str(package / "app/Game.dll")
        record["query"][0] = 1
        write(report, record)
        with self.assertRaisesRegex(ValueError, "development control"):
            offline._check_play(package, report, expected, system_path)
        record["query"][0] = 0
        write(report, record)
        write(report.parent / "first.ppm", b"changed")
        with self.assertRaisesRegex(ValueError, "frame digest"):
            offline._check_play(package, report, expected, system_path)

    def test_stops_and_keeps_first_driver_failure(self):
        out = self.root / "failed"
        reply = dict(ok=False, stage="play", error=dict(code="session", reason="failed test driver"))
        failed = subprocess.CompletedProcess([], 2, stdout=encode(reply), stderr=b"first error")
        with patch.dict(os.environ, dict(SystemRoot=str(self.root / "Windows"))), \
                patch.object(subprocess, "run", return_value=failed) as child:
            self.invoke(out, "--play", code=2)
        self.assertEqual(child.call_count, 1)
        self.assertEqual((out / "Starfall/play.stderr").read_bytes(), b"first error")
        self.assertIn("failed test driver", offline.load(out / "offline.json")["error"]["reason"])


if __name__ == "__main__":
    unittest.main()
