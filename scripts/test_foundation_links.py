"""BUILD-03 synthetic controls for host and device import checks."""

import hashlib
import importlib.util
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch


_spec = importlib.util.spec_from_file_location(
    "foundation_links", Path(__file__).resolve().parents[1] / "cmake/check_foundation_links.py")
links = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(links)


def device_binary(paths, platform=2):
    commands = struct.pack("<6I", 0x32, 24, platform, 0, 0, 0)
    for command, path in paths:
        name = path.encode("ascii") + b"\0"
        name += b"\0" * (-len(name) % 8)
        commands += struct.pack("<6I", command, 24 + len(name), 24, 0, 0, 0) + name
    return struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 2, 1 + len(paths),
                       len(commands), 0, 0) + commands


class FoundationLinkTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        directory = Path(temporary.name)
        self.args = SimpleNamespace(platform="ios", map_path=directory / "test.map",
                                    binary=directory / "test")
        self.args.map_path.write_text("__ZN4nova20FoundationVersionTagEv\n", encoding="ascii")
        self.system = [(0xC, "/usr/lib/libSystem.B.dylib")]
        self.args.binary.write_bytes(device_binary(self.system))

    def check(self):
        errors = []
        links.check_link_and_binary(self.args, errors, [])
        return errors

    def test_device_weak_import(self):
        self.assertEqual(self.check(), [])
        self.args.binary.write_bytes(device_binary(
            self.system + [(0x80000018, "/System/Library/Frameworks/Metal.framework/Metal")]))
        self.assertIn("Metal.framework", self.check()[0])

    def test_license_blob_requires_exact_or_complete_checkout_conversion(self):
        sample = b"one\ntwo\n"
        digest = hashlib.sha256(sample).hexdigest()
        self.assertTrue(links.license_matches_checkout(sample, digest))
        self.assertTrue(links.license_matches_checkout(b"one\r\ntwo\r\n", digest))
        self.assertFalse(links.license_matches_checkout(b"one\r\ntwo\n", digest))
        self.assertFalse(links.license_matches_checkout(b"one\r\nthree\r\n", digest))

    def test_invalid_ios_evidence(self):
        for invalid in [device_binary(self.system, 7), device_binary(self.system)[:-1],
                        device_binary([]), b""]:
            with self.subTest(binary=invalid):
                self.args.binary.write_bytes(invalid)
                self.assertTrue(self.check())

    def test_forbidden_link_members(self):
        for name in ["D3D12.lib:Device.obj", "UIKit.framework/UIKit", "libGLESv3.so",
                     "libRmlUi.a(abc.o)", "engine/kernel/core.cpp.o", "engine\\platform\\x.obj"]:
            with self.subTest(name=name):
                self.args.map_path.write_text("_ZN4nova20FoundationVersionTagEv\n" + name, encoding="ascii")
                self.assertTrue(self.check())
        self.args.map_path.write_text("LOAD libRmlUi.a\nnova::FoundationVersionTag()\n", encoding="ascii")
        self.assertEqual(self.check(), [])
        self.args.map_path.write_text("LOAD _ZN4nova20FoundationVersionTagEv\n", encoding="ascii")
        self.assertTrue(self.check())

    def test_windows_delay_loaded_and_wrong_target(self):
        self.args.platform = "windows"
        self.assertTrue(self.check())
        self.args.binary.write_bytes(b"MZ" + bytes(58) + struct.pack("<I", 64) + b"PE\0\0\x64\x86")
        response = subprocess.CompletedProcess([], 0, "  KERNEL32.dll\n  VCRUNTIME140.dll\n", "")
        with patch.object(links, "run_compiler", return_value=response):
            symbol = " ?FoundationVersionTag@nova@@YAPEBDXZ nova_foundation:core.obj\n"
            self.args.map_path.write_text("??_C@_0CC@FoundationVersionTag?$CI?$CJ", encoding="ascii")
            self.assertTrue(self.check())
            self.args.map_path.write_text(symbol + "  RmlUi:Core.obj\n", encoding="ascii")
            self.assertIn("forbidden archive", self.check()[0])
            self.args.map_path.write_text(symbol, encoding="ascii")
            self.assertEqual(self.check(), [])
            response.stdout += "Delay load\n    dxgi.dll\n"
            self.assertIn("dxgi.dll", self.check()[0])
            response.stdout = ""
            self.assertTrue(self.check())
            response.returncode = 1
            self.assertTrue(self.check())

    def test_android_architecture_and_dependencies(self):
        self.args.platform = "android"
        for entry, failed in [((["libc.so"], 0xB7, 2), False), (([], 0xB7, 2), True),
                              ((["libc.so"], 0x3E, 2), True), ((["libvulkan.so"], 0xB7, 2), True)]:
            with self.subTest(entry=entry), patch.object(links, "parse_elf_needed", return_value=entry):
                self.assertEqual(bool(self.check()), failed)

    def test_wasm_unexpected_import(self):
        self.args.platform = "wasm"
        with patch.object(links, "parse_wasm_imports", return_value=[("env", "webgl_init", 0)]):
            self.assertIn("webgl", self.check()[0])
