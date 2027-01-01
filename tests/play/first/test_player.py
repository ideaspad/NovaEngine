"""Exercise the platform verifier and player publication with non-executable fixtures."""
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT), str(ROOT / "tools/project_builder")]
from nova_builder import platform
from tests.library.platform.test_package import cook, digest, write
from tools.cli.export import player


VERSION = "10.0.16"
SHARED = f"dotnet/shared/Microsoft.NETCore.App/{VERSION}"
HOST = f"dotnet/host/fxr/{VERSION}/hostfxr.dll"
NOTICES = ("licenses/THIRD_PARTY_NOTICES.md", "licenses/LICENSE-Godot.txt")


def library_inventory(kit):
    sdk = kit / "sdk"
    selected = {}
    for module, folder in (("Graphics", "graphics/ship"), ("Resources", "resources/ship"),
                           ("CoreClr", "coreclr"), ("Language", "language"),
                           ("World", "world"), ("Runtime", "runtime")):
        config = sdk / folder / f"lib/cmake/Nova{module}/Nova{module}Config.cmake"
        config.parent.mkdir(parents=True)
        config.write_bytes(b"fixture")
        selected[f"{folder}/lib/nova_{module.lower()}.lib"] = None
    selected["resources/ship/lib/nova_world_resources.lib"] = None
    for name in (*selected, "resources/lib/nova_resources.lib", "graphics/dev/lib/nova_graphics.lib"):
        path = sdk / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(name.encode())
        if name in selected:
            selected[name] = digest(path.read_bytes())
    manifest = sdk / "language/share/NovaLanguage/manifest.json"
    manifest.parent.mkdir(parents=True)
    write(manifest, dict(functions={"Api": {"draw": 1}}))
    pin = write(kit / "kit.json", dict(files=platform._files(kit)))
    return pin, selected


def runtime(app):
    """Model the local .NET files, including one dependency stripped for shipping."""
    for path in (HOST, "dotnet/LICENSE.txt", "dotnet/ThirdPartyNotices.txt"):
        (app / path).parent.mkdir(parents=True, exist_ok=True)
        (app / path).write_bytes(path.encode())
    shared = app / SHARED
    shared.mkdir(parents=True)
    native = ("coreclr.dll", "clrjit.dll", "hostpolicy.dll")
    managed = ("System.Private.CoreLib.dll", "System.dll")
    for name in (*native, *managed, ".version", "Microsoft.NETCore.App.runtimeconfig.json"):
        (shared / name).write_bytes(name.encode())
    target = ".NETCoreApp,Version=v10.0/win-x64"
    group = dict(runtime=dict.fromkeys(managed, {}), native=dict.fromkeys((*native, "mscordbi.dll"), {}))
    write(shared / "Microsoft.NETCore.App.deps.json",
          dict(runtimeTarget=dict(name=target),
               targets={target: {f"Microsoft.NETCore.App.Runtime.win-x64/{VERSION}": group}}))
    write(app / "Game.runtimeconfig.json",
          dict(runtimeOptions=dict(rollForward="Disable", framework=dict(name="Microsoft.NETCore.App", version=VERSION),
                                   configProperties={"System.Reflection.Metadata.MetadataUpdater.IsSupported": False})))
    (app / "Game.dll").write_bytes(b"fixture assembly")
    (app / "Game.deps.json").write_bytes(b"{}")
    return dict(mode="app-local-jit", hostfxr=HOST, version=VERSION, sdk="10.0.405")


