"""PLKIT-03. Portable checks for the installed native template and its negative controls."""
import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TEMPLATE = ROOT / "sdk/packaging/native"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


runner = load("native_runner", HERE / "run.py")
inventory = load("native_inputs", ROOT / "sdk/packaging/component_files.py")


class EmbeddedContent(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT))
        self.sdk = self.work / "原生 安装"
        for name in inventory.source_files(ROOT):
            path = self.sdk / name
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, path)
        (self.sdk / "native").mkdir()
        for name in ("main.cpp", "content_source.hpp"):
            shutil.copyfile(TEMPLATE / name, self.sdk / "native" / name)
        self.tool = self.work / "prepare.py"
        shutil.copyfile(TEMPLATE / self.tool.name, self.tool)

    def cook(self, target, *, missing=None):
        result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", self.tool,
                                 "--sdk", self.sdk, "--out", target], cwd=self.work,
                                capture_output=True, encoding="utf-8", timeout=60)
        if missing:
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(missing, result.stderr)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        return target.read_text("ascii")

    def test_relocatable_content_and_no_overwrite(self):
        before = runner.inventory(self.sdk)
        header = self.work / "content.hpp"
        first = self.cook(header)
        self.cook(header, missing="FileExistsError")
        self.assertEqual(header.read_text("ascii"), first)
        self.sdk = self.sdk.rename(self.work / "备用 地址")
        self.assertEqual(self.cook(self.work / "other.hpp"), first)
        self.assertEqual(before, runner.inventory(self.sdk))
        match = re.search(r"kDelivery\[\] = \{(.+?)\};", first, re.S)
        self.assertIsNotNone(match)
        data = bytes(int(pair, 16) for pair in re.findall(r"0x([a-f0-9]{2})", match[1]))
        delivery = json.loads(data)
        self.assertEqual((delivery["target"], delivery["profile"], delivery["abi"]), ("windows", "shipping", 3))
        self.assertNotIn("std::", first)

    def test_missing_producer_cannot_use_checkout_and_repair_recovers(self):
        producer = self.sdk / "tools/binding_generator/library_metadata.py"
        target = self.work / "content.hpp"
        held = producer.rename(self.work / "held")
        self.cook(target, missing=producer.name)
        self.assertFalse(target.exists())
        held.rename(producer)
        self.assertIn("kStartup[]", self.cook(target))


class NativeEvidence(unittest.TestCase):
    def setUp(self):
        self.sdk = Path("C:/SDK with spaces")
        self.command = "link.exe " + " ".join(f'"{self.sdk.as_posix()}/native-sdk/{c}/lib/nova_{c}.lib"'
                                               for c in ("direct", "resources", "runtime"))
        self.mapped = ("?Draw@direct@nova@@ nova_direct:direct.cpp.obj\n"
                       "?ResourceService@resources@nova@@ nova_resources:resources.cpp.obj\n"
                       "?CreateRuntime@nova@@ nova_runtime:runtime.cpp.obj\n"
                       "__imp_D3D12CreateDevice d3d12:d3d12.dll\n__imp_CreateDXGIFactory2 dxgi:dxgi.dll\n")
        self.imports = "  D3D12.dll\n  dxgi.dll\n  MSVCP140.dll\n"

    def test_three_independent_channels_and_same_install(self):
        self.assertEqual(runner.check_link(self.command, self.mapped, self.imports, self.sdk), [])
        for command, mapped, imports in (
            (self.command + " nova_language.lib", self.mapped, self.imports),
            (self.command, self.mapped + "?Load@coreclr@nova@@ renamed:api.obj\n", self.imports),
            (self.command, self.mapped + "?OpenWorld@world@nova@@ renamed:api.obj\n", self.imports),
            (self.command, self.mapped, self.imports + "  hostfxr.dll\n"),
            (self.command.replace("SDK with spaces", "other SDK"), self.mapped, self.imports),
            (self.command, self.mapped.replace("Draw@direct@nova", "fake"), self.imports),
            (self.command, self.mapped, "  dxgi.dll\n"),
        ):
            with self.subTest(command=command, mapped=mapped, imports=imports), self.assertRaises(ValueError):
                runner.check_link(command, mapped, imports, self.sdk)

    def test_negative_control_requires_actual_selected_symbols(self):
        command = self.command + " nova_coreclr.lib nova_world.lib"
        with self.assertRaisesRegex(ValueError, "no real coreclr"):
            runner.check_link(command, self.mapped, self.imports, self.sdk, forced=True)
        mapped = self.mapped + "?Load@coreclr@nova@@ nova_coreclr:coreclr.cpp.obj\n"
        with self.assertRaisesRegex(ValueError, "no real world"):
            runner.check_link(command, mapped, self.imports, self.sdk, forced=True)
        mapped += "?OpenWorld@world@nova@@ nova_world:world.cpp.obj\n"
        self.assertTrue(runner.check_link(command, mapped, self.imports, self.sdk, forced=True))

    def test_capture_rejects_truncation_and_blank_frames(self):
        with self.assertRaisesRegex(ValueError, "size"):
            runner.verify_pixels(bytes(64 * 48 * 4 - 1))
        with self.assertRaisesRegex(ValueError, "x=12, y=9, channel=0"):
            runner.verify_pixels(b"\0\0\0\xff" * (64 * 48))


if __name__ == "__main__":
    unittest.main()
