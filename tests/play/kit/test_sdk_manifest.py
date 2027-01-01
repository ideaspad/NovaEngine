"""PLKIT-01 installation inventory, failure diagnostics and recovery."""
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
MODULE = "tools/cli/install/sdk_manifest.py"
SPEC = importlib.util.spec_from_file_location("sdk_manifest", ROOT / MODULE)
sdk_manifest = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(sdk_manifest)
BUILD = "b" * 64
LANGUAGE = "sdk/language/share/NovaLanguage"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not isinstance(value, str):
        value = json.dumps(value, sort_keys=True, separators=(",", ":"))
    path.write_bytes(value.encode())
    return digest(path)


def inventory(root):
    return {path.relative_to(root).as_posix(): digest(path) for path in root.rglob("*") if path.is_file()}


def export(kit, **overrides):
    files = inventory(kit)
    files.pop("kit.json", None)
    source = inventory(kit / "sdk")
    sdk = sha256(json.dumps(source, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    record = dict(schema="nova.platform.kit.v1", target="windows", sdkSha256=sdk, languageBuildId=BUILD, files=files)
    record.update(overrides)
    return write(kit / "kit.json", record)


def fixture(root):
    # Only the metadata is real in this fixture. A tool in the tree must
    # never be executed to determine the contents of the installation.
    for name in ("nova.py", "README.md", "tools/project_builder/nova_game.py",
                 "engine/bridges/registration/generate.py", "tools/cli/export/player.py"):
        write(root / name, "raise RuntimeError")
    (root / MODULE).parent.mkdir(parents=True)
    shutil.copyfile(ROOT / MODULE, root / MODULE)
    kit = root / "kit"
    for folder, names in {
            ".": "nova_platform.py",
            "nova_builder": "platform.py cmake_work.py __init__.py platform_windows.py",
            "src/windows": "main.cpp window.cpp window.hpp",
            "src/shared": "application.cpp application.hpp frame.cpp content.cpp internal.hpp project.hpp world_objects.hpp",
            "src/coreclr": "coreclr_launcher.cpp coreclr_launcher.hpp",
            LANGUAGE: "Nova.Game.cpp Nova.Game.cs Nova.UI.cs Nova.Vfx.cs Nova.Spatial.cs Nova.Language.cs Nova.Language.g.cs generate.py",
            "sdk/modules/share/NovaModules": "generate.py"}.items():
        for name in names.split():
            write(kit / folder / name, name)
    write(kit / "src/windows/Game.csproj", "<TargetFramework>net10.0</TargetFramework>")
    write(kit / "src/windows/CMakeLists.txt", "cmake_minimum_required(VERSION 3.24)")
    abi = dict(abiVersion=1, runtimeVersion=2, callConvention="cdecl", functions={"Api": {"batch": []}},
               records={}, statusCodes={})
    abi_pin = write(kit / LANGUAGE / "abi.json", abi)
    write(kit / LANGUAGE / "manifest.json", dict(schema=1, platform="windows", buildId=BUILD, abiDigest=abi_pin, **abi))
    for folder, package, headers in (
            ("runtime", "Runtime", "frame runtime"), ("world", "World", "world world_draw world_prefab world_resources"),
            ("modules", "Modules", "modules services"), ("language", "Language", "language_host"),
            ("coreclr", "CoreClr", "coreclr"), ("graphics/dev", "Graphics", "graphics"),
            ("graphics/ship", "Graphics", "graphics"), ("resources", "Resources", "resources resources_change world_resources_bridge"),
            ("resources/ship", "Resources", "resources resources_change world_resources_bridge")):
        base = kit / "sdk" / folder
        cmake = base / "lib/cmake" / ("Nova" + package)
        for name in headers.split():
            write(base / "include/nova" / (name + ".hpp"), name)
        version = "2.0.0" if package == "World" else "1.0.0"
        write(cmake / f"Nova{package}ConfigVersion.cmake", f'set(PACKAGE_VERSION "{version}")')
        config = package
        profile = "ON" if folder.endswith("/ship") else "OFF"
        if package == "Graphics":
            config = (f"set(NovaGraphics_SHIPPING {profile})\n" 'set(NovaGraphics_BACKEND "d3d12")\n'
                      "set(NovaGraphics_TESTS OFF)\nset(NovaGraphics_TRACE OFF)")
        if package == "Language":
            write(base / "include/nova/language.h", "language")
            config = f'set(NovaLanguage_HAS_HALO OFF)\nset(NovaLanguage_BUILD_ID "{BUILD}")'
        if package == "CoreClr":
            archive = digest(kit / "sdk/language/lib/nova_language.lib")
            config = f'if(NOT NovaLanguage_BUILD_ID STREQUAL "{BUILD}" OR\nNOT _clr_language_hash STREQUAL "{archive}" OR'
        write(cmake / f"Nova{package}Config.cmake", config)
        targets = {"Modules": ["Services"], "Resources": ["Resources", "WorldResources"]}.get(package, [package])
        if package == "Modules":
            write(cmake / "NovaModulesTargets.cmake", package)
        for target in targets:
            stem = "world_resources" if target == "WorldResources" else target.lower()
            lib = write(base / "lib" / f"nova_{stem}.lib", folder + target)
            write(cmake / f"Nova{target}Targets.cmake", f'NOVA_RESOURCES_SHIPPING_STRIP "{profile}"')
            write(cmake / f"Nova{target}Targets-release.cmake", target)
            if package in ("Language", "CoreClr"):
                write(cmake / "archive.sha256", lib)
    return export(kit)


class SdkManifest(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temp directory")
        self.root = self.work / "原始 安装"
        self.kit = self.root / "kit"
        self.manifest = self.root / "sdk.json"
        self.pin = fixture(self.root)

    def reject(self, reason, pin=None):
        with self.assertRaisesRegex(ValueError, reason):
            sdk_manifest.create(self.root, self.pin if pin is None else pin)
        self.assertFalse(self.manifest.exists())

    def test_seal_relocate_and_run_the_installed_verifier_in_isolation(self):
        before = inventory(self.root)
        pin = sdk_manifest.create(self.root, self.pin)
        self.assertEqual(digest(self.manifest), pin)
        actual = json.loads(self.manifest.read_bytes())
        self.assertEqual(actual["schema"], "nova.windows.sdk.v1")
        self.assertEqual(actual["target"], "windows")
        self.assertEqual(actual["files"], before)
        self.assertEqual(actual["kitPin"], self.pin)
        self.assertEqual(actual["sdkPin"], json.loads((self.kit / "kit.json").read_bytes())["sdkSha256"])
        self.assertEqual(actual["languageBuildId"], BUILD)
        self.assertEqual(actual["versions"]["packages"]["NovaWorld"], "2.0.0")
        self.assertEqual(actual["components"]["backend"], "d3d12")
        with self.assertRaisesRegex(ValueError, "already exists"):
            sdk_manifest.create(self.root, self.pin)
        moved = self.root.rename(self.work / "搬迁 新前缀")
        self.assertEqual(sdk_manifest.verify(moved), dict(actual, installPin=pin))
        script = ("from pathlib import Path; import sys; sys.path.insert(0, 'tools/cli/install'); "
                  "import sdk_manifest; print(sdk_manifest.verify(Path('.'), sys.argv[1])['installPin'])")
        result = subprocess.run([sys.executable, "-I", "-S", "-B", "-X", "utf8", "-c", script, pin],
                                cwd=moved, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.decode().strip(), pin)
        self.assertEqual(inventory(moved), {**before, "sdk.json": pin})

    def test_wrong_pin_and_missing_root_do_not_write(self):
        with self.assertRaisesRegex(ValueError, "absent"):
            sdk_manifest.create(self.work / "absent", self.pin)
        for pin in ("uppercase", 42, "0" * 64):
            self.reject("kit.json.*SHA-256", pin)
        (self.root / "nova.py").unlink()
        self.reject("nova.py")

    def test_missing_changed_extra_recovery(self):
        pin = sdk_manifest.create(self.root, self.pin)
        with self.assertRaisesRegex(ValueError, "sdk.json.*pin mismatch"):
            sdk_manifest.verify(self.root, "0" * 64)
        for name in ("README.md", "tools/cli/export/player.py", "kit/sdk/runtime/lib/nova_runtime.lib",
                     "kit/src/windows/Game.csproj", "engine/bridges/registration/generate.py"):
            with self.subTest(name=name):
                path = self.root / name
                data = path.read_bytes()
                path.unlink()
                with self.assertRaisesRegex(ValueError, name):
                    sdk_manifest.verify(self.root, pin)
                path.write_bytes(data + b"changed")
                with self.assertRaisesRegex(ValueError, name):
                    sdk_manifest.verify(self.root, pin)
                path.write_bytes(data)
        extra = self.root / "other.py"
        write(extra, "unexpected")
        with self.assertRaisesRegex(ValueError, "unexpected.*other.py"):
            sdk_manifest.verify(self.root, pin)
        extra.unlink()
        self.assertEqual(sdk_manifest.verify(self.root, pin)["installPin"], pin)

    def test_resealed_outer_manifest_cannot_override_kit(self):
        sdk_manifest.create(self.root, self.pin)
        data = json.loads(self.manifest.read_bytes())
        for field in ("versions", "components", "schema", "target", "sdkPin", "languageBuildId"):
            pin = write(self.manifest, {**data, field: "incorrect"})
            with self.assertRaisesRegex(ValueError, field):
                sdk_manifest.verify(self.root, pin)
        name = "kit/src/windows/main.cpp"
        data["files"][name] = write(self.root / name, "changed host")
        pin = write(self.manifest, data)
        with self.assertRaisesRegex(ValueError, "kit.json.*main.cpp"):
            sdk_manifest.verify(self.root, pin)

    def test_invalid_keys_and_duplicate_json(self):
        path = self.kit / "kit.json"
        data = json.loads(path.read_bytes())
        for key in ("../README.md", "/etc/file", "C:/file", "src\\windows\\main.cpp", "src/WINDOWS/main.cpp"):
            invalid = {**data, "files": {**data["files"], key: "0" * 64}}
            self.reject("missing or invalid file", write(path, invalid))
        self.reject("duplicate key", write(path, '{"files":{},"files":{}}'))
        self.reject("invalid JSON", write(path, "not a manifest"))
        self.reject("expected a JSON object", write(path, []))

    def test_required_components_survive_manifest_rewriting(self):
        for name in ("src/shared/frame.cpp", "nova_builder/platform_windows.py", "sdk/modules/share/NovaModules/generate.py",
                     "sdk/graphics/dev/lib/nova_graphics.lib", "sdk/resources/ship/lib/nova_resources.lib",
                     "sdk/language/share/NovaLanguage/Nova.UI.cs", "sdk/world/include/nova/world.hpp"):
            with self.subTest(name=name):
                path = self.kit / name
                data = path.read_bytes()
                path.unlink()
                self.reject(path.name, export(self.kit))
                path.write_bytes(data)
        self.assertEqual(export(self.kit), self.pin)
        self.assertTrue(sdk_manifest.create(self.root, self.pin))

    def test_platform_and_language_checks(self):
        for field, value, error in (("target", "web", "windows"), ("sdkSha256", "0" * 64, "sdkSha256"),
                                    ("languageBuildId", "1" * 64, "wrong buildId")):
            self.reject(error, export(self.kit, **{field: value}))
        path = self.kit / LANGUAGE / "manifest.json"
        data = json.loads(path.read_bytes())
        for field, value, error in (("abiVersion", True, "abiVersion"), ("platform", "web", "platform"),
                                    ("haloVersion", 1, "Halo"), ("functions", {"Api": {"haloOpen": []}}, "Halo")):
            write(path, {**data, field: value})
            self.reject(error, export(self.kit))

    def test_wrong_profile_and_tool_mixing(self):
        sdk = self.kit / "sdk"
        path = sdk / "graphics/ship/lib/cmake/NovaGraphics/NovaGraphicsConfig.cmake"
        config = path.read_bytes()
        path.write_bytes(config.replace(b"SHIPPING ON", b"SHIPPING OFF"))
        self.reject("NovaGraphics_SHIPPING", export(self.kit))
        path.write_bytes(config)
        tool = self.root / "tools/project_builder/nova_builder/platform.py"
        write(tool, "older version")
        self.reject("differs from kit", export(self.kit))
        shutil.copyfile(self.kit / "nova_builder/platform.py", tool)
        shutil.copyfile(sdk / "resources/lib/nova_resources.lib", sdk / "resources/ship/lib/nova_resources.lib")
        self.reject("shipping archive matches development", export(self.kit))

    def test_native_prefix_is_complete_and_matches_the_shared_runtime(self):
        native = self.root / "native-sdk"
        shutil.copytree(self.kit / "sdk/runtime", native / "runtime")
        self.reject("missing native component")
        for package in ("Direct", "Resources"):
            folder = native / package.lower()
            write(folder / "include/nova" / (package.lower() + ".hpp"), package)
            write(folder / "lib" / ("nova_" + package.lower() + ".lib"), package)
            config = folder / "lib/cmake" / ("Nova" + package)
            for suffix in ("Config", "ConfigVersion", "Targets", "Targets-release"):
                write(config / f"Nova{package}{suffix}.cmake",
                      'set(PACKAGE_VERSION "1.0.0")\nNOVA_RESOURCES_SHIPPING_STRIP "ON"')
        write(native / "resources/include/nova/resources_change.hpp", "changes")
        wrong = native / "runtime/lib/nova_runtime.lib"
        write(wrong, "older")
        self.reject("wrong Runtime SDK")
        shutil.copyfile(self.kit / "sdk/runtime/lib/nova_runtime.lib", wrong)
        stray = native / "coreclr.dll"
        write(stray, "managed")
        self.reject("unexpected native component")
        stray.unlink()
        pin = sdk_manifest.create(self.root, self.pin)
        result = sdk_manifest.verify(self.root, pin)
        self.assertIn("native-sdk/direct", result["components"]["native"])
        self.assertEqual(result["versions"]["packages"]["NovaDirect"], "1.0.0")

    def test_linked_outside_is_rejected_even_with_identical_bytes(self):
        extra = self.work / "outside"
        write(extra, "same")
        linked = self.root / "extra"
        linked.hardlink_to(extra)
        self.reject("hard-linked")
        linked.unlink()
        try:
            linked.symlink_to(self.work, target_is_directory=True)
        except OSError as error:
            self.skipTest(f"symlink unavailable: {error}")
        self.reject("linked entry")

    def test_development_inputs_and_halo_are_never_sealed(self):
        for name in ("tests", "games", "samples", "tools/__pycache__", "kit/sdk/ship/lib/nova_halo.lib"):
            path = self.root / name
            write(path, "invalid")
            self.reject("unexpected development input|Halo")
            path.unlink()


if __name__ == "__main__":
    unittest.main()
