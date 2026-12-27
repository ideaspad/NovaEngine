"""TEST-010-09. Consume an installed Nova SDK ZIP without importing any repository tool.

Set NOVA_LIBRARY_SDK to the untouched archive. These tests export content only.
The native and Web host runners compile and execute the separate host project.
"""
from contextlib import contextmanager
from hashlib import sha256
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile


V05 = "templates/library/v05/"
METADATA = "tools/share/NovaMetadata/library_metadata.py"
MODULES = "tools/share/NovaModules/generate.py"
NOTICES = "licenses/THIRD_PARTY_NOTICES.md"
LICENSE = "licenses/LICENSE-Godot.txt"
NATIVE = "runtime/windows/lib/nova_runtime.lib"
WEB = "runtime/web/lib/libnova_runtime.a"
CONFIG = "runtime/web/lib/cmake/NovaRuntime/NovaRuntimeConfig.cmake"
BLADE, MAIN, PREVIEW = "c300000000000012", "c300000000000021", "c300000000000022"


def files(root):
    return {p.relative_to(root).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file()}


def read(path):
    return json.loads(path.read_bytes())


def canonical(data):
    return json.dumps(data, sort_keys=True, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


@contextmanager
def replace(path, data=None):
    original = path.read_bytes()
    try:
        if data is None:
            path.unlink()
        else:
            path.write_bytes(data)
        yield
    finally:
        path.write_bytes(original)


class InstalledDistribution(unittest.TestCase):
    def setUp(self):
        archive = os.getenv("NOVA_LIBRARY_SDK")
        if not archive:
            self.skipTest("NOVA_LIBRARY_SDK must point to a built SDK ZIP")
        tmp = tempfile.TemporaryDirectory(prefix="nova sdk ")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.sdk = self.work / "初始 SDK"
        self.cwd = self.work / "empty"
        self.cwd.mkdir()
        self.project = self.work / "游戏 工程"
        self.out = self.work / "published"
        self.cache = self.work / "imports"
        # Use an absolute interpreter. No PATH tools, site packages, Nova variables
        # or user Python paths are supplied to the installed CLI.
        self.env = {k: os.environ[k] for k in ("SystemRoot", "WINDIR") if k in os.environ}
        self.env.update(PATH="", TMP=str(self.work), TEMP=str(self.work), TMPDIR=str(self.work))
        copied = self.work / "sdk.zip"
        shutil.copyfile(archive, copied)
        with ZipFile(copied) as package:
            names = package.namelist()
            self.assertEqual(len(names), len({name.casefold() for name in names}))
            for name in names:
                path = PurePosixPath(name)
                self.assertEqual(name, path.as_posix())
                self.assertFalse(path.is_absolute() or ".." in path.parts or "\\" in name or ":" in name)
            package.extractall(self.sdk)
        copied.unlink()
        self.manifest = read(self.sdk / "distribution.json")
        self.original = files(self.sdk)
        self.assertEqual(self.manifest["files"], {k: v for k, v in self.original.items()
                                                 if k != "distribution.json"})

    def tearDown(self):
        self.assertEqual(files(self.sdk), self.original)
        self.assertEqual(list(self.cwd.iterdir()), [])

    def cli(self, command, *arguments, error=None, stage=None):
        process = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8",
                                  str(self.sdk / "nova.py"), command, *map(str, arguments)],
                                 cwd=self.cwd, env=self.env, capture_output=True,
                                 encoding="utf-8", timeout=120)
        self.assertEqual(process.returncode, 2 if error else 0, process.stdout + process.stderr)
        response = json.loads(process.stdout)
        self.assertIs(response["ok"], error is None, response)
        self.assertTrue(response["requestId"])
        self.assertEqual(response["stage"], stage or command, response)
        if error:
            self.assertEqual(response["error"]["code"], error, response)
            return response["error"]
        result = response["result"]
        if "target" in result:
            self.assertEqual(response["target"], result["target"])
        return result

    def init(self, variant="content"):
        destination = self.project if variant == "content" else self.work / "host"
        result = self.cli("init", destination, "--variant", variant)
        self.assertEqual(result["variant"], variant)
        self.assertEqual(result["files"], files(destination))
        return destination

    def build(self, target="windows", profile="development", *args, **kwargs):
        return self.cli("build", self.project, "--target", target, "--profile", profile,
                        "--out", self.out, "--cache", self.cache, *args, **kwargs)

    def test_installed_templates_and_module_boundary(self):
        sdk = self.cli("check-sdk")
        self.assertEqual(sdk, self.manifest)
        self.assertEqual(sdk["schema"], "nova.library.sdk.v1")
        self.assertEqual(sdk["targets"], ["windows", "web"])
        for key in ("all", "link", "windows", "web"):
            self.assertTrue(sdk["dependencies"][key])
        for header in ("frame.hpp", "runtime.hpp"):
            self.assertEqual(sdk["files"]["runtime/windows/include/nova/" + header],
                             sdk["files"]["runtime/web/include/nova/" + header])
        self.assertNotEqual(sdk["files"][NATIVE], sdk["files"][WEB])
        content = self.init()
        self.cli("init", content, "--variant", "host", error="output_exists")
        host = self.init("host")
        template = {k.removeprefix(V05): v for k, v in sdk["files"].items() if k.startswith(V05)}
        self.assertEqual(files(content), template)
        full = read(content / "nova.project.json")
        self.assertEqual(full["modules"], ["RuntimeCore", "Resources", "Scene", "Renderer2D"])
        self.assertEqual(full["host"], "default")
        minimal = dict(full, host="custom", modules=["RuntimeCore"], assetRoots=[], identityFiles=[])
        del minimal["groups"]
        self.assertEqual(read(host / "nova.project.json"), minimal)
        host_files = files(host)
        self.assertEqual(host_files, {**template, "nova.project.json": host_files["nova.project.json"]})
        for target in sdk["targets"]:
            app, work = self.work / "app", self.work / "link"
            failure = self.cli("link", content, "--target", target, "--out", app, "--work", work,
                               error="unavailable_modules")
            self.assertCountEqual(failure["modules"], full["modules"][1:])
            self.assertFalse(app.exists())
            self.assertFalse(work.exists())
            self.assertIs(self.build(target)["linked"], False)
        self.assertEqual(files(content), template)
        self.assertEqual(files(host), host_files)

    def export_all(self, staging):
        self.project = staging / "游戏 工程"
        self.out, self.cache = staging / "baseline", staging / "imports"
        self.init()
        first = self.build()
        before = files(self.out / first["directory"])
        self.sdk = self.sdk.rename(self.work / "移动 SDK")
        self.project = self.project.rename(staging / "新项目 path")
        self.assertEqual(self.cli("check-sdk"), self.manifest)
        deliveries = []
        for target in ("windows", "web"):
            for profile in ("development", "shipping"):
                with self.subTest(target=target, profile=profile):
                    build = staging / target / profile
                    self.out, self.cache = build / "out", build / "cache"
                    receipt = self.build(target, profile)
                    self.assertEqual(receipt, read(self.out / "current.json"))
                    self.assertEqual((receipt["target"], receipt["profile"]), (target, profile))
                    self.assertEqual(receipt["imports"]["hits"], [])
                    self.assertIs(receipt["linked"], False)
                    directory = self.out / receipt["directory"]
                    catalog = self.cli("inspect", self.out)
                    self.assertEqual(catalog, read(directory / "catalog.json"))
                    self.assertEqual(catalog["graph"]["startup"], [BLADE, MAIN])
                    self.assertEqual(catalog["graph"]["onDemand"], [PREVIEW])
                    paths = files(directory)
                    self.assertEqual(paths["delivery.json"], receipt["delivery"]["sha256"])
                    self.assertEqual(paths["catalog.json"], receipt["contentRevision"])
                    self.assertEqual("sources.json" in paths, profile == "development")
                    for group in ("startup", "onDemand"):
                        self.assertEqual(paths[group + ".pack"], catalog["packs"][group]["sha256"])
                    if (target, profile) == ("windows", "development"):
                        self.assertEqual(paths, before)
                    detached = directory.rename(self.work / f"独立 {target} {profile}")
                    deliveries.append((detached, receipt))
        return deliveries

    def test_relocate_and_verify_both_targets_and_profiles(self):
        # Remove the project, all selections and all caches before reading the deliveries.
        with tempfile.TemporaryDirectory(dir=self.work) as staging:
            deliveries = self.export_all(Path(staging))
        for directory, receipt in deliveries:
            delivery = self.cli("verify", directory, "--target", receipt["target"],
                                "--compatibility", receipt["compatibility"], "--sha256", receipt["delivery"]["sha256"])
            self.assertEqual(delivery, read(directory / "delivery.json"))
            for field in ("target", "profile", "linked", "abi", "buildId", "contentRevision", "compatibility"):
                self.assertEqual(delivery[field], receipt[field])
        for field in ("buildId", "compatibility", "contentRevision"):
            self.assertEqual(len({receipt[field] for _, receipt in deliveries}), 4)

    def test_missing_installed_files_preserve_last_delivery(self):
        self.init()
        receipt = self.build()
        baseline = files(self.out / receipt["directory"])
        for name in ("distribution.json", "tools/project_builder/nova_builder/library_distribution.py",
                     MODULES, METADATA, LICENSE, NOTICES, V05 + "art/blade.png",
                     "templates/library/host/CMakeLists.txt",
                     "runtime/windows/include/nova/frame.hpp", "runtime/web/include/nova/runtime.hpp",
                     CONFIG, NATIVE, WEB):
            with self.subTest(missing=name):
                published, cached = files(self.out), files(self.cache)
                with replace(self.sdk / name):
                    error = self.build(error="sdk_missing", stage="check-sdk")
                    self.assertEqual(error["path"], name)
                    self.assertEqual(files(self.out), published)
                    self.assertEqual(files(self.cache), cached)
                recovered = self.build()
                self.assertEqual(read(self.out / "current.json"), recovered)
                self.assertEqual(files(self.out / recovered["directory"]), baseline)
                self.assertEqual(recovered["imports"]["misses"], [])
                self.assertCountEqual(recovered["imports"]["hits"], [BLADE, MAIN, PREVIEW])

    def test_manifest_requirements_and_wrong_installed_bytes(self):
        self.init()
        manifest = self.sdk / "distribution.json"
        for field in ("dependencies", "license declaration"):
            with self.subTest(field=field):
                invalid = read(manifest)
                if field == "dependencies":
                    del invalid[field]
                else:
                    del invalid["files"][LICENSE]
                with replace(manifest, canonical(invalid)):
                    failure = self.build(error="sdk_invalid", stage="check-sdk")
                    self.assertEqual(failure["path"], manifest.name)
                    self.assertFalse(self.out.exists())
                self.assertEqual(self.cli("check-sdk"), self.manifest)
        for name, other in ((NATIVE, WEB), (MODULES, METADATA)):
            with self.subTest(replaced=name):
                with replace(self.sdk / name, (self.sdk / other).read_bytes()):
                    failure = self.build(error="sdk_hash_mismatch", stage="check-sdk")
                    self.assertEqual(failure["path"], name)
                    self.assertFalse(self.out.exists())
                self.assertEqual(self.cli("check-sdk"), self.manifest)
        # A fresh digest for the substituted archive must not conceal the wrong target.
        swapped = read(manifest)
        swapped["files"][NATIVE] = swapped["files"][WEB]
        with replace(self.sdk / NATIVE, (self.sdk / WEB).read_bytes()), replace(manifest, canonical(swapped)):
            failure = self.build(error="sdk_target_mismatch", stage="check-sdk")
            self.assertEqual(failure["path"], NATIVE)
            self.assertFalse(self.out.exists())
        self.assertIs(self.build()["linked"], False)

    def test_stale_generated_output_and_source_path_in_installed_config(self):
        self.init()
        stale = "tools/share/NovaMetadata/description.json"
        path = self.sdk / stale
        with path.open("xb") as stream:
            stream.write(b"{}")
        try:
            failure = self.build(error="sdk_unexpected", stage="check-sdk")
            self.assertEqual(failure["path"], stale)
            self.assertFalse(self.out.exists())
        finally:
            path.unlink()
        self.assertEqual(self.cli("check-sdk"), self.manifest)

        # Change the installed configuration and its declared digest together.
        # A build-machine path must fail validation before a consumer runs CMake.
        manifest = self.sdk / "distribution.json"
        config = self.sdk / CONFIG
        bad = config.read_bytes() + b'\ninclude("C:/old source/engine/runtime.cmake")\n'
        changed = read(manifest)
        changed["files"][CONFIG] = sha256(bad).hexdigest()
        with replace(config, bad), replace(manifest, canonical(changed)):
            failure = self.build(error="sdk_absolute_path", stage="check-sdk")
            self.assertEqual(failure["path"], CONFIG)
            self.assertFalse(self.out.exists())
        self.assertIs(self.build("web")["linked"], False)

    def test_external_generator_override_and_missing_entry(self):
        self.init()
        old = shutil.copytree(self.sdk / "tools/share", self.work / "external/share")
        self.build("web", "shipping", "--tools", old.parent, error="sdk_tools_override")
        self.assertFalse(self.out.exists())
        receipt = self.build("web", "shipping")
        published, cached = files(self.out), files(self.cache)
        entry = self.project / "src/game.cpp"
        with replace(entry):
            error = self.build("web", "shipping", error="missing_input")
            self.assertEqual((error["field"], error["path"]), ("application.entry", "src/game.cpp"))
            self.assertEqual(files(self.out), published)
            self.assertEqual(files(self.cache), cached)
        with entry.open("ab") as stream:
            stream.write(b"\n// User edit after restoring the project entry.\n")
        changed = self.build("web", "shipping")
        self.assertNotEqual(receipt["buildId"], changed["buildId"])
        self.assertEqual(receipt["contentRevision"], changed["contentRevision"])
        self.assertEqual(self.cli("inspect", self.out), read(self.out / changed["directory"] / "catalog.json"))

    def test_bad_delivery_pins_and_missing_or_truncated_packages(self):
        self.init()
        receipt = self.build("web", "shipping")
        directory = self.out / receipt["directory"]
        delivery = read(directory / "delivery.json")
        original = files(directory)
        for field, value in (("target", "windows"), ("compatibility", "0" * 64), ("sha256", "0" * 64)):
            with self.subTest(wrong=field):
                error = self.cli("verify", directory, "--" + field, value, error="delivery_mismatch")
                self.assertEqual(error["field"], field)
                self.assertEqual(files(directory), original)
                self.assertEqual(self.cli("verify", directory), delivery)
        with replace(directory / "onDemand.pack"):
            self.assertEqual(self.cli("verify", directory, "--startup-only"), delivery)
            error = self.cli("verify", directory, error="pack_missing")
            self.assertEqual(error["path"], "onDemand.pack")
        self.assertEqual(self.cli("verify", directory), delivery)
        startup = directory / "startup.pack"
        catalog = read(directory / "catalog.json")
        with replace(startup, startup.read_bytes()[:-1]):
            failure = self.cli("verify", directory, "--startup-only", error="pack_invalid")
            self.assertEqual((failure["path"], failure["field"], failure["offset"]),
                             (startup.name, MAIN, catalog["assets"][MAIN]["offset"]))
            self.assertEqual(self.cli("inspect", self.out, error="pack_invalid"), failure)
        self.assertEqual(files(directory), original)
        self.assertEqual(self.cli("verify", directory), delivery)
        self.assertEqual(self.cli("inspect", self.out), catalog)


if __name__ == "__main__":
    unittest.main()
