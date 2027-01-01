"""PLKIT-03. Exercise the installer without a compiler, a window or a graphics device."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
from sdk.packaging import install_direct as producer


def files(root):
    return {path.relative_to(root).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
            for path in root.rglob("*") if path.is_file()}


def component(root, name, *headers):
    """Stand in for the generated Windows CMake installation in orchestration tests."""
    package = "Nova" + name.capitalize()
    config = f"lib/cmake/{package}/{package}"
    for entry in (f"lib/nova_{name}.lib", *(f"include/nova/{h}.hpp" for h in headers),
                  *(config + part + ".cmake" for part in ("Config", "ConfigVersion", "Targets", "Targets-release"))):
        path = root / name / entry
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(entry.encode("ascii"))


class DirectInstaller(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.assertFalse(self.root.is_relative_to(ROOT))
        self.kit = self.root / "原始 工具包"
        self.out = self.root / "搬迁 安装" / "native-sdk"
        component(self.kit / "sdk", "runtime", "runtime", "frame")
        for name in ("coreclr", "world", "resources"):
            component(self.kit / "sdk", name, name)
        self.manifest = self.kit / "kit.json"
        self.metadata = dict(schema="nova.platform.kit.v1", target="windows", files=files(self.kit))
        self.manifest.write_text(json.dumps(self.metadata), encoding="utf-8")
        self.attempt = 0
        # These fixtures exercise membership, paths and byte identity. The native
        # link and import tests use the real Windows SDK and its binary validators.
        self.enterContext(patch.object(producer.distribution, "validate_runtime"))
        self.enterContext(patch.object(producer.distribution, "_archive"))
        self.command = self.enterContext(patch.object(producer.subprocess, "run", side_effect=self.cmake))

    def cmake(self, argv, *, cwd, **kwargs):
        if "--build" in argv:
            target = Path(argv[2]).name
            if target == "build-resources":
                component(cwd / "install", "resources", "resources", "resources_change")
            elif target == "build-direct":
                component(cwd / "install", "direct", "direct")
            else:
                self.fail(f"unexpected compilation of {target}")
        return subprocess.CompletedProcess(argv, 0)

    def install(self, *, jobs=2, out=None):
        self.attempt += 1
        self.work = self.root / f"work-{self.attempt}"
        return producer.install(kit=self.kit, out=out or self.out, work=self.work, jobs=jobs)

    def test_closed_install_and_explicit_cmake_inputs(self):
        before = files(self.kit)
        result = self.install()
        self.assertEqual(files(self.kit), before)
        self.kit.rename(self.root / "removed")
        installed = files(self.out)
        self.assertEqual(result["files"], len(installed))
        self.assertEqual(len(installed), 20)
        self.assertEqual({p.name for p in self.out.iterdir()}, {"runtime", "resources", "direct"})
        self.assertEqual(result["archives"], {k: v for k, v in installed.items() if k.endswith(".lib")})
        self.assertEqual({k: v for k, v in installed.items() if k.startswith("runtime/")},
                         {k[4:]: v for k, v in before.items() if k.startswith("sdk/runtime/")})
        resources, first, direct, second = [call.args[0] for call in self.command.call_args_list]
        stage = (self.command.call_args_list[0].kwargs["cwd"] / "install").as_posix()
        for cmd in (resources, direct):
            self.assertIn("-DNOVA_SHIPPING=ON", cmd)
            self.assertIn(f"-DNovaRuntime_DIR={stage}/runtime/lib/cmake/NovaRuntime", cmd)
            self.assertTrue(any(x.endswith("/windows_sdk.cmake") for x in cmd))
        self.assertIn("-DNOVA_RESOURCES_WORLD=OFF", resources)
        self.assertIn("-DNOVA_RESOURCES_SHIPPING_STRIP=ON", resources)
        self.assertIn(f"-DNovaResources_DIR={stage}/resources/lib/cmake/NovaResources", direct)
        for cmd in (first, second):
            self.assertEqual(cmd[-4:], ["--parallel", "2", "--target", "install"])

    def test_missing_or_mismatched_input_never_uses_another_sdk(self):
        header = self.kit / "sdk/runtime/include/nova/frame.hpp"
        data = header.read_bytes()
        header.unlink()
        with self.assertRaisesRegex(ValueError, "frame.hpp"):
            self.install()
        header.write_bytes(data + b"changed")
        with self.assertRaisesRegex(ValueError, "frame.hpp"):
            self.install()
        header.write_bytes(data)
        self.manifest.write_text(json.dumps(dict(self.metadata, target="web")), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Windows"):
            self.install()
        self.command.assert_not_called()
        self.assertFalse(self.out.exists())
        self.manifest.write_text(json.dumps(self.metadata), encoding="utf-8")
        self.assertEqual(self.install()["files"], 20)

    def test_incomplete_inventory_or_additional_target_cannot_enter_cmake(self):
        names = self.metadata["files"].copy()
        del names["sdk/runtime/lib/nova_runtime.lib"]
        self.manifest.write_text(json.dumps(dict(self.metadata, files=names)), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "nova_runtime.lib"):
            self.install()
        self.manifest.write_text(json.dumps(self.metadata), encoding="utf-8")
        extra = self.kit / "sdk/runtime/lib/cmake/NovaRuntime/NovaRuntimeTargets-stale.cmake"
        extra.write_text("include(old-sdk.cmake)", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "NovaRuntimeTargets-stale"):
            self.install()
        self.command.assert_not_called()
        self.assertFalse(self.out.exists())
        extra.unlink()
        self.assertEqual(self.install()["files"], 20)

    def test_reject_world_or_checkout_path_before_publish(self):
        for name, data, error in (
            ("resources/lib/nova_world_resources.lib", b"world", "nova_world_resources.lib"),
            ("direct/lib/nova_direct.lib", br"CMakeFiles\obj\E_\old\private.obj", "sdk_absolute_path"),
            ("direct/lib/cmake/NovaDirect/NovaDirectConfig.cmake", b"E:/old/src", "sdk_absolute_path"),
        ):
            with self.subTest(name=name):
                def corrupt(argv, *, cwd, **kwargs):
                    result = self.cmake(argv, cwd=cwd, **kwargs)
                    if "--build" in argv and Path(argv[2]).name == "build-direct":
                        (cwd / "install" / name).write_bytes(data)
                    return result

                self.command.side_effect = corrupt
                with self.assertRaisesRegex(ValueError, error):
                    self.install()
                self.assertFalse(self.out.exists())
        self.command.side_effect = self.cmake
        self.assertEqual(self.install()["files"], 20)

    def test_fresh_paths_and_recovery_after_builder_error(self):
        for jobs in (0, -1, True):
            with self.assertRaises(ValueError):
                self.install(jobs=jobs)
        with self.assertRaises(ValueError):
            self.install(out=self.kit / "modified")
        self.command.side_effect = None
        self.command.return_value = subprocess.CompletedProcess([], 1)
        with self.assertRaisesRegex(RuntimeError, "configure-resources.log"):
            self.install()
        self.assertFalse(self.out.exists())
        self.command.side_effect = self.cmake
        self.install()
        before = files(self.out)
        with self.assertRaises(FileExistsError):
            self.install()
        self.assertEqual(files(self.out), before)


if __name__ == "__main__":
    unittest.main()