class PlayerExport(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use a temporary directory outside the checkout")
        self.root = self.work / "独立 SDK"
        self.package = self.work / "游戏 构建"
        self.out = self.work / "可搬迁 玩家"
        self.enterContext(patch.object(sys, "path", [str(self.root), *sys.path]))
        self.enterContext(patch.dict(sys.modules))
        for name in ("nova_platform.py", "nova_builder/__init__.py", "nova_builder/cmake_work.py",
                     "nova_builder/platform.py", "nova_builder/platform_windows.py"):
            path = self.root / "kit" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / "tools/project_builder" / name, path)
        (self.root / "licenses").mkdir()
        for name in (*NOTICES, "licenses/sdk-only.txt"):
            (self.root / name).write_bytes(name.encode())
        kit_pin, self.archives = library_inventory(self.root / "kit")
        self.install = dict(kitPin=kit_pin, sdkPin="2" * 64, languageBuildId="3" * 64, installPin="4" * 64,
                            files=platform._files(self.root))

    def build(self, profile="shipping"):
        app = self.package / "app"
        app.mkdir(parents=True)
        for name in ("src/project/Game.cs", "work/native/NovaGame.map", "work/Game.pdb"):
            path = self.package / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"private build input")
        p, q = (cook(app / key, key.encode(), profile) for key in ("p", "q"))
        content = platform._pair(app / "p", p, app / "q", q, "windows", profile)
        variant = dict(target="windows", profile=profile, language="managed", content=content,
                       languageBuildId=self.install["languageBuildId"])
        local = runtime(app)
        tools = dict(hostfxr=digest((app / HOST).read_bytes()), runtime=VERSION, dotnetSdk=local["sdk"])
        inputs = dict(variant, project={}, sources={}, tools=tools, kit=self.install["kitPin"],
                      sdkSha256=self.install["sdkPin"], abi=3 if profile == "shipping" else 1)
        if profile == "development":
            inputs["debugSymbols"] = "portable"
            (app / "Game.pdb").write_bytes(b"debug symbols")
        build_id = digest(platform._canonical(inputs))
        image = f"{build_id} {p} {q} {self.install['languageBuildId']}".encode()
        for name in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json"):
            image += bytes.fromhex(digest((app / name).read_bytes()))
        (app / "NovaGame.exe").write_bytes(image)
        self.receipt = dict(variant, schema="nova.platform.app.v1", linked=True, entry="NovaGame.exe",
                            backend="d3d12", sdkBuildId=self.install["languageBuildId"], buildId=build_id,
                            runtime=local, inputs=inputs, archives=self.archives)
        self.seal()
        return app

    def seal(self):
        self.receipt["files"] = platform._files(self.package / "app")
        self.pin = write(self.package / "receipt.json", self.receipt)

    def export(self, **overrides):
        options = dict(root=self.root, installation=self.install, package=self.package, pin=self.pin, out=self.out)
        return player.export_player(**(options | overrides))

    def reject(self, reason, **overrides):
        with self.assertRaisesRegex(ValueError, reason):
            self.export(**overrides)
        self.assertFalse(self.out.exists())
        self.assertEqual(list(self.work.glob(".nova-export-*")), [])

    def test_move_export_preserves_original_pin_and_only_published_files(self):
        app = self.build()
        before = platform._files(self.package)
        result = self.export()
        self.assertEqual(platform._files(self.package), before)
        self.assertEqual(result["package"], str(self.out))
        self.assertEqual(result["entry"], "NovaGame.exe")
        self.assertEqual(result["receipt"], self.pin)
        self.assertEqual(result["buildId"], self.receipt["buildId"])
        self.assertEqual(result["files"], len(self.receipt["files"]))
        self.assertEqual(result["licenses"], {name: self.install["files"][name] for name in NOTICES})
        moved = self.out.rename(self.work / "另一处 离线目录")
        self.assertEqual({p.name for p in moved.iterdir()}, {"app", "licenses", "receipt.json"})
        self.assertEqual(platform._files(moved / "app"), platform._files(app))
        self.assertEqual(player.check_licenses(root=self.root, package=moved), result["licenses"])
        self.package.rename(self.work / "removed")
        platform.verify(package=moved, pin=self.pin)
        self.export(package=moved)
        self.assertEqual(platform._files(moved), platform._files(self.out))

    def test_reject_development_even_with_valid_symbols_and_receipt(self):
        self.build("development")
        platform.verify(package=self.package, pin=self.pin)
        self.reject("shipping package")

    def test_reject_wrong_installation_pin_and_changed_content_then_recover(self):
        app = self.build()
        for key in ("kitPin", "sdkPin", "languageBuildId"):
            with self.subTest(key=key):
                self.reject("package SDK", installation=self.install | {key: "9" * 64})
        self.reject("mismatch", pin="0" * 64)
        for name in ("Game.dll", "p/startup.pack"):
            path = app / name
            original = path.read_bytes()
            path.write_bytes(b"wrong game")
            self.reject(name)
            path.write_bytes(original)
        self.export()

    def test_runtime_closure_is_checked_even_when_inventory_was_reissued(self):
        app = self.build()
        for name in ("mscordbi.dll", "Game.pdb", "Game.cs", "netcoredbg.exe", "extra.dll"):
            with self.subTest(name=name):
                path = app / SHARED / name
                path.write_bytes(b"unexpected")
                self.seal()
                self.reject("unexpected shipping runtime files")
                path.unlink()
        (app / SHARED / "System.dll").unlink()
        self.seal()
        self.reject("System.dll")

    def test_reissued_receipt_cannot_change_shipping_library_selection_or_digests(self):
        self.build()
        shipping = "graphics/ship/lib/nova_graphics.lib"
        dev = "graphics/dev/lib/nova_graphics.lib"
        missing = self.archives.copy()
        missing.pop(shipping)
        for archives in (missing, missing | {dev: self.install["files"]["kit/sdk/" + dev]},
                         self.archives | {shipping: "0" * 64}):
            with self.subTest(libraries=list(archives)):
                self.receipt["archives"] = archives
                self.seal()
                self.reject("Windows shipping archives")
        self.receipt["archives"] = self.archives
        self.seal()
        self.export()

    def test_refuse_overlapping_and_existing_outputs(self):
        self.build()
        for out in (self.package, self.root / "out", self.package / "app" / "new", self.work):
            with self.subTest(out=out):
                self.reject("overlap", out=out)
        self.out.mkdir()
        with self.assertRaisesRegex(ValueError, "exists"):
            self.export()
        marker = self.out / "untouched"
        marker.write_bytes(b"original")
        with self.assertRaisesRegex(ValueError, "exists"):
            self.export()
        self.assertEqual(marker.read_bytes(), b"original")

    def test_missing_changed_and_extra_license_entries(self):
        self.build()
        source = self.root / NOTICES[0]
        original = source.read_bytes()
        source.unlink()
        self.reject("THIRD_PARTY_NOTICES")
        source.write_bytes(b"unexpected edit")
        self.reject("differs from the verified installation")
        source.write_bytes(original)
        self.export()
        target = self.out / NOTICES[0]
        target.write_bytes(b"wrong notice")
        with self.assertRaisesRegex(ValueError, "THIRD_PARTY_NOTICES"):
            player.check_licenses(root=self.root, package=self.out)
        target.write_bytes(original)
        (self.out / "licenses/Game.cs").write_text("extra", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "license"):
            player.check_licenses(root=self.root, package=self.out)

    def test_reject_hard_links_without_touching_inputs(self):
        app = self.build()
        link = self.work / "another"
        for path in (self.package / "receipt.json", app / "Game.dll", self.root / NOTICES[0]):
            with self.subTest(path=path):
                link.hardlink_to(path)
                self.reject("hard.link|independent")
                link.unlink()
        self.export()

    def test_reject_directory_redirects_at_source_and_destination(self):
        self.build()
        alias = self.work / "alias"
        try:
            alias.symlink_to(self.package, target_is_directory=True)
        except (NotImplementedError, OSError) as exc:
            self.skipTest(f"Directory symlinks unavailable: {exc}")
        self.reject("link|reparse", package=alias)
        self.reject("link|reparse", out=alias / "new")
        self.assertFalse((self.package / "new").exists())

    def test_reverify_staged_content_and_keep_concurrently_created_output(self):
        self.build()
        copy = player._copy_player

        def damaged(root, package, stage):
            copy(root, package, stage)
            (stage / "app/p/startup.pack").write_bytes(b"bad copy")

        def occupied(root, package, stage):
            copy(root, package, stage)
            self.out.mkdir()

        with patch.object(player, "_copy_player", damaged):
            self.reject("startup.pack")
        with patch.object(player, "_copy_player", occupied), self.assertRaisesRegex(ValueError, "exists"):
            self.export()
        self.assertEqual(list(self.out.iterdir()), [])
        self.assertEqual(list(self.work.glob(".nova-export-*")), [])


if __name__ == "__main__":
    unittest.main()
