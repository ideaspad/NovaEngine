"""BUILD-03 synthetic controls for host and device import checks."""

import contextlib
import hashlib
import importlib.util
import io
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
_spec = importlib.util.spec_from_file_location(
    "foundation_links", ROOT / "cmake/check_foundation_links.py")
links = importlib.util.module_from_spec(_spec)
with patch.object(sys, "dont_write_bytecode", True):
    _spec.loader.exec_module(links)


def device_binary(paths, platform=2):
    commands = struct.pack("<6I", 0x32, 24, platform, 0, 0, 0)
    for command, path in paths:
        name = path.encode("ascii") + b"\0"
        name += b"\0" * (-len(name) % 8)
        commands += struct.pack("<6I", command, 24 + len(name), 24, 0, 0, 0) + name
    return struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 2, 1 + len(paths),
                       len(commands), 0, 0) + commands


def encode_uleb(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def encode_wasm_str(text: str) -> bytes:
    raw = text.encode("utf-8")
    return encode_uleb(len(raw)) + raw


def build_wasm_binary(imports):
    """Build a minimal valid WASM binary with an import section (id=2).

    Each item is (module, field, kind, payload_bytes).
    """
    body = bytearray(encode_uleb(len(imports)))
    for module, field, kind, payload in imports:
        body += encode_wasm_str(module)
        body += encode_wasm_str(field)
        body.append(kind)
        body += payload
    section = bytes([2]) + encode_uleb(len(body)) + bytes(body)
    return b"\x00asm\x01\x00\x00\x00" + section


def build_elf_binary(needed, *, elf_class=2, endian=1, machine=0xB7, bad_link=False):
    """Build a minimal ELF32/ELF64 binary with SHT_DYNAMIC and SHT_STRTAB."""
    strtab = bytearray(b"\x00")
    offsets = []
    for name in needed:
        offsets.append(len(strtab))
        strtab += name.encode("ascii") + b"\x00"
    is64 = elf_class == 2
    dyn = bytearray()
    fmt = "<qQ" if is64 else "<iI"
    for off in offsets:
        dyn += struct.pack(fmt, 1, off)
    dyn += struct.pack(fmt, 0, 0)

    ehdr_size = 64 if is64 else 52
    shentsize = 64 if is64 else 40
    strtab_off = ehdr_size
    dyn_off = strtab_off + len(strtab)
    shoff = dyn_off + len(dyn)

    ehdr = bytearray(ehdr_size)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = elf_class
    ehdr[5] = endian
    struct.pack_into("<H", ehdr, 18, machine)
    if is64:
        struct.pack_into("<Q", ehdr, 40, shoff)
        struct.pack_into("<HH", ehdr, 58, shentsize, 2)
    else:
        struct.pack_into("<I", ehdr, 32, shoff)
        struct.pack_into("<HH", ehdr, 46, shentsize, 2)

    sh_str = bytearray(shentsize)
    sh_dyn = bytearray(shentsize)
    dyn_link = 99 if bad_link else 0
    if is64:
        struct.pack_into("<I", sh_str, 4, 3)  # SHT_STRTAB
        struct.pack_into("<QQI", sh_str, 24, strtab_off, len(strtab), 0)
        struct.pack_into("<I", sh_dyn, 4, 6)  # SHT_DYNAMIC
        struct.pack_into("<QQI", sh_dyn, 24, dyn_off, len(dyn), dyn_link)
    else:
        struct.pack_into("<I", sh_str, 4, 3)
        struct.pack_into("<III", sh_str, 16, strtab_off, len(strtab), 0)
        struct.pack_into("<I", sh_dyn, 4, 6)
        struct.pack_into("<III", sh_dyn, 16, dyn_off, len(dyn), dyn_link)
    return bytes(ehdr) + bytes(strtab) + bytes(dyn) + bytes(sh_str) + bytes(sh_dyn)


class FoundationLinkTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name).resolve()
        self.args = SimpleNamespace(platform="ios", map_path=self.directory / "test.map",
                                    binary=self.directory / "test")
        self.args.map_path.write_text("__ZN4nova20FoundationVersionTagEv\n", encoding="ascii")
        self.system = [(0xC, "/usr/lib/libSystem.B.dylib")]
        self.args.binary.write_bytes(device_binary(self.system))

    def check(self):
        errors = []
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            links.check_link_and_binary(self.args, errors, [])
        self.last_stdout = buf.getvalue()
        return errors

    def test_device_weak_import(self):
        self.assertEqual(self.check(), [])
        for cmd in (0xC, 0x80000018, 0x8000001F, 0x20, 0x80000023):
            with self.subTest(cmd=hex(cmd)):
                self.args.binary.write_bytes(device_binary(
                    self.system + [(cmd, "/System/Library/Frameworks/Metal.framework/Metal")]))
                self.assertIn("Metal.framework", self.check()[0])
        self.args.binary.write_bytes(device_binary(
            self.system + [(0xC, "/usr/lib/libc++.1.dylib"), (0xC, "/usr/lib/libc++abi.dylib")]))
        self.assertEqual(self.check(), [])

    def test_license_blob_requires_exact_or_complete_checkout_conversion(self):
        sample = b"one\ntwo\n"
        digest = hashlib.sha256(sample).hexdigest()
        self.assertTrue(links.license_matches_checkout(sample, digest))
        self.assertTrue(links.license_matches_checkout(b"one\r\ntwo\r\n", digest))
        self.assertFalse(links.license_matches_checkout(b"one\r\ntwo\n", digest))
        self.assertFalse(links.license_matches_checkout(b"one\r\nthree\r\n", digest))

    def test_invalid_ios_evidence(self):
        bad_len_cmd = struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 2, 1, 12, 0, 0) + struct.pack("<3I", 0x32, 12, 2)
        bad_name_off = (
            struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 2, 2, 48, 0, 0)
            + struct.pack("<6I", 0x32, 24, 2, 0, 0, 0)
            + struct.pack("<6I", 0xC, 24, 16, 0, 0, 0)
        )
        empty_lib_name = (
            struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 2, 2, 56, 0, 0)
            + struct.pack("<6I", 0x32, 24, 2, 0, 0, 0)
            + struct.pack("<6I", 0xC, 32, 24, 0, 0, 0)
            + b"\0" * 8
        )
        for label, invalid in [
            ("simulator_platform", device_binary(self.system, 7)),
            ("truncated", device_binary(self.system)[:-1]),
            ("no_libraries", device_binary([])),
            ("empty", b""),
            ("unaligned_cmd_size", bad_len_cmd),
            ("invalid_name_offset", bad_name_off),
            ("empty_library_name", empty_lib_name),
        ]:
            with self.subTest(label=label):
                self.args.binary.write_bytes(invalid)
                self.assertTrue(self.check())

    def test_forbidden_link_members(self):
        for name in ["D3D12.lib:Device.obj", "UIKit.framework/UIKit", "libGLESv3.so",
                     "libRmlUi.a(abc.o)", "engine/kernel/core.cpp.o", "engine\\platform\\x.obj",
                     "engine/scene/world.o", "shells/web/host.o", "probes/m0/shell.o"]:
            with self.subTest(name=name):
                self.args.map_path.write_text("_ZN4nova20FoundationVersionTagEv\n" + name, encoding="ascii")
                self.assertTrue(self.check())
        self.args.map_path.write_text("LOAD libRmlUi.a\nnova::FoundationVersionTag()\n", encoding="ascii")
        self.assertEqual(self.check(), [])
        self.args.map_path.write_text("LOAD _ZN4nova20FoundationVersionTagEv\n", encoding="ascii")
        self.assertTrue(self.check())

    def test_missing_map_and_missing_binary_fail_closed(self):
        self.args.map_path = self.directory / "missing.map"
        self.assertTrue(any("link map not found" in err for err in self.check()))
        self.args.map_path = self.directory / "test.map"
        self.args.binary = None
        self.assertIn("--binary is required", self.check())
        self.args.binary = self.directory / "does_not_exist"
        self.assertTrue(any("binary not found" in err for err in self.check()))

    def test_windows_delay_loaded_and_wrong_target(self):
        self.args.platform = "windows"
        self.assertTrue(self.check())
        self.args.binary.write_bytes(b"MZ" + bytes(58) + struct.pack("<I", 64) + b"PE\0\0\x64\x86")
        response = subprocess.CompletedProcess(
            [], 0, "  KERNEL32.dll\n  VCRUNTIME140_1.dll\n  api-ms-win-crt-runtime-l1-1-0.dll\n", ""
        )
        with patch.object(links, "run_compiler", return_value=response):
            symbol = " ?FoundationVersionTag@nova@@YAPEBDXZ nova_foundation:core.obj\n"
            self.args.map_path.write_text("??_C@_0CC@FoundationVersionTag?$CI?$CJ", encoding="ascii")
            self.assertTrue(self.check())
            for archive in ("RmlUi:Core.obj", "nova_kernel:mem.obj", "nova_platform:win.obj", "nova_scene:ecs.obj"):
                with self.subTest(archive=archive):
                    self.args.map_path.write_text(symbol + f"  {archive}\n", encoding="ascii")
                    self.assertIn("forbidden archive", self.check()[0])
            self.args.map_path.write_text(symbol, encoding="ascii")
            self.assertEqual(self.check(), [])
            response.stdout += "Delay load\n    dxgi.dll\n"
            self.assertIn("dxgi.dll", self.check()[0])
            response.stdout = "  KERNEL32.dll\nLINK : warning LNK4001: suspicious\n"
            self.assertTrue(self.check())
            response.stdout = ""
            self.assertTrue(self.check())
            response.returncode = 1
            self.assertTrue(self.check())

    def test_android_architecture_and_dependencies(self):
        self.args.platform = "android"
        for entry, failed in [((["libc.so"], 0xB7, 2), False),
                              ((["libc.so", "libm.so", "libdl.so", "liblog.so", "libc++_shared.so"], 0xB7, 2), False),
                              (([], 0xB7, 2), True),
                              ((["libc.so"], 0x3E, 2), True),
                              ((["libc.so"], 0xB7, 1), True),
                              ((["libcustom.so"], 0xB7, 2), True),
                              ((["libvulkan.so"], 0xB7, 2), True)]:
            with self.subTest(entry=entry), patch.object(links, "parse_elf_needed", return_value=entry):
                self.assertEqual(bool(self.check()), failed)

    def test_elf_parser_real_binaries_and_corruption(self):
        self.args.platform = "android"
        valid_arm64 = build_elf_binary(["libc.so", "libm.so"])
        self.assertEqual(links.parse_elf_needed(valid_arm64), (["libc.so", "libm.so"], 0xB7, 2))
        self.args.binary.write_bytes(valid_arm64)
        self.assertEqual(self.check(), [])
        self.assertIn("ANDROID_DT_NEEDED=libc.so,libm.so", self.last_stdout)

        elf32 = build_elf_binary(["libc.so"], elf_class=1, machine=0x28)
        self.assertEqual(links.parse_elf_needed(elf32), (["libc.so"], 0x28, 1))
        self.args.binary.write_bytes(elf32)
        self.assertTrue(self.check())

        for label, bad_bytes in (
            ("not_elf", b"not-an-elf"),
            ("bad_class", build_elf_binary(["libc.so"], elf_class=3)),
            ("big_endian", build_elf_binary(["libc.so"], endian=2)),
            ("bad_strtab_link", build_elf_binary(["libc.so"], bad_link=True)),
        ):
            with self.subTest(label=label):
                with self.assertRaises(ValueError):
                    links.parse_elf_needed(bad_bytes)
                self.args.binary.write_bytes(bad_bytes)
                self.assertTrue(any("ELF parse failed" in err for err in self.check()))

    def test_wasm_unexpected_import_and_real_wasm_parser(self):
        self.args.platform = "wasm"
        with patch.object(links, "parse_wasm_imports", return_value=[("env", "webgl_init", 0)]):
            self.assertIn("webgl", self.check()[0])

        clean_wasm = build_wasm_binary([
            ("env", "emscripten_resize_heap", 0, encode_uleb(0)),
            ("wasi_snapshot_preview1", "fd_write", 1, bytes([0x70, 0x01]) + encode_uleb(1) + encode_uleb(4)),
            ("aot", "memory", 2, bytes([0x01]) + encode_uleb(2) + encode_uleb(16)),
            ("env", "stack_ptr", 3, bytes([0x7F, 0x01])),
        ])
        parsed = links.parse_wasm_imports(clean_wasm)
        self.assertEqual(len(parsed), 4)

        js_launcher = self.directory / "probe.js"
        wasm_sibling = self.directory / "probe.wasm"
        js_launcher.write_text("// clean glue\n", encoding="ascii")
        wasm_sibling.write_bytes(clean_wasm)
        self.args.binary = js_launcher
        self.assertEqual(self.check(), [])
        self.assertIn("WASM_IMPORT_MODULES=aot,env,wasi_snapshot_preview1", self.last_stdout)

        # Forbidden token in JS glue fails closed even if WASM imports are clean.
        js_launcher.write_text("var ctx = OpenGL.create();\n", encoding="ascii")
        self.assertTrue(any("forbidden library token OpenGL" in err for err in self.check()))
        js_launcher.write_text("// clean glue\n", encoding="ascii")

        # Unexpected WASM import module fails closed.
        wasm_sibling.write_bytes(build_wasm_binary([("foreign_mod", "ping", 0, encode_uleb(0))]))
        self.assertTrue(any("unexpected module foreign_mod" in err for err in self.check()))

        # Non-WASM / unknown import kind / truncated payload fail closed.
        for label, payload in (
            ("not_wasm", b"BAD!1234"),
            ("unknown_kind", build_wasm_binary([("env", "bad", 9, b"")])),
            ("truncated", b"\x00asm\x01\x00\x00\x00\x02\x05\x01"),
        ):
            with self.subTest(label=label):
                wasm_sibling.write_bytes(payload)
                self.assertTrue(any("wasm parse failed" in err for err in self.check()))

    def test_strip_comments_and_strings_preserves_lines(self):
        src = (
            'int ok = 1; // godot::Object\n'
            '/* multi-line\n'
            '   SceneTree Variant */\n'
            'const char* s = "ClassDB \\"escaped\\" OS::";\n'
            "char c = '\\'';\n"
            "int real_var = 2;\n"
        )
        stripped = links.strip_comments_and_strings(src)
        self.assertEqual(stripped.count("\n"), src.count("\n"))
        self.assertIsNone(links.COUPLING_TOKENS.search(stripped))
        self.assertIn("int real_var = 2;", stripped)

    def test_check_sources_and_self_test_controls(self):
        fake_root = self.directory / "repo"
        foundation = fake_root / "engine/foundation"
        (foundation / "text").mkdir(parents=True)
        (foundation / "common.hpp").write_text("#pragma once\n#include <stdint.h>\n", encoding="ascii")
        (foundation / "text/string_name.hpp").write_text(
            '#pragma once\n#include "../common.hpp"\n#include <intrin.h>\n// godot comment ignored\n',
            encoding="ascii",
        )
        errors, notes = [], []
        links.check_sources(fake_root, errors, notes)
        self.assertEqual(errors, [])

        # <intrin.h> outside string_name.hpp, STL header, escaping include, missing include, coupling token.
        (foundation / "bad.hpp").write_text(
            '#pragma once\n'
            '#include <intrin.h>\n'
            '#include <vector>\n'
            '#include "../scene/world.hpp"\n'
            '#include "missing_local.hpp"\n'
            'int x = Variant;\n',
            encoding="ascii",
        )
        errors, notes = [], []
        links.check_sources(fake_root, errors, notes)
        joined = "\n".join(errors)
        self.assertIn("include <intrin.h> is outside", joined)
        self.assertIn("forbidden STL header <vector>", joined)
        self.assertIn('escapes engine/foundation', joined)
        self.assertIn('missing local include "missing_local.hpp"', joined)
        self.assertIn("forbidden Godot/global coupling token Variant", joined)

        self_errors, self_notes = [], []
        links.run_checker_self_test(self_errors, self_notes)
        self.assertEqual(self_errors, [])
        self.assertTrue(any("rejected" in note for note in self_notes))

    def test_check_ledger_and_parse_depfile(self):
        fake_root = self.directory / "ledger_repo"
        upstream = fake_root / "engine/foundation/upstream"
        probe = fake_root / "probes/foundation"
        upstream.mkdir(parents=True)
        probe.mkdir(parents=True)

        errors, notes = [], []
        links.check_ledger(fake_root, errors, notes)
        self.assertIn("missing engine/foundation/upstream/sources.json", errors)

        license_lf = b"MIT License\nGodot Engine\n"
        digest = hashlib.sha256(license_lf).hexdigest()
        ledger = {
            "godot": {
                "ref": "4.x",
                "commit": "f62fdbde15035c5576dad93e586201f4d41ef0cb",
                "sha256": {"LICENSE.txt": digest},
                "reviewed_headers": {},
            }
        }
        (upstream / "sources.json").write_text(json.dumps(ledger), encoding="utf-8")
        (probe / "sources.json").write_text(json.dumps(ledger), encoding="utf-8")
        (upstream / "LICENSE-Godot.txt").write_bytes(license_lf.replace(b"\n", b"\r\n"))
        (probe / "LICENSE-Godot.txt").write_bytes(license_lf.replace(b"\n", b"\r\n"))
        errors, notes = [], []
        links.check_ledger(fake_root, errors, notes)
        self.assertEqual(errors, [])
        self.assertTrue(any("CRLF checkout" in n for n in notes))

        # Tampered commit and mismatched probe license must both fail.
        bad_ledger = json.loads(json.dumps(ledger))
        bad_ledger["godot"]["commit"] = "0" * 40
        (upstream / "sources.json").write_text(json.dumps(bad_ledger), encoding="utf-8")
        (probe / "LICENSE-Godot.txt").write_bytes(b"tampered\n")
        errors, notes = [], []
        links.check_ledger(fake_root, errors, notes)
        self.assertTrue(any("Godot ledger differs" in e for e in errors))
        self.assertTrue(any("not pinned" in e for e in errors))
        self.assertTrue(any("differs from probes/foundation copy" in e for e in errors))

        dep = self.directory / "probe.d"
        dep.write_text("obj.o: a.hpp \\\n  dir\\ with\\ space/b.hpp\n", encoding="utf-8")
        self.assertEqual(links.parse_depfile(dep), ["a.hpp", "dir with space/b.hpp"])
        dep.write_text("no_colon_here", encoding="utf-8")
        self.assertEqual(links.parse_depfile(dep), [])

    def test_check_standalone_headers_gcc_and_msvc_paths(self):
        fake_root = self.directory / "头文件 仓库"
        foundation = fake_root / "engine/foundation"
        foundation.mkdir(parents=True)
        hdr = foundation / "sample.hpp"
        hdr.write_text("#pragma once\n", encoding="ascii")
        work = self.directory / "编译 目录"

        # Clang/GCC path: clean, forbidden transitive dep, and missing depfile.
        def dep_path(path):
            return str(path).replace(" ", r"\ ")

        def fake_clang(_compiler, args):
            mf = Path(args[args.index("-MF") + 1])
            probe = Path(args[-1])
            mf.write_text(f"probe.o: {dep_path(probe)} {dep_path(hdr)}\n", encoding="utf-8")
            return subprocess.CompletedProcess(args, 0, "", "")

        errors, notes = [], []
        with patch.object(links, "run_compiler", side_effect=fake_clang):
            links.check_standalone_headers(fake_root, "wasm", "em++", work, errors, notes)
        self.assertEqual(errors, [])

        def fake_clang_stl(_compiler, args):
            mf = Path(args[args.index("-MF") + 1])
            mf.write_text(f"probe.o: {dep_path(hdr)} /sys/include/vector\n", encoding="utf-8")
            return subprocess.CompletedProcess(args, 0, "", "")

        errors, notes = [], []
        with patch.object(links, "run_compiler", side_effect=fake_clang_stl):
            links.check_standalone_headers(fake_root, "wasm", "em++", work, errors, notes)
        self.assertTrue(any("forbidden project dependency" in e for e in errors))

        # MSVC path: JSON sourceDependencies filters system headers and catches escaping repo headers.
        escaped = fake_root / "engine/scene/escaped.hpp"
        escaped.parent.mkdir(parents=True)
        escaped.write_text("#pragma once\n", encoding="ascii")

        def fake_msvc(_compiler, args):
            dep_json = Path(args[args.index("/sourceDependencies") + 1])
            dep_json.write_text(
                json.dumps({"Data": {"Includes": [str(hdr), str(escaped), "C:/Windows/SDK/stdint.h"]}}),
                encoding="utf-8",
            )
            return subprocess.CompletedProcess(args, 0, "", "")

        errors, notes = [], []
        with patch.object(links, "run_compiler", side_effect=fake_msvc):
            links.check_standalone_headers(fake_root, "windows", "cl", work, errors, notes)
        self.assertTrue(any("forbidden project dependency" in e for e in errors))

        self.assertFalse((ROOT / "cmake/__pycache__").exists())
