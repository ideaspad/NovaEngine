"""RFLOAD-03 build checks. No compiler, game process or graphics device required."""
from pathlib import Path
import tempfile
import unittest

import build


BUILD_ID = "a" * 64
IMAGE = (BUILD_ID + "\0NOVA_FIXTURE_SESSION\0").encode("utf-16-le")


def metadata(mode):
    package = mode == "package"
    result = {
        "Game": {"imports": ["NovaPackImage", "NovaPackBind"]},
        "PreviewLoader": {"statics": package, "methods": ["Decode"]},
        "SourceStore": {"statics": package, "nested": ["<>c"],
                        "methods": ["Parse", "CheckName", "ValidateImage", "ValidRect"]},
    }
    if package:
        result["PackReader"] = {"methods": ["Startup", "Complete"]}
    else:
        result["PreviewLoader"]["methods"] += [".ctor", "Prepare", "Verify", "Closure", "get_Reads"]
        result["SourceStore"]["methods"] += [".ctor", "Capture", "Verify", "Scan", "Read"]
        result["SourceStore"]["nested"].append("Snapshot")
    return result


class FixtureBuildTests(unittest.TestCase):
    def test_reader_belongs_only_to_package(self):
        for mode, other in (("source", "package"), ("package", "source")):
            meta = metadata(mode)
            build._check_managed(mode, meta, IMAGE, BUILD_ID)
            with self.assertRaisesRegex(ValueError, "wrong delivery reader"):
                build._check_managed(other, meta, IMAGE, BUILD_ID)

    def test_development_operations_stripped(self):
        for owner in ("PreviewLoader", "SourceStore"):
            for name in metadata("source")[owner]["methods"]:
                meta = metadata("package")
                if name in meta[owner]["methods"]:
                    continue
                meta[owner]["methods"].append(name)
                with self.subTest(owner=owner, name=name), self.assertRaisesRegex(ValueError, "in package"):
                    build._check_managed("package", meta, IMAGE, BUILD_ID)
        meta = metadata("package")
        meta["SourceStore"]["nested"].append("Snapshot")
        with self.assertRaisesRegex(ValueError, "project access in package"):
            build._check_managed("package", meta, IMAGE, BUILD_ID)

    def test_mixed_loader_profile(self):
        for mode in build.MODES:
            meta = metadata(mode)
            meta["SourceStore"]["statics"] = not meta["SourceStore"]["statics"]
            with self.assertRaisesRegex(ValueError, "wrong loader profile"):
                build._check_managed(mode, meta, IMAGE, BUILD_ID)

    def test_source_must_retain_capture(self):
        meta = metadata("source")
        meta["SourceStore"]["methods"].remove("Capture")
        with self.assertRaisesRegex(ValueError, "missing project access"):
            build._check_managed("source", meta, IMAGE, BUILD_ID)

    def test_wrong_build_or_session(self):
        for mode in build.MODES:
            for image in (BUILD_ID.encode("utf-16-le"), IMAGE + "NOVA_PREVIEW_ROOT".encode("utf-16-le"),
                          IMAGE.replace(BUILD_ID.encode("utf-16-le"), ("b" * 64).encode("utf-16-le"))):
                with self.assertRaisesRegex(ValueError, "wrong managed identity"):
                    build._check_managed(mode, metadata(mode), image, BUILD_ID)

    def test_preview_controls_absent(self):
        for mode in build.MODES:
            meta = metadata(mode)
            meta["Game"]["imports"].append("NovaPreviewStage")
            with self.assertRaisesRegex(ValueError, "unexpected native imports"):
                build._check_managed(mode, meta, IMAGE, BUILD_ID)

    def test_exact_native_exports(self):
        def dump(names):
            return "\n".join(f"   {i + 1}    {i} 00007F50 {name}" for i, name in enumerate(names))

        names = ["NovaGameDraw", "NovaGameInput", "NovaPackBind", "NovaPackImage"]
        self.assertEqual(build._exports(dump(names)), names)
        for wrong in (names[1:], names + [names[0]], names + ["NovaPreviewBind"], names[1:] + ["NovaPreviewStage"]):
            with self.assertRaisesRegex(ValueError, "unexpected fixture exports"):
                build._exports(dump(wrong))

    def test_differences_include_changed_missing_and_extra(self):
        left = {"Game.dll": "a", "Game.deps.json": "b", "NovaFixture.exe": "c", "Game.cs": "d"}
        right = {"Game.dll": "e", "Game.deps.json": "b", "NovaFixture.exe": "f", "pack.only": "g"}
        self.assertEqual(build._differences(left, right), {"Game.dll", "NovaFixture.exe", "Game.cs", "pack.only"})

    def test_deployment_excludes_assets_and_build_inputs(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        stage, dotnet = root / "stage", root / "tools/dotnet.exe"
        framework = "shared/Microsoft.NETCore.App/10.0.16/"
        names = ["LICENSE.txt", "ThirdPartyNotices.txt", "host/fxr/10.0.16/hostfxr.dll"]
        names += [framework + p for p in ("hostpolicy.dll", "coreclr.dll", "System.Private.CoreLib.dll", "clrjit.dll")]
        for name in names:
            for base in (dotnet.parent, stage / "dotnet"):
                path = base / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(name.encode())
        for name in (build.ENTRY, *build.win._MANAGED_FILES):
            (stage / name).write_bytes(name.encode())
        expected = build._files(stage, dotnet)
        for extra in ("pack.only", "PackReader.cs", "startup.pack", "Assets/card.json", "dotnet/sdk/build.dll"):
            path = stage / extra
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"extra")
            with self.subTest(extra=extra), self.assertRaisesRegex(ValueError, "unexpected deployment"):
                build._files(stage, dotnet)
            path.unlink()
        self.assertEqual(build._files(stage, dotnet), expected)
        (stage / "dotnet" / framework / "coreclr.dll").write_bytes(b"different runtime")
        with self.assertRaisesRegex(ValueError, "unexpected deployment"):
            build._files(stage, dotnet)


if __name__ == "__main__":
    unittest.main()
