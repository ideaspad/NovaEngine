"""Offline package checks. These fixtures exercise publication rules, never a platform runtime."""
import base64
import hashlib
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/project_builder"))
from nova_builder import platform


def digest(data):
    return hashlib.sha256(data).hexdigest()


def write(file, value):
    data = json.dumps(value).encode("utf-8")
    file.write_bytes(data)
    return digest(data)


def cook(folder, variant, profile="development"):
    folder.mkdir()
    compatibility = "c" * 64
    packs = {}
    for group in ("startup", "onDemand"):
        name = group + ".pack"
        payload = b"NPK1" + bytes(12) + bytes.fromhex(compatibility) + variant
        (folder / name).write_bytes(payload)
        packs[group] = dict(file=name, sha256=digest(payload), size=len(payload))
    revision = write(folder / "catalog.json", dict(target="windows", schema="nova.library.catalog",
                     version=1, compatibility=compatibility, packs=packs, assets={}, graph=dict(groups={})))
    delivery = dict(schema="nova.library.delivery.v1", linked=False, buildId="b" * 64, target="windows",
                    compatibility=compatibility, profile=profile, abi=1 if profile == "development" else 3,
                    contentRevision=revision, catalog=dict(file="catalog.json", sha256=revision), packs=packs)
    if profile == "development":
        pin = write(folder / "sources.json", dict(buildId=delivery["buildId"], contentRevision=revision,
                                                groups={}, assets={}))
        delivery["sourceMap"] = dict(file="sources.json", sha256=pin)
    return write(folder / "delivery.json", delivery)


class PackageTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.p, self.q = self.root / "p", self.root / "q"
        self.base, self.alternate = cook(self.p, b"A"), cook(self.q, b"B")

    def pair(self):
        return platform._pair(self.p, self.base, self.q, self.alternate, "windows", "development")

    def test_delivery_must_have_an_independent_pin_and_match_its_target(self):
        self.assertNotEqual(self.pair()["p"]["contentRevision"], self.pair()["q"]["contentRevision"])
        for pin, target, profile in ((None, "windows", "development"), (self.alternate, "windows", "development"),
                                     (self.base, "web", "development"), (self.base, "windows", "shipping")):
            with self.subTest(pin=pin, target=target, profile=profile), self.assertRaises(ValueError):
                platform._content(self.p, pin, target, profile)
        with self.assertRaisesRegex(ValueError, "two distinct"):
            platform._pair(self.p, self.base, self.p, self.base, "windows", "development")

    def test_same_size_damage_and_mapping_swaps(self):
        expected = self.pair()
        for name in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack", "sources.json"):
            path = self.p / name
            original = path.read_bytes()
            path.write_bytes((self.q / name).read_bytes())
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.pair()
            path.write_bytes(original)
            self.assertEqual(expected, self.pair())

    def test_reissued_but_inconsistent_manifests(self):
        path = self.p / "delivery.json"
        original = json.loads(path.read_bytes())
        for key, value in (("abi", True), ("buildId", "0" * 64), ("contentRevision", "0" * 64),
                           ("linked", True), ("compatibility", "d" * 64), ("catalog", {"file": "../catalog.json"}),
                           ("sourceMap", {"file": "sources.json", "sha256": "0" * 64})):
            self.base = write(path, original | {key: value})
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.pair()
        self.base = write(path, original)
        self.pair()

    def test_no_shipping_map_or_additional_files(self):
        folder = self.root / "shipping"
        pin = cook(folder, b"A", "shipping")
        platform._content(folder, pin, "windows", "shipping")
        shutil.copyfile(self.p / "sources.json", folder / "sources.json")
        with self.assertRaisesRegex(ValueError, "unexpected file"):
            platform._content(folder, pin, "windows", "shipping")
        (self.q / "extra").write_bytes(b"")
        with self.assertRaisesRegex(ValueError, "unexpected file"):
            self.pair()

    def test_loader_rejects_a_mixed_managed_publish_even_before_pinning(self):
        app = self.root / "app"
        framework = app / "_framework"
        framework.mkdir(parents=True)
        game = framework / "NovaBrowser.example.wasm"
        native = framework / "dotnet.native.example.wasm"
        game.write_bytes(b"assembly")
        ids = ["a" * 64, self.base, self.alternate]
        native.write_bytes(" ".join(ids).encode("ascii"))
        write(framework / "dotnet.js", [
            dict(name=p.name, hash="sha256-" + base64.b64encode(hashlib.sha256(p.read_bytes()).digest()).decode())
            for p in (game, native)])
        receipt = dict(target="web", language="managed", content=self.pair(), buildId=ids[0])
        platform._linked_image(app, receipt | dict(files=platform._files(app)))
        for path in (game, native):
            original = path.read_bytes()
            path.write_bytes(original + b"!")
            with self.subTest(path=path.name), self.assertRaisesRegex(ValueError, "browser loader"):
                platform._linked_image(app, receipt | dict(files=platform._files(app)))
            path.write_bytes(original)

        receipt.update(target="windows", languageBuildId="b" * 64)
        payload = (" ".join(ids) + " " + receipt["languageBuildId"]).encode("ascii")
        for name in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json"):
            data = name.encode("ascii")
            (app / name).write_bytes(data)
            payload += hashlib.sha256(data).digest()
        (app / "NovaGame.exe").write_bytes(payload)
        platform._linked_image(app, receipt | dict(files=platform._files(app)))
        (app / "Game.dll").write_bytes(b"other build")
        with self.assertRaisesRegex(ValueError, "Windows loader"):
            platform._linked_image(app, receipt | dict(files=platform._files(app)))

    def test_fresh_output_and_unique_json(self):
        with self.assertRaises(FileExistsError):
            platform._fresh(self.q, self.p)
        with self.assertRaises(ValueError):
            platform._fresh(self.p / "output", self.p)
        self.assertFalse((self.p / "output").exists())
        bad = self.root / "bad.json"
        bad.write_bytes(b'{"target":"windows","target":"web"}')
        with self.assertRaisesRegex(ValueError, "duplicate"):
            platform._read(bad, digest(bad.read_bytes()))

    def test_publication_io_failure_keeps_the_executable_staged(self):
        for name in ("receipt.pending", "receipt.json", "staging"):
            folder = self.root / name
            staged = folder / "staging"
            staged.mkdir(parents=True)
            (staged / "NovaGame.exe").write_bytes(b"fixture")
            # File creation, manifest promotion and deployment promotion
            # must all fail without leaving a discoverable app/.
            if name == "receipt.pending":
                (folder / name).touch()
            else:
                original = Path.rename

                def rename(path, target):
                    if target.name == ("app" if name == "staging" else name):
                        raise OSError("publication interrupted")
                    return original(path, target)

            with self.subTest(name=name), self.assertRaises(OSError):
                if name == "receipt.pending":
                    platform._activate(folder, {})
                else:
                    with patch.object(Path, "rename", rename):
                        platform._activate(folder, {})
            self.assertTrue((staged / "NovaGame.exe").exists())
            self.assertFalse((folder / "app").exists())
            self.assertFalse((folder / "receipt.json").exists())

    def test_relocated_kit_and_input_drift(self):
        # Exercise real export and publication with a controlled stand-in for the compiler.
        sdk, kit, project = (self.root / k for k in ("sdk", "kit", "game"))
        metadata = sdk / "language/share/NovaLanguage/manifest.json"
        metadata.parent.mkdir(parents=True)
        write(metadata, dict(platform="windows", callConvention="cdecl", abiVersion=1, buildId="a" * 64))
        (sdk / "sample.lib").write_bytes(b"library")
        pin = write(self.root / "sdk.json", platform._files(sdk))
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            platform.export(sdk=sdk, sdk_pin="f" * 64, target="windows", out=kit)
        packed = platform.export(sdk=sdk, sdk_pin=pin, target="windows", out=kit)
        moved = kit.rename(self.root / "relocated kit")
        project.mkdir()
        for name in ("project.cpp", "project.h", "native.cpp", "Game.cs"):
            (project / name).write_text("input", encoding="utf-8")
        options = dict(kit_pin=packed["kit"], project=project, language="native", profile="development", jobs=1,
                       base=self.p, base_pin=self.base, alternate=self.q, alternate_pin=self.alternate)

        def compile_fixture(**args):
            self.assertTrue((args["source"] / "generated/packages.hpp").is_file())
            (args["work"] / "test.map").write_bytes(b"map")
            ids = [args["build_id"], "a" * 64, self.base, self.alternate]
            (args["output"] / "NovaGame.exe").write_bytes(" ".join(ids).encode("ascii"))
            return dict(entry="NovaGame.exe", backend="d3d12", map="test.map", runtime=None,
                        languageBuildId="a" * 64, archives={"sample.lib": digest(b"library")})

        def changed(**args):
            result = compile_fixture(**args)
            (project / "native.cpp").write_text("changed", encoding="utf-8")
            return result

        with patch.object(platform, "_HERE", moved), patch.object(platform, "_tools", return_value={}), \
                patch("nova_builder.platform_windows.build", side_effect=changed) as compiler:
            stale = self.root / "stale"
            with self.assertRaisesRegex(ValueError, "changed"):
                platform.build(out=stale, **options)
            self.assertFalse((stale / "app").exists())
            self.assertFalse((stale / "receipt.json").exists())
            self.assertTrue((stale / "work/test.map").is_file())
            compiler.side_effect = compile_fixture
            valid = self.root / "current"
            result = platform.build(out=valid, **options)
            self.assertEqual(result, platform.verify(package=valid, pin=result["receipt"]))
            with self.assertRaises(ValueError):
                platform.verify(package=valid, pin="a" * 64)
            (valid / "app/NovaGame.exe").write_bytes(b"Test only")
            with self.assertRaisesRegex(ValueError, "changed"):
                platform.verify(package=valid, pin=result["receipt"])
            wrong = json.loads((valid / "receipt.json").read_bytes())
            wrong["files"] = platform._files(valid / "app")
            with self.assertRaisesRegex(ValueError, "linked program"):
                platform._deployment(valid / "app", wrong)
            (moved / "sdk/sample.lib").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "changed"):
                platform.build(out=self.root / "untrusted", **options)
            self.assertEqual(compiler.call_count, 2)

    def test_windows_managed_shipping_verifies_filtered_framework_against_full_toolchain_hash(self):
        sdk, kit, project = (self.root / k for k in ("win-sdk", "win-kit", "win-game"))
        metadata = sdk / "language/share/NovaLanguage/manifest.json"
        metadata.parent.mkdir(parents=True)
        write(metadata, dict(platform="windows", callConvention="cdecl", abiVersion=1, buildId="a" * 64))
        (sdk / "sample.lib").write_bytes(b"library")
        pin = write(self.root / "sdk.json", platform._files(sdk))
        packed = platform.export(sdk=sdk, sdk_pin=pin, target="windows", out=kit)
        project.mkdir()
        for name in ("project.cpp", "project.h", "native.cpp", "Game.cs"):
            (project / name).write_text("input", encoding="utf-8")

        ship_p, ship_q = self.root / "sp", self.root / "sq"
        sp_pin, sq_pin = cook(ship_p, b"A", "shipping"), cook(ship_q, b"B", "shipping")

        dotnet_root = self.root / "dotnet-root"
        dotnet_exe = dotnet_root / "dotnet.exe"
        dotnet_root.mkdir()
        dotnet_exe.write_bytes(b"dotnet")
        fxr = dotnet_root / "host/fxr/10.0.14/hostfxr.dll"
        fxr.parent.mkdir(parents=True)
        fxr.write_bytes(b"hostfxr")
        fw_src = dotnet_root / "shared/Microsoft.NETCore.App/10.0.14"
        fw_src.mkdir(parents=True)
        for name in ("hostpolicy.dll", "coreclr.dll", "clrjit.dll", "System.Private.CoreLib.dll",
                     "createdump.exe", "mscordbi.dll"):
            (fw_src / name).write_bytes(name.encode("ascii"))
        (dotnet_root / "LICENSE.txt").write_bytes(b"license")
        (dotnet_root / "ThirdPartyNotices.txt").write_bytes(b"notices")

        full_fw_hash = hashlib.sha256(platform._canonical(platform._files(fw_src))).hexdigest()
        fake_tools = {
            "dotnetSdk": "10.0.403",
            "runtime": "10.0.14",
            "hostfxr": platform._sha(fxr),
            "framework": full_fw_hash,
        }

        def make_compiler(*, leak_debug: bool):
            def _compile(**args):
                (args["work"] / "test.map").write_bytes(b"map")
                out = args["output"]
                for name in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json"):
                    (out / name).write_bytes(name.encode("ascii"))
                payload = (" ".join([args["build_id"], "a" * 64, sp_pin, sq_pin])).encode("ascii")
                for name in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json"):
                    payload += hashlib.sha256((out / name).read_bytes()).digest()
                (out / "NovaGame.exe").write_bytes(payload)
                dst_fxr = out / "dotnet/host/fxr/10.0.14/hostfxr.dll"
                dst_fxr.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(fxr, dst_fxr)
                dst_fw = out / "dotnet/shared/Microsoft.NETCore.App/10.0.14"
                from nova_builder import platform_windows as win_backend
                shutil.copytree(
                    fw_src,
                    dst_fw,
                    ignore=None if (args["development"] or leak_debug) else win_backend._shipping_ignore,
                )
                return dict(
                    entry="NovaGame.exe",
                    backend="d3d12",
                    map="test.map",
                    runtime={
                        "version": "10.0.14",
                        "sdk": "10.0.403",
                        "mode": "app-local-jit",
                        "trimmed": False,
                        "hostfxr": "dotnet/host/fxr/10.0.14/hostfxr.dll",
                    },
                    languageBuildId="a" * 64,
                    archives={"sample.lib": digest(b"library")},
                )
            return _compile

        base_opts = dict(
            kit_pin=packed["kit"],
            project=project,
            language="managed",
            profile="shipping",
            jobs=1,
            base=ship_p,
            base_pin=sp_pin,
            alternate=ship_q,
            alternate_pin=sq_pin,
            dotnet=dotnet_exe,
        )
        with patch.object(platform, "_HERE", kit), patch.object(platform, "_tools", return_value=fake_tools):
            with patch("nova_builder.platform_windows.build", side_effect=make_compiler(leak_debug=False)):
                ok_dir = self.root / "ship-ok"
                result = platform.build(out=ok_dir, **base_opts)
                self.assertEqual(result, platform.verify(package=ok_dir, pin=result["receipt"]))
                receipt = json.loads((ok_dir / "receipt.json").read_bytes())
                self.assertEqual(receipt["inputs"]["tools"]["framework"], full_fw_hash)
                self.assertNotIn("dotnet/shared/Microsoft.NETCore.App/10.0.14/createdump.exe", receipt["files"])
                self.assertNotIn("dotnet/shared/Microsoft.NETCore.App/10.0.14/mscordbi.dll", receipt["files"])
            with patch("nova_builder.platform_windows.build", side_effect=make_compiler(leak_debug=True)):
                with self.assertRaisesRegex(ValueError, "packaged CoreCLR differs"):
                    platform.build(out=self.root / "ship-leak", **base_opts)


if __name__ == "__main__":
    unittest.main()
