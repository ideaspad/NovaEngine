"""Unit and positive/negative tests for check_shipping_isolation.py (SPEC-010 LBAUDIT-01)."""
from __future__ import annotations

import contextlib
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_shipping_isolation as auditor


# ---------------------------------------------------------------------------
# Spec-accurate synthetic binary builders (PE32+, WASM v1, ELF64, Mach-O)
# ---------------------------------------------------------------------------


def _pad(data: bytes, align: int) -> bytes:
    rem = len(data) % align
    return data if rem == 0 else data + b"\x00" * (align - rem)


def _uleb128(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _wasm_str(text: str) -> bytes:
    raw = text.encode("utf-8")
    return _uleb128(len(raw)) + raw


def build_pe64(
    *,
    exports: list[str] | None = None,
    imports: dict[str, list[str]] | None = None,
    pdb_path: str | None = None,
    extra_rdata: bytes = b"",
) -> bytes:
    """Build a valid minimal PE32+ (x64) executable with real export/import/debug tables."""
    exports = exports or []
    imports = imports or {}

    rdata_rva = 0x2000
    rdata_raw_off = 0x200
    rdata = bytearray()

    def alloc(blob: bytes, align: int = 4) -> int:
        nonlocal rdata
        rem = len(rdata) % align
        if rem:
            rdata.extend(b"\x00" * (align - rem))
        rva = rdata_rva + len(rdata)
        rdata.extend(blob)
        return rva

    # Export directory
    exp_rva = exp_size = 0
    if exports:
        name_rvas = [alloc(name.encode("utf-8") + b"\x00", 1) for name in exports]
        names_table_rva = alloc(b"".join(struct.pack("<I", r) for r in name_rvas), 4)
        dll_name_rva = alloc(b"NovaGame.exe\x00", 1)
        exp_dir = struct.pack(
            "<IIHHIIIIIII",
            0,  # Characteristics
            0,  # TimeDateStamp
            0,  # MajorVersion
            0,  # MinorVersion
            dll_name_rva,  # Name
            1,  # Base
            len(exports),  # NumberOfFunctions
            len(exports),  # NumberOfNames
            0,  # AddressOfFunctions
            names_table_rva,  # AddressOfNames
            0,  # AddressOfNameOrdinals
        )
        exp_rva = alloc(exp_dir, 4)
        exp_size = len(exp_dir)

    # Import directory
    imp_rva = imp_size = 0
    if imports:
        descriptors = bytearray()
        for dll, funcs in imports.items():
            dll_rva = alloc(dll.encode("ascii") + b"\x00", 1)
            thunks = bytearray()
            for fn in funcs:
                hint_name_rva = alloc(struct.pack("<H", 0) + fn.encode("ascii") + b"\x00", 2)
                thunks.extend(struct.pack("<Q", hint_name_rva))
            thunks.extend(struct.pack("<Q", 0))
            oft_rva = alloc(bytes(thunks), 8)
            descriptors.extend(struct.pack("<IIIII", oft_rva, 0, 0, dll_rva, oft_rva))
        descriptors.extend(b"\x00" * 20)
        imp_rva = alloc(bytes(descriptors), 4)
        imp_size = len(descriptors)

    # Debug directory (CodeView RSDS)
    dbg_rva = dbg_size = 0
    if pdb_path is not None:
        cv_record = b"RSDS" + (b"\x11" * 16) + struct.pack("<I", 1) + pdb_path.encode("utf-8") + b"\x00"
        cv_rva = alloc(cv_record, 4)
        cv_raw_ptr = rdata_raw_off + (cv_rva - rdata_rva)
        dbg_entry = struct.pack(
            "<IIHHIIII",
            0,  # Characteristics
            0,  # TimeDateStamp
            0,  # MajorVersion
            0,  # MinorVersion
            2,  # IMAGE_DEBUG_TYPE_CODEVIEW
            len(cv_record),
            cv_rva,
            cv_raw_ptr,
        )
        dbg_rva = alloc(dbg_entry, 4)
        dbg_size = len(dbg_entry)

    if extra_rdata:
        alloc(extra_rdata, 4)

    rdata_bytes = _pad(bytes(rdata), 0x200) or (b"\x00" * 0x200)

    # DOS header (64 bytes) with e_lfanew = 0x80
    dos = bytearray(0x80)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 0x80)

    # PE signature + COFF header (20 bytes)
    pe_sig = b"PE\x00\x00"
    opt_size = 240  # Standard PE32+ optional header with 16 data directories
    coff = struct.pack("<HHIIIHH", 0x8664, 1, 0, 0, 0, opt_size, 0x0022)

    # Optional header (PE32+)
    opt = bytearray(opt_size)
    struct.pack_into("<H", opt, 0, 0x20B)
    struct.pack_into("<I", opt, 108, 16)  # NumberOfRvaAndSizes
    struct.pack_into("<II", opt, 112 + 0 * 8, exp_rva, exp_size)
    struct.pack_into("<II", opt, 112 + 1 * 8, imp_rva, imp_size)
    struct.pack_into("<II", opt, 112 + 6 * 8, dbg_rva, dbg_size)

    # Section header (.rdata)
    sec_hdr = struct.pack(
        "<8sIIIIIIHHI",
        b".rdata\x00\x00",
        len(rdata_bytes),
        rdata_rva,
        len(rdata_bytes),
        rdata_raw_off,
        0,
        0,
        0,
        0,
        0x40000040,
    )

    headers = bytes(dos) + pe_sig + coff + bytes(opt) + sec_hdr
    assert len(headers) <= rdata_raw_off
    headers = headers.ljust(rdata_raw_off, b"\x00")
    return headers + rdata_bytes


def build_wasm(
    *,
    imports: list[tuple[str, str]] | None = None,
    exports: list[str] | None = None,
    custom_sections: list[tuple[str, bytes]] | None = None,
    data_payload: bytes = b"",
) -> bytes:
    """Build a valid WebAssembly v1 module with import, export, and custom sections."""
    out = bytearray(b"\x00asm\x01\x00\x00\x00")

    if imports:
        sec = bytearray(_uleb128(len(imports)))
        for mod, field in imports:
            sec.extend(_wasm_str(mod))
            sec.extend(_wasm_str(field))
            sec.append(0x00)  # func import
            sec.extend(_uleb128(0))
        out.append(2)
        out.extend(_uleb128(len(sec)))
        out.extend(sec)

    if exports:
        sec = bytearray(_uleb128(len(exports)))
        for idx, name in enumerate(exports):
            sec.extend(_wasm_str(name))
            sec.append(0x00)  # func export
            sec.extend(_uleb128(idx))
        out.append(7)
        out.extend(_uleb128(len(sec)))
        out.extend(sec)

    for sec_name, payload in custom_sections or []:
        sec = bytearray(_wasm_str(sec_name))
        sec.extend(payload)
        out.append(0)
        out.extend(_uleb128(len(sec)))
        out.extend(sec)

    if data_payload:
        # Embed in a benign custom section named "nova.rodata"
        sec = bytearray(_wasm_str("nova.rodata"))
        sec.extend(data_payload)
        out.append(0)
        out.extend(_uleb128(len(sec)))
        out.extend(sec)

    return bytes(out)


def build_elf64_aarch64(
    *,
    needed: list[str] | None = None,
    symbols: list[str] | None = None,
    extra_rodata: bytes = b"",
) -> bytes:
    """Build a valid 64-bit little-endian AArch64 ELF with .dynstr, .dynsym, and .dynamic."""
    needed = needed or []
    symbols = symbols or []

    dynstr = bytearray(b"\x00")

    def add_str(s: str) -> int:
        off = len(dynstr)
        dynstr.extend(s.encode("utf-8") + b"\x00")
        return off

    needed_offs = [add_str(lib) for lib in needed]
    sym_offs = [add_str(sym) for sym in symbols]

    # .dynsym (Elf64_Sym = 24 bytes each; index 0 is STN_UNDEF)
    dynsym = bytearray(b"\x00" * 24)
    for soff in sym_offs:
        dynsym.extend(struct.pack("<IBBHQQ", soff, 0x12, 0, 1, 0x1000, 16))

    # .dynamic (Elf64_Dyn = 16 bytes each)
    dynamic = bytearray()
    for noff in needed_offs:
        dynamic.extend(struct.pack("<qQ", 1, noff))  # DT_NEEDED
    dynamic.extend(struct.pack("<qQ", 0, 0))  # DT_NULL

    rodata = extra_rodata or b"NovaAndroidClean\x00"

    # Layout: [64B ELF hdr] [dynstr] [dynsym] [dynamic] [rodata] [5 section headers * 64B]
    off_dynstr = 64
    off_dynsym = off_dynstr + len(dynstr)
    off_dynamic = off_dynsym + len(dynsym)
    off_rodata = off_dynamic + len(dynamic)
    shoff = off_rodata + len(rodata)

    # ELF64 header (64 bytes)
    e_ident = b"\x7fELF\x02\x01\x01" + b"\x00" * 9
    ehdr = e_ident + struct.pack(
        "<HHIQQQIHHHHHH",
        3,  # ET_DYN
        183,  # EM_AARCH64
        1,  # EV_CURRENT
        0,  # e_entry
        0,  # e_phoff
        shoff,  # e_shoff
        0,  # e_flags
        64,  # e_ehsize
        0,  # e_phentsize
        0,  # e_phnum
        64,  # e_shentsize
        5,  # e_shnum
        0,  # e_shstrndx
    )

    def shdr(sh_type: int, offset: int, size: int, link: int, entsize: int) -> bytes:
        return struct.pack("<IIQQQQIIQQ", 0, sh_type, 0, 0, offset, size, link, 0, 8, entsize)

    shdrs = b"".join(
        [
            shdr(0, 0, 0, 0, 0),  # 0: SHT_NULL
            shdr(3, off_dynstr, len(dynstr), 0, 0),  # 1: SHT_STRTAB (.dynstr)
            shdr(11, off_dynsym, len(dynsym), 1, 24),  # 2: SHT_DYNSYM -> link 1
            shdr(6, off_dynamic, len(dynamic), 1, 16),  # 3: SHT_DYNAMIC -> link 1
            shdr(1, off_rodata, len(rodata), 0, 0),  # 4: SHT_PROGBITS (.rodata)
        ]
    )
    return ehdr + bytes(dynstr) + bytes(dynsym) + bytes(dynamic) + rodata + shdrs


def build_macho64_arm64(
    *,
    dylibs: list[str] | None = None,
    rpaths: list[str] | None = None,
    symbols: list[str] | None = None,
    extra_payload: bytes = b"",
) -> bytes:
    """Build a valid 64-bit little-endian ARM64 Mach-O binary with load commands."""
    dylibs = dylibs or []
    rpaths = rpaths or []
    symbols = symbols or []

    cmds = bytearray()
    ncmds = 0

    for lib in dylibs:
        raw = lib.encode("utf-8") + b"\x00"
        cmdsize = len(_pad(b"\x00" * 24 + raw, 8))
        entry = struct.pack("<IIIIII", 0xC, cmdsize, 24, 0, 0x00010000, 0x00010000) + raw
        cmds.extend(entry.ljust(cmdsize, b"\x00"))
        ncmds += 1

    for rp in rpaths:
        raw = rp.encode("utf-8") + b"\x00"
        cmdsize = len(_pad(b"\x00" * 12 + raw, 8))
        entry = struct.pack("<III", 0x8000001C, cmdsize, 12) + raw
        cmds.extend(entry.ljust(cmdsize, b"\x00"))
        ncmds += 1

    strtab = bytearray(b"\x00")
    sym_entries = bytearray()
    for sym in symbols:
        idx = len(strtab)
        strtab.extend(sym.encode("utf-8") + b"\x00")
        sym_entries.extend(struct.pack("<IBBHQ", idx, 0x0F, 1, 0, 0x1000))

    has_symtab = bool(symbols)
    symtab_cmd_size = 24 if has_symtab else 0
    hdr_size = 32
    sizeofcmds = len(cmds) + symtab_cmd_size
    symoff = hdr_size + sizeofcmds
    stroff = symoff + len(sym_entries)

    if has_symtab:
        cmds.extend(struct.pack("<IIIIII", 0x2, 24, symoff, len(symbols), stroff, len(strtab)))
        ncmds += 1

    hdr = struct.pack(
        "<IIIIIIII",
        0xFEEDFACF,  # MH_MAGIC_64
        0x0100000C,  # CPU_TYPE_ARM64
        0,  # cpusubtype
        2,  # MH_EXECUTE
        ncmds,
        len(cmds),
        0,  # flags
        0,  # reserved
    )
    return hdr + bytes(cmds) + bytes(sym_entries) + bytes(strtab) + extra_payload


def build_fat_macho(slices: list[bytes]) -> bytes:
    """Wrap one or more Mach-O slices in a Universal FAT Mach-O container."""
    header_size = 8 + len(slices) * 20
    cursor = len(_pad(b"\x00" * header_size, 16))
    fat_archs = bytearray()
    body = bytearray(b"\x00" * (cursor - header_size))
    for sl in slices:
        padded = _pad(sl, 16)
        fat_archs.extend(struct.pack(">IIIII", 0x0100000C, 0, cursor, len(sl), 4))
        body.extend(padded)
        cursor += len(padded)
    return struct.pack(">II", 0xCAFEBABE, len(slices)) + bytes(fat_archs) + bytes(body)


def make_delivery_json(profile: str = "shipping", *, include_source_map: bool = False) -> bytes:
    doc: dict[str, object] = {
        "schema": "nova.library.delivery.v1",
        "target": "web",
        "profile": profile,
        "abi": 3 if profile == "shipping" else 1,
        "buildId": "a" * 64,
        "contentRevision": "b" * 64,
        "catalog": {"file": "catalog.json", "sha256": "b" * 64},
        "packs": {
            "startup": {"file": "startup.pack", "size": 4, "sha256": "c" * 64},
            "onDemand": {"file": "onDemand.pack", "size": 4, "sha256": "d" * 64},
        },
    }
    if include_source_map:
        doc["sourceMap"] = {"file": "sources.json", "sha256": "e" * 64}
    return json.dumps(doc, indent=2).encode("utf-8")


def write_zip(path: Path, entries: dict[str, bytes]) -> Path:
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, data in entries.items():
            zf.writestr(name, data)
    return path


# ---------------------------------------------------------------------------
# Test Suite
# ---------------------------------------------------------------------------


class ShippingIsolationTest(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name).resolve()

    def _clean_web_dir(self, name: str = "web_ship") -> Path:
        web = self.root / name
        for slot in ("p", "q"):
            slot_dir = web / slot
            slot_dir.mkdir(parents=True, exist_ok=True)
            (slot_dir / "delivery.json").write_bytes(make_delivery_json("shipping"))
            (slot_dir / "catalog.json").write_text('{"schema":"nova.library.catalog","assets":{}}', encoding="utf-8")
            (slot_dir / "startup.pack").write_bytes(b"NPK1")
            (slot_dir / "onDemand.pack").write_bytes(b"NPK1")
        (web / "index.html").write_text(
            '<!doctype html><script type="module" src="./main.js"></script><canvas id="canvas"></canvas>',
            encoding="utf-8",
        )
        (web / "main.js").write_text(
            'export async function boot(){ const url = "https://cdn.example.invalid/app/"; return url; }\n',
            encoding="utf-8",
        )
        (web / "nova.wasm").write_bytes(
            build_wasm(
                imports=[("env", "emscripten_memcpy_big")],
                exports=["__main_argc_argv", "NovaWebStart", "NovaWebTick", "NovaWebStop", "NovaLangBind"],
                data_payload=b"/__w/1/s/src/mono.c\x00/_sdk/packs/runtime.c\x00/_1/obj/Game.pdb\x00--play\x00",
            )
        )
        return web

    def _clean_apk(self, name: str = "NovaGame.apk", extra: dict[str, bytes] | None = None) -> Path:
        entries: dict[str, bytes] = {
            "AndroidManifest.xml": b"\x03\x00\x08\x00com.novaengine.game\x00",
            "lib/arm64-v8a/libnova_android_host.so": build_elf64_aarch64(
                needed=["libandroid.so", "liblog.so", "libvulkan.so"],
                symbols=["ANativeActivity_onCreate", "NovaAndroidStart", "NovaAndroidTick", "NovaAndroidStop"],
                extra_rodata=b"nova::graphics::Open\x00--play\x00",
            ),
            "assets/p/delivery.json": make_delivery_json("shipping"),
            "assets/p/catalog.json": b'{"assets":{}}',
            "assets/p/startup.pack": b"NPK1",
            "assets/p/onDemand.pack": b"NPK1",
            "assets/q/delivery.json": make_delivery_json("shipping"),
            "assets/q/catalog.json": b'{"assets":{}}',
            "assets/q/startup.pack": b"NPK1",
            "assets/q/onDemand.pack": b"NPK1",
        }
        if extra:
            entries.update(extra)
        return write_zip(self.root / name, entries)

    def _clean_ipa(
        self,
        name: str = "NovaGame.ipa",
        *,
        exec_bytes: bytes | None = None,
        extra: dict[str, bytes] | None = None,
    ) -> Path:
        info_plist = plistlib.dumps(
            {
                "CFBundleIdentifier": "com.novaengine.game",
                "CFBundleExecutable": "NovaGame",
                "MinimumOSVersion": "15.0",
            }
        )
        macho = exec_bytes or build_macho64_arm64(
            dylibs=["/System/Library/Frameworks/Metal.framework/Metal", "/usr/lib/libSystem.B.dylib"],
            symbols=["_main", "_NovaIosStart", "_NovaIosTick", "_NovaIosStop"],
            extra_payload=b"nova::graphics::Open\x00--play\x00",
        )
        entries: dict[str, bytes] = {
            "Payload/NovaGame.app/Info.plist": info_plist,
            "Payload/NovaGame.app/NovaGame": macho,
            "Payload/NovaGame.app/p/delivery.json": make_delivery_json("shipping"),
            "Payload/NovaGame.app/p/catalog.json": b'{"assets":{}}',
            "Payload/NovaGame.app/p/startup.pack": b"NPK1",
            "Payload/NovaGame.app/p/onDemand.pack": b"NPK1",
        }
        if extra:
            entries.update(extra)
        return write_zip(self.root / name, entries)

    # --- 1-6: Windows PE (.exe) & Windows deployment directory ---

    def test_01_windows_pe_clean_passes(self) -> None:
        exe = self.root / "NovaGame.exe"
        exe.write_bytes(
            build_pe64(
                exports=["NovaWinMain"],
                imports={
                    "KERNEL32.dll": ["CreateFileW", "ExitProcess"],
                    "d3d12.dll": ["D3D12SerializeRootSignature"],
                    "dxgi.dll": ["CreateDXGIFactory2"],
                },
                extra_rdata=b"nova::graphics::Open\x00--play\x00p/delivery.json\x00",
            )
        )
        report = auditor.audit_windows_pe(exe)
        self.assertEqual(report["schema"], auditor.SCHEMA)
        self.assertEqual(report["target"], "windows")
        self.assertEqual(report["status"], "PASSED")
        self.assertEqual(report["findingCount"], 0)
        pe_meta = report["formatMetadata"]["pe"]["NovaGame.exe"]
        self.assertEqual(pe_meta["kind"], "PE32+")
        self.assertEqual(pe_meta["machine"], "x64")
        self.assertIn("d3d12.dll", pe_meta["importDlls"])
        self.assertEqual(pe_meta["exportCount"], 1)

    def test_02_windows_dir_clean_passes(self) -> None:
        app = self.root / "win_ship"
        (app / "p").mkdir(parents=True)
        (app / "NovaGame.exe").write_bytes(
            build_pe64(imports={"KERNEL32.dll": ["ExitProcess"]}, extra_rdata=b"--play\x00")
        )
        (app / "p/delivery.json").write_bytes(make_delivery_json("shipping"))
        (app / "p/catalog.json").write_text('{"assets":{}}', encoding="utf-8")
        report = auditor.audit_windows_pe(app)
        self.assertEqual(report["status"], "PASSED")
        self.assertEqual(report["findingCount"], 0)

    def test_03_windows_pe_rejects_nova_trace_export_and_mangled_symbol(self) -> None:
        exe = self.root / "BadTrace.exe"
        exe.write_bytes(
            build_pe64(
                exports=["NovaTraceStart", "?Exchange@trace@nova@@YAXXZ"],
                imports={"KERNEL32.dll": ["ExitProcess"]},
                extra_rdata=b"Nova::Trace::Query\x00nova_trace.lib\x00",
            )
        )
        report = auditor.audit_windows_pe(exe)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("nova_trace", 0), 3)
        matches = {f["match"] for f in report["findings"]}
        self.assertIn("NovaTraceStart", matches)
        self.assertIn("@trace@nova@@", matches)
        self.assertTrue(any("Nova::Trace" in m for m in matches))

    def test_04_windows_pe_rejects_local_path_in_codeview_pdb_and_utf16(self) -> None:
        exe = self.root / "BadPaths.exe"
        wide_path = r"C:\Users\admin\workspace\game.cpp".encode("utf-16-le") + b"\x00\x00"
        exe.write_bytes(
            build_pe64(
                imports={"KERNEL32.dll": ["ExitProcess"]},
                pdb_path=r"F:\NovaEngine\build\ship\NovaGame.pdb",
                extra_rdata=wide_path,
            )
        )
        report = auditor.audit_windows_pe(exe)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("local_path", 0), 2)
        encodings = {f["encoding"] for f in report["findings"] if f["category"] == "local_path"}
        self.assertIn("pe-codeview", encodings)
        self.assertIn("utf-16-le", encodings)

    def test_05_windows_pe_rejects_private_header_and_dev_inspect(self) -> None:
        exe = self.root / "BadPrivate.exe"
        exe.write_bytes(
            build_pe64(
                imports={"KERNEL32.dll": ["ExitProcess"]},
                extra_rdata=b"graphics_internal.hpp\x00nova/trace.hpp\x00novaInspect\x00",
            )
        )
        report = auditor.audit_windows_pe(exe)
        self.assertEqual(report["status"], "FAILED")
        cats = report["summaryByCategory"]
        self.assertGreaterEqual(cats.get("private_header", 0), 2)
        self.assertGreaterEqual(cats.get("dev_inspect", 0), 1)

    def test_06_windows_dir_rejects_sources_json_and_dev_delivery(self) -> None:
        app = self.root / "win_dev_leak"
        (app / "p").mkdir(parents=True)
        (app / "NovaGame.exe").write_bytes(build_pe64(imports={"KERNEL32.dll": ["ExitProcess"]}))
        (app / "p/delivery.json").write_bytes(make_delivery_json("development", include_source_map=True))
        (app / "p/sources.json").write_text('{"assets":{}}', encoding="utf-8")
        report = auditor.audit_windows_pe(app)
        self.assertEqual(report["status"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("SOURCES_JSON_FILE", rule_ids)
        self.assertIn("DELIVERY_SOURCE_MAP", rule_ids)
        self.assertIn("DELIVERY_NON_SHIPPING_PROFILE", rule_ids)

    # --- 7-12: Web deployment directory (.wasm / .js / .html / .json) ---

    def test_07_web_dir_clean_native_and_managed_passes(self) -> None:
        web = self._clean_web_dir("web_managed_clean")
        fw = web / "_framework"
        fw.mkdir()
        (fw / "dotnet.js").write_text('export const boot = "https://host.example/app/";\n', encoding="utf-8")
        (fw / "dotnet.native.wasm").write_bytes(
            build_wasm(
                exports=["mono_wasm_invoke", "NovaWebStart"],
                data_payload=b"/__w/1/s/src/mono.c\x00/_sdk/packs/runtime.c\x00",
            )
        )
        report = auditor.audit_web_dir(web)
        self.assertEqual(report["status"], "PASSED")
        self.assertEqual(report["findingCount"], 0)
        self.assertIn("nova.wasm", report["formatMetadata"]["wasm"])
        self.assertIn("_framework/dotnet.native.wasm", report["formatMetadata"]["wasm"])

    def test_08_web_dir_rejects_nova_inspect_in_js_and_wasm(self) -> None:
        web = self._clean_web_dir("web_bad_inspect")
        (web / "main.js").write_text(
            "Object.defineProperty(globalThis, 'novaInspect', {value: () => ({frame: 1})});\n",
            encoding="utf-8",
        )
        (web / "nova.wasm").write_bytes(
            build_wasm(
                imports=[("env", "NovaWebObserve")],
                exports=["__main_argc_argv", "__em_js__NovaLocalBridge"],
            )
        )
        report = auditor.audit_web_dir(web)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("dev_inspect", 0), 3)
        locations = {f["location"] for f in report["findings"] if f["category"] == "dev_inspect"}
        self.assertIn("main.js", locations)
        self.assertIn("nova.wasm!import", locations)
        self.assertIn("nova.wasm!export", locations)

    def test_09_web_dir_rejects_nova_trace_in_wasm_and_js(self) -> None:
        web = self._clean_web_dir("web_bad_trace")
        (web / "nova.wasm").write_bytes(
            build_wasm(
                exports=["__main_argc_argv", "_ZN4nova5trace5StartEv", "DrawObserved"],
                data_payload=b"Nova::Trace::Exchange\x00libnova_trace.a\x00",
            )
        )
        report = auditor.audit_web_dir(web)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("nova_trace", 0), 4)

    def test_10_web_dir_rejects_sources_json_and_source_maps(self) -> None:
        web = self._clean_web_dir("web_bad_sources")
        (web / "p/sources.json").write_text('{"assets":{}}', encoding="utf-8")
        (web / "nova.js.map").write_text('{"version":3}', encoding="utf-8")
        (web / "main.js").write_text("console.info('ok');\n//# sourceMappingURL=main.js.map\n", encoding="utf-8")
        (web / "nova.wasm").write_bytes(
            build_wasm(
                exports=["__main_argc_argv"],
                custom_sections=[
                    ("sourceMappingURL", _wasm_str("nova.wasm.map")),
                    (".debug_info", b"\x00\x01\x02\x03"),
                ],
            )
        )
        report = auditor.audit_web_dir(web)
        self.assertEqual(report["status"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("SOURCES_JSON_FILE", rule_ids)
        self.assertIn("FORBIDDEN_DEV_FILE", rule_ids)
        self.assertIn("DEV_SOURCE_MAP_REF", rule_ids)
        self.assertIn("WASM_SOURCE_MAPPING_URL", rule_ids)
        self.assertIn("WASM_DWARF_DEBUG_SECTION", rule_ids)

    def test_11_web_dir_rejects_private_headers_and_local_workspace_paths(self) -> None:
        web = self._clean_web_dir("web_bad_paths")
        (web / "index.html").write_text(
            "<!-- F:/NovaEngine/shells/web/library/host.cpp -->\n",
            encoding="utf-8",
        )
        (web / "main.js").write_text(
            'const p1 = "C:\\\\Users\\\\dev\\\\project";\n'
            'const p2 = "D:\\/Build Kit\\/sdk\\/driver.c";\n'
            'const hdr = "trace_internal.hpp";\n',
            encoding="utf-8",
        )
        (web / "extra_internal.hpp").write_text("#pragma once\n", encoding="utf-8")
        report = auditor.audit_web_dir(web)
        self.assertEqual(report["status"], "FAILED")
        cats = report["summaryByCategory"]
        self.assertGreaterEqual(cats.get("local_path", 0), 3)
        self.assertGreaterEqual(cats.get("private_header", 0), 2)

    def test_12_web_dir_rejects_gzipped_dev_artifact(self) -> None:
        web = self._clean_web_dir("web_bad_gzip")
        gz_payload = gzip.compress(b"globalThis.novaInspect = () => 'F:/NovaEngine/secret';\n")
        (web / "bundle.js.gz").write_bytes(gz_payload)
        report = auditor.audit_web_dir(web)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("dev_inspect", 0), 1)
        self.assertGreaterEqual(report["summaryByCategory"].get("local_path", 0), 1)

    # --- 13-16: Android APK (.apk) ---

    def test_13_android_apk_clean_passes(self) -> None:
        apk = self._clean_apk()
        report = auditor.audit_android_apk(apk)
        self.assertEqual(report["target"], "android")
        self.assertEqual(report["status"], "PASSED")
        self.assertEqual(report["findingCount"], 0)
        elf_meta = report["formatMetadata"]["elf"]["lib/arm64-v8a/libnova_android_host.so"]
        self.assertEqual(elf_meta["class"], 64)
        self.assertEqual(elf_meta["machine"], "aarch64")
        self.assertIn("libvulkan.so", elf_meta["needed"])

    def test_14_android_apk_rejects_sources_json_and_dev_delivery(self) -> None:
        apk = self._clean_apk(
            "BadSources.apk",
            extra={
                "assets/p/sources.json": b'{"assets":{}}',
                "assets/q/delivery.json": make_delivery_json("development", include_source_map=True),
            },
        )
        report = auditor.audit_android_apk(apk)
        self.assertEqual(report["status"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("SOURCES_JSON_FILE", rule_ids)
        self.assertIn("DELIVERY_SOURCE_MAP", rule_ids)
        self.assertIn("DELIVERY_NON_SHIPPING_PROFILE", rule_ids)

    def test_15_android_apk_rejects_nova_trace_elf_symbol_and_needed_lib(self) -> None:
        bad_so = build_elf64_aarch64(
            needed=["libandroid.so", "liblog.so", "libnova_trace.so"],
            symbols=["NovaAndroidStart", "_ZN4nova5trace5QueryEv", "NovaTraceShutdown"],
        )
        apk = self._clean_apk(
            "BadTrace.apk",
            extra={"lib/arm64-v8a/libnova_android_host.so": bad_so},
        )
        report = auditor.audit_android_apk(apk)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("nova_trace", 0), 3)
        encodings = {f["encoding"] for f in report["findings"] if f["category"] == "nova_trace"}
        self.assertIn("elf-needed", encodings)
        self.assertIn("elf-symtab", encodings)

    def test_16_android_apk_rejects_private_header_and_local_paths_in_so_and_axml(self) -> None:
        bad_so = build_elf64_aarch64(
            needed=["libandroid.so", "liblog.so", "libGLESv3.so"],
            symbols=["NovaAndroidStart"],
            extra_rodata=b"engine/scene/library/src/world_internal.hpp\x00F:/NovaEngine/shells/android\x00",
        )
        axml_wide = b"\x03\x00\x08\x00" + r"C:\Users\builder\android".encode("utf-16-le") + b"\x00\x00"
        apk = self._clean_apk(
            "BadPaths.apk",
            extra={
                "lib/arm64-v8a/libnova_android_host.so": bad_so,
                "AndroidManifest.xml": axml_wide,
            },
        )
        report = auditor.audit_android_apk(apk)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("private_header", 0), 1)
        self.assertGreaterEqual(report["summaryByCategory"].get("local_path", 0), 2)

    # --- 17-21: iOS IPA (.ipa) ---

    def test_17_ios_ipa_clean_passes(self) -> None:
        ipa = self._clean_ipa()
        report = auditor.audit_ios_ipa(ipa)
        self.assertEqual(report["target"], "ios")
        self.assertEqual(report["status"], "PASSED")
        self.assertEqual(report["findingCount"], 0)
        self.assertEqual(report["formatMetadata"]["bundle"]["executable"], "NovaGame")
        macho = report["formatMetadata"]["macho"]["Payload/NovaGame.app/NovaGame"]
        self.assertEqual(macho["architectures"], ["arm64"])
        self.assertFalse(macho["universal"])

    def test_18_ios_ipa_fat_binary_clean_passes(self) -> None:
        arm64_slice = build_macho64_arm64(
            dylibs=["/System/Library/Frameworks/Metal.framework/Metal"],
            symbols=["_main", "_NovaIosStart"],
        )
        fat = build_fat_macho([arm64_slice])
        ipa = self._clean_ipa("Universal.ipa", exec_bytes=fat)
        report = auditor.audit_ios_ipa(ipa)
        self.assertEqual(report["status"], "PASSED")
        macho = report["formatMetadata"]["macho"]["Payload/NovaGame.app/NovaGame"]
        self.assertTrue(macho["universal"])
        self.assertEqual(macho["architectures"], ["arm64"])

    def test_19_ios_ipa_rejects_nova_trace_macho_symbol_and_dylib(self) -> None:
        bad_macho = build_macho64_arm64(
            dylibs=[
                "/System/Library/Frameworks/Metal.framework/Metal",
                "@rpath/libnova_trace.dylib",
            ],
            symbols=["_main", "_NovaTraceStart", "__ZN4nova5trace5QueryEv"],
        )
        ipa = self._clean_ipa("BadTrace.ipa", exec_bytes=bad_macho)
        report = auditor.audit_ios_ipa(ipa)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("nova_trace", 0), 3)
        encodings = {f["encoding"] for f in report["findings"] if f["category"] == "nova_trace"}
        self.assertIn("macho-dylib", encodings)
        self.assertIn("macho-symtab", encodings)

    def test_20_ios_ipa_rejects_sources_json_dsym_and_get_task_allow(self) -> None:
        entitlements = plistlib.dumps({"get-task-allow": True})
        ipa = self._clean_ipa(
            "BadDev.ipa",
            extra={
                "Payload/NovaGame.app/p/sources.json": b'{"assets":{}}',
                "Payload/NovaGame.app.dSYM/Contents/Info.plist": plistlib.dumps({"CFBundleIdentifier": "dsym"}),
                "Payload/NovaGame.app/archived-expanded-entitlements.xcent": entitlements,
            },
        )
        report = auditor.audit_ios_ipa(ipa)
        self.assertEqual(report["status"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("SOURCES_JSON_FILE", rule_ids)
        self.assertIn("DSYM_BUNDLE_FILE", rule_ids)
        self.assertIn("IOS_DEV_ENTITLEMENT", rule_ids)

    def test_21_ios_ipa_rejects_private_header_local_rpath_and_workspace_paths(self) -> None:
        bad_macho = build_macho64_arm64(
            dylibs=["/System/Library/Frameworks/Metal.framework/Metal"],
            rpaths=["/Users/alice/NovaEngine/build/ios"],
            symbols=["_main"],
            extra_payload=b"graphics_trace.hpp\x00F:/NovaEngine/shells/ios/host.mm\x00C:/Users/\x00",
        )
        ipa = self._clean_ipa("BadPaths.ipa", exec_bytes=bad_macho)
        report = auditor.audit_ios_ipa(ipa)
        self.assertEqual(report["status"], "FAILED")
        self.assertGreaterEqual(report["summaryByCategory"].get("local_path", 0), 3)
        self.assertGreaterEqual(report["summaryByCategory"].get("private_header", 0), 1)
        encodings = {f["encoding"] for f in report["findings"] if f["category"] == "local_path"}
        self.assertIn("macho-rpath", encodings)

    # --- 22-24: Security/integrity rejections, false-positive guards, CLI & recovery ---

    def test_22_rejects_corrupt_binaries_zip_slip_duplicate_json_and_symlinks(self) -> None:
        # Truncated PE
        bad_pe = self.root / "bad.exe"
        bad_pe.write_bytes(b"NOT_A_PE_BINARY")
        with self.assertRaises(auditor.AuditInputError):
            auditor.audit_windows_pe(bad_pe)

        # Invalid WASM header
        web = self._clean_web_dir("web_bad_wasm")
        (web / "nova.wasm").write_bytes(b"\x00asm\x99\x00\x00\x00")
        with self.assertRaises(auditor.AuditInputError):
            auditor.audit_web_dir(web)

        # Duplicate JSON key in delivery.json
        web_dup = self._clean_web_dir("web_dup_json")
        (web_dup / "p/delivery.json").write_bytes(b'{"profile":"shipping","profile":"shipping"}')
        with self.assertRaisesRegex(auditor.AuditInputError, "duplicate JSON key"):
            auditor.audit_web_dir(web_dup)

        # Boolean masquerading as integer abi in delivery.json
        web_bool = self._clean_web_dir("web_bool_abi")
        (web_bool / "p/delivery.json").write_bytes(b'{"profile":"shipping","abi":true}')
        with self.assertRaisesRegex(auditor.AuditInputError, "boolean"):
            auditor.audit_web_dir(web_bool)

        # Zip-slip in APK
        slip_apk = write_zip(
            self.root / "slip.apk",
            {"AndroidManifest.xml": b"x", "../escape.txt": b"evil"},
        )
        with self.assertRaisesRegex(auditor.AuditInputError, "path traversal"):
            auditor.audit_android_apk(slip_apk)

        # Duplicate ZIP entry in IPA
        dup_ipa = self.root / "dup.ipa"
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            with zipfile.ZipFile(dup_ipa, "w") as zf:
                zf.writestr("Payload/NovaGame.app/Info.plist", b"a")
                zf.writestr("Payload/NovaGame.app/Info.plist", b"b")
        with self.assertRaisesRegex(auditor.AuditInputError, "duplicate archive member"):
            auditor.audit_ios_ipa(dup_ipa)

        # Symlink inside Web directory (if OS allows symlink creation without elevation)
        web_link = self._clean_web_dir("web_symlink")
        target = self.root / "outside.txt"
        target.write_text("outside", encoding="utf-8")
        try:
            os.symlink(target, web_link / "linked.js")
        except OSError:
            pass
        else:
            with self.assertRaisesRegex(auditor.AuditInputError, "symlink"):
                auditor.audit_web_dir(web_link)

    def test_23_auto_detection_extra_path_and_restoration_recovery(self) -> None:
        exe = self.root / "Detect.exe"
        exe.write_bytes(build_pe64(imports={"KERNEL32.dll": ["ExitProcess"]}))
        apk = self._clean_apk("Detect.apk")
        ipa = self._clean_ipa("Detect.ipa")
        self.assertEqual(auditor.detect_target(exe), "windows")
        self.assertEqual(auditor.detect_target(apk), "android")
        self.assertEqual(auditor.detect_target(ipa), "ios")

        web = self._clean_web_dir("web_recovery")
        self.assertEqual(auditor.detect_target(web), "web")
        # Clean passes
        clean_rep = auditor.audit_target(web, "auto", extra_paths=["/opt/custom_ci_root"])
        self.assertEqual(clean_rep["status"], "PASSED")

        # Inject violation (custom extra path + sources.json) -> fails
        marker = web / "p/sources.json"
        marker.write_text('{"root":"/opt/custom_ci_root/build/x"}', encoding="utf-8")
        bad_rep = auditor.audit_target(web, "auto", extra_paths=["/opt/custom_ci_root"])
        self.assertEqual(bad_rep["status"], "FAILED")
        self.assertGreaterEqual(bad_rep["summaryByCategory"].get("sources_json", 0), 1)
        self.assertGreaterEqual(bad_rep["summaryByCategory"].get("local_path", 0), 1)

        # Remove injected violation -> next audit passes cleanly (recovery proof)
        marker.unlink()
        restored_rep = auditor.audit_target(web, "auto", extra_paths=["/opt/custom_ci_root"])
        self.assertEqual(restored_rep["status"], "PASSED")
        self.assertEqual(restored_rep["findingCount"], 0)

    def test_24_cli_exit_codes_and_report_output(self) -> None:
        apk = self._clean_apk("CliClean.apk")
        out_json = self.root / "reports/clean.json"
        rc = auditor.main(["--input", str(apk), "--out", str(out_json), "--quiet"])
        self.assertEqual(rc, 0)
        parsed = json.loads(out_json.read_text(encoding="utf-8"))
        self.assertEqual(parsed["schema"], auditor.SCHEMA)
        self.assertEqual(parsed["target"], "android")
        self.assertEqual(parsed["status"], "PASSED")
        self.assertEqual(parsed["sha256"], hashlib.sha256(apk.read_bytes()).hexdigest())

        bad_apk = self._clean_apk("CliBad.apk", extra={"assets/p/sources.json": b"{}"})
        out_bad = self.root / "reports/bad.json"
        rc_bad = auditor.main(["--target", "android", "--input", str(bad_apk), "--out", str(out_bad), "--quiet"])
        self.assertEqual(rc_bad, 1)
        parsed_bad = json.loads(out_bad.read_text(encoding="utf-8"))
        self.assertEqual(parsed_bad["status"], "FAILED")

        stderr_buf = io.StringIO()
        with contextlib.redirect_stderr(stderr_buf):
            rc_err = auditor.main(["--input", str(self.root / "does_not_exist.apk"), "--quiet"])
        self.assertEqual(rc_err, 2)
        self.assertIn("missing artifact path", stderr_buf.getvalue())

    # --- 25-32: Opt-in pinned third-party runtime provenance verification ---

    def _build_windows_managed_app(
        self,
        name: str,
        *,
        coreclr_extra_rdata: bytes = b"D:\\a\\_work\\1\\s\\src\\runtime\\src\\coreclr\\vm\\eeconfig.cpp\x00",
        coreclr_pdb: str | None = r"D:\a\_work\1\s\src\runtime\artifacts\obj\coreclr\coreclr.pdb",
    ) -> tuple[Path, Path, str]:
        app = self.root / name
        (app / "p").mkdir(parents=True, exist_ok=True)
        (app / "NovaGame.exe").write_bytes(
            build_pe64(
                exports=["NovaWinMain"],
                imports={"KERNEL32.dll": ["ExitProcess"]},
                extra_rdata=b"nova::graphics::Open\x00--play\x00",
            )
        )
        (app / "p/delivery.json").write_bytes(make_delivery_json("shipping"))
        (app / "p/catalog.json").write_text('{"assets":{}}', encoding="utf-8")

        coreclr_rel = "dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.dll"
        coreclr_path = app / coreclr_rel
        coreclr_path.parent.mkdir(parents=True, exist_ok=True)
        coreclr_bytes = build_pe64(
            exports=["coreclr_initialize", "coreclr_shutdown"],
            imports={"KERNEL32.dll": ["GetProcAddress"]},
            pdb_path=coreclr_pdb,
            extra_rdata=coreclr_extra_rdata,
        )
        coreclr_path.write_bytes(coreclr_bytes)
        return app, coreclr_path, hashlib.sha256(coreclr_bytes).hexdigest()

    def _write_provenance_manifest(self, name: str, doc: dict[str, object]) -> tuple[Path, str]:
        path = self.root / name
        raw = (json.dumps(doc, indent=2, sort_keys=True) + "\n").encode("utf-8")
        path.write_bytes(raw)
        return path, hashlib.sha256(raw).hexdigest()

    def _make_coreclr_manifest_doc(
        self,
        coreclr_sha: str,
        *,
        rel: str = "dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.dll",
        target: str = "windows",
        allowed_rule_ids: list[str] | None = None,
        allowed_prefixes: list[str] | None = None,
        authenticode_subject: str | None = "CN=.NET, O=Microsoft Corporation, L=Redmond, S=Washington, C=US",
    ) -> dict[str, object]:
        entry: dict[str, object] = {
            "sha256": coreclr_sha,
            "allowedRuleIds": allowed_rule_ids if allowed_rule_ids is not None else ["LOCAL_WORKSPACE_PATH"],
            "allowedPrefixes": allowed_prefixes if allowed_prefixes is not None else ["D:/a/_work/1/s/src/runtime/"],
        }
        if authenticode_subject is not None:
            entry["authenticodeSubject"] = authenticode_subject
        return {
            "schema": auditor.RUNTIME_PROVENANCE_SCHEMA,
            "target": target,
            "runtimeName": "Microsoft.NETCore.App",
            "runtimeVersion": "10.0.14",
            "vendor": "Microsoft Corporation",
            "files": {rel: entry},
        }

    def test_25_runtime_provenance_passes_pinned_windows_managed_and_default_still_fails(self) -> None:
        app, _coreclr_path, coreclr_sha = self._build_windows_managed_app("win_managed_prov")
        manifest_path, pin = self._write_provenance_manifest(
            "dotnet_10_0_14_provenance.json",
            self._make_coreclr_manifest_doc(coreclr_sha),
        )

        # Without --runtime-provenance: default strict isolation STILL returns FAILED (exit 1)
        default_report = auditor.audit_windows_pe(app)
        self.assertEqual(default_report["status"], "FAILED")
        self.assertGreaterEqual(default_report["findingCount"], 2)
        self.assertNotIn("runtimeProvenance", default_report)
        self.assertEqual(auditor.main(["--target", "windows", "--input", str(app), "--quiet"]), 1)

        # With --runtime-provenance: verified upstream findings are moved out -> PASSED (exit 0)
        out_json = self.root / "reports/prov_pass.json"
        rc = auditor.main(
            [
                "--target",
                "windows",
                "--input",
                str(app),
                "--runtime-provenance",
                str(manifest_path),
                pin,
                "--out",
                str(out_json),
                "--quiet",
            ]
        )
        self.assertEqual(rc, 0)
        parsed = json.loads(out_json.read_text(encoding="utf-8"))
        self.assertEqual(parsed["status"], "PASSED")
        self.assertEqual(parsed["findingCount"], 0)
        self.assertEqual(parsed["findings"], [])
        prov = parsed["runtimeProvenance"]
        self.assertEqual(prov["schema"], auditor.RUNTIME_PROVENANCE_SCHEMA)
        self.assertEqual(prov["manifestSha256"], pin)
        self.assertEqual(prov["runtimeName"], "Microsoft.NETCore.App")
        self.assertEqual(prov["runtimeVersion"], "10.0.14")
        self.assertEqual(prov["vendor"], "Microsoft Corporation")
        self.assertEqual(prov["verifiedFiles"], ["dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.dll"])
        self.assertGreaterEqual(prov["verifiedFindingCount"], 2)
        self.assertEqual(len(prov["verifiedFindings"]), prov["verifiedFindingCount"])
        for vf in prov["verifiedFindings"]:
            self.assertEqual(vf["ruleId"], "LOCAL_WORKSPACE_PATH")
            self.assertEqual(vf["runtimeName"], "Microsoft.NETCore.App")
            self.assertEqual(vf["runtimeVersion"], "10.0.14")
            self.assertEqual(vf["vendor"], "Microsoft Corporation")
            self.assertEqual(vf["fileSha256"], coreclr_sha)

        # Also works via audit_target("auto", ...)
        auto_rep = auditor.audit_target(app, "auto", runtime_provenance=(manifest_path, pin))
        self.assertEqual(auto_rep["status"], "PASSED")
        self.assertEqual(auto_rep["findingCount"], 0)

    def test_26_runtime_provenance_rejects_bad_pin_duplicate_json_and_symlink_manifest(self) -> None:
        app, _coreclr_path, coreclr_sha = self._build_windows_managed_app("win_prov_bad_manifest")
        manifest_path, pin = self._write_provenance_manifest(
            "valid_manifest.json",
            self._make_coreclr_manifest_doc(coreclr_sha),
        )

        # Wrong SHA-256 pin -> AuditInputError & CLI exit 2
        wrong_pin = "0" * 64
        with self.assertRaisesRegex(auditor.AuditInputError, "SHA-256 mismatch"):
            auditor.audit_windows_pe(app, runtime_provenance=(manifest_path, wrong_pin))
        stderr_buf = io.StringIO()
        with contextlib.redirect_stderr(stderr_buf):
            rc = auditor.main(
                [
                    "--target",
                    "windows",
                    "--input",
                    str(app),
                    "--runtime-provenance",
                    str(manifest_path),
                    wrong_pin,
                    "--quiet",
                ]
            )
        self.assertEqual(rc, 2)
        self.assertIn("SHA-256 mismatch", stderr_buf.getvalue())

        # Non-hex / uppercase pin -> AuditInputError
        with self.assertRaisesRegex(auditor.AuditInputError, "64 lowercase hex"):
            auditor.audit_windows_pe(app, runtime_provenance=(manifest_path, pin.upper()))

        # Duplicate JSON keys in manifest -> AuditInputError & CLI exit 2
        dup_raw = (
            '{"schema":"nova.library.runtime_provenance.v1","schema":"nova.library.runtime_provenance.v1",'
            '"target":"windows","runtimeName":"r","runtimeVersion":"1","vendor":"v","files":{}}'
        ).encode("utf-8")
        dup_path = self.root / "dup_manifest.json"
        dup_path.write_bytes(dup_raw)
        dup_pin = hashlib.sha256(dup_raw).hexdigest()
        with self.assertRaisesRegex(auditor.AuditInputError, "duplicate JSON key"):
            auditor.audit_windows_pe(app, runtime_provenance=(dup_path, dup_pin))
        stderr_buf = io.StringIO()
        with contextlib.redirect_stderr(stderr_buf):
            rc_dup = auditor.main(
                [
                    "--target",
                    "windows",
                    "--input",
                    str(app),
                    "--runtime-provenance",
                    str(dup_path),
                    dup_pin,
                    "--quiet",
                ]
            )
        self.assertEqual(rc_dup, 2)

        # Symlink / reparse point manifest -> AuditInputError & CLI exit 2
        link_path = self.root / "manifest_symlink.json"
        try:
            os.symlink(manifest_path, link_path)
        except OSError:
            if os.name == "nt":
                # Fallback on non-elevated Windows: NTFS junction is also a reparse point rejected by _reject_symlink
                target_dir = self.root / "junction_target"
                target_dir.mkdir()
                junction_path = self.root / "manifest_junction"
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction_path), str(target_dir)],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                if mk.returncode == 0:
                    try:
                        with self.assertRaisesRegex(auditor.AuditInputError, "symlink|reparse"):
                            auditor.audit_windows_pe(app, runtime_provenance=(junction_path, pin))
                        with contextlib.redirect_stderr(io.StringIO()):
                            self.assertEqual(
                                auditor.main(
                                    [
                                        "--target",
                                        "windows",
                                        "--input",
                                        str(app),
                                        "--runtime-provenance",
                                        str(junction_path),
                                        pin,
                                        "--quiet",
                                    ]
                                ),
                                2,
                            )
                    finally:
                        subprocess.run(
                            ["cmd", "/c", "rmdir", str(junction_path)],
                            capture_output=True,
                            text=True,
                            check=False,
                        )
        else:
            with self.assertRaisesRegex(auditor.AuditInputError, "symlink|reparse"):
                auditor.audit_windows_pe(app, runtime_provenance=(link_path, pin))
            self.assertEqual(
                auditor.main(
                    [
                        "--target",
                        "windows",
                        "--input",
                        str(app),
                        "--runtime-provenance",
                        str(link_path),
                        pin,
                        "--quiet",
                    ]
                ),
                2,
            )

    def test_27_runtime_provenance_fails_on_tampered_dll_digest_mismatch(self) -> None:
        app, coreclr_path, coreclr_sha = self._build_windows_managed_app("win_prov_tampered")
        manifest_path, pin = self._write_provenance_manifest(
            "tampered_manifest.json",
            self._make_coreclr_manifest_doc(coreclr_sha),
        )

        # Mutate 1 byte of coreclr.dll (flip last padding byte so PE stays parseable)
        raw = bytearray(coreclr_path.read_bytes())
        raw[-1] ^= 0x01
        coreclr_path.write_bytes(bytes(raw))

        report = auditor.audit_windows_pe(app, runtime_provenance=(manifest_path, pin))
        self.assertEqual(report["status"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("RUNTIME_PROVENANCE_DIGEST_MISMATCH", rule_ids)
        self.assertIn("LOCAL_WORKSPACE_PATH", rule_ids)
        self.assertEqual(report["summaryByCategory"].get("runtime_provenance"), 1)
        self.assertEqual(report["runtimeProvenance"]["verifiedFiles"], [])
        self.assertEqual(report["runtimeProvenance"]["verifiedFindingCount"], 0)

    def test_28_runtime_provenance_rejects_forbidden_debug_and_first_party_paths(self) -> None:
        app, _coreclr_path, coreclr_sha = self._build_windows_managed_app("win_prov_forbidden_paths")
        forbidden_paths = [
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/createdump.exe",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/mscordbi.dll",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/mscordaccore.dll",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/mscordaccore_amd64_amd64_10.0.14.dll",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/Microsoft.DiaSymReader.Native.amd64.dll",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.pdb",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.map",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.ilk",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.exp",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/sources.json",
            "NovaGame.exe",
            "game.dll",
            "libnova_core.so",
            "nova_runtime.dll",
            "nova_runtime.lib",
            "nova.wasm",
            "nova.js",
            "p/delivery.json",
            "q/startup.pack",
            "assets/p/delivery.json",
            "assets/q/catalog.json",
            "../outside/coreclr.dll",
            "dotnet\\shared\\coreclr.dll",
            "/dotnet/coreclr.dll",
            "C:/dotnet/coreclr.dll",
        ]
        for idx, bad_rel in enumerate(forbidden_paths):
            with self.subTest(bad_rel=bad_rel):
                mpath, mpin = self._write_provenance_manifest(
                    f"forbidden_path_{idx}.json",
                    self._make_coreclr_manifest_doc(coreclr_sha, rel=bad_rel),
                )
                with self.assertRaises(auditor.AuditInputError):
                    auditor.audit_windows_pe(app, runtime_provenance=(mpath, mpin))

    def test_29_runtime_provenance_rejects_forbidden_rule_ids_and_prefixes(self) -> None:
        app, _coreclr_path, coreclr_sha = self._build_windows_managed_app("win_prov_forbidden_rules")

        for idx, bad_rules in enumerate(
            [
                ["DEV_INSPECT_SYMBOL"],
                ["NOVA_TRACE_SYMBOL"],
                ["LOCAL_WORKSPACE_PATH", "DEV_INSPECT_SYMBOL"],
                ["PRIVATE_HEADER_LEAK"],
                [],
            ]
        ):
            with self.subTest(bad_rules=bad_rules):
                mpath, mpin = self._write_provenance_manifest(
                    f"bad_rules_{idx}.json",
                    self._make_coreclr_manifest_doc(coreclr_sha, allowed_rule_ids=bad_rules),
                )
                with self.assertRaisesRegex(auditor.AuditInputError, "allowedRuleIds"):
                    auditor.audit_windows_pe(app, runtime_provenance=(mpath, mpin))

        for idx, bad_prefixes in enumerate(
            [
                [],
                ["D:/"],
                ["C:/"],
                ["D:/a/b/"],
                ["F:/NovaEngine/"],
                ["F:/NovaEngine/build/"],
                ["C:/Users/"],
                ["C:/Users/admin/"],
                ["/Users/dev/work/"],
                ["/home/builder/"],
                ["D:/custom/ci/runner/sub/"],
            ]
        ):
            with self.subTest(bad_prefixes=bad_prefixes):
                mpath, mpin = self._write_provenance_manifest(
                    f"bad_prefixes_{idx}.json",
                    self._make_coreclr_manifest_doc(coreclr_sha, allowed_prefixes=bad_prefixes),
                )
                with self.assertRaises(auditor.AuditInputError):
                    auditor.audit_windows_pe(
                        app,
                        extra_paths=["D:/custom/ci/runner"],
                        runtime_provenance=(mpath, mpin),
                    )

    def test_30_runtime_provenance_keeps_unpinned_local_path_and_dev_inspect_in_pinned_dll(self) -> None:
        app, _coreclr_path, coreclr_sha = self._build_windows_managed_app(
            "win_prov_mixed_leak",
            coreclr_extra_rdata=(
                b"D:\\a\\_work\\1\\s\\src\\runtime\\src\\coreclr\\vm\\eeconfig.cpp\x00"
                b"F:/NovaEngine/secret.cpp\x00"
                b"novaInspect\x00"
            ),
        )
        manifest_path, pin = self._write_provenance_manifest(
            "mixed_leak_manifest.json",
            self._make_coreclr_manifest_doc(coreclr_sha),
        )

        report = auditor.audit_windows_pe(app, runtime_provenance=(manifest_path, pin))
        self.assertEqual(report["status"], "FAILED")
        # Upstream runtime paths were verified...
        self.assertGreaterEqual(report["runtimeProvenance"]["verifiedFindingCount"], 2)
        # ...while F:/NovaEngine/secret.cpp and novaInspect STAYED in findings!
        remaining_rules = {f["ruleId"] for f in report["findings"]}
        remaining_matches = {f["match"] for f in report["findings"]}
        self.assertIn("LOCAL_WORKSPACE_PATH", remaining_rules)
        self.assertIn("DEV_INSPECT_SYMBOL", remaining_rules)
        self.assertIn("F:/NovaEngine/secret.cpp", remaining_matches)
        self.assertIn("novaInspect", remaining_matches)

    def test_31_runtime_provenance_rejects_target_mismatch_and_invalid_optional_authenticode(self) -> None:
        app, _coreclr_path, coreclr_sha = self._build_windows_managed_app("win_prov_target_mismatch")

        # Manifest target == "web" used with --target windows -> AuditInputError (exit 2)
        web_manifest, web_pin = self._write_provenance_manifest(
            "web_target_manifest.json",
            self._make_coreclr_manifest_doc(coreclr_sha, target="web", authenticode_subject=None),
        )
        with self.assertRaisesRegex(auditor.AuditInputError, "target mismatch"):
            auditor.audit_windows_pe(app, runtime_provenance=(web_manifest, web_pin))
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(
                auditor.main(
                    [
                        "--target",
                        "windows",
                        "--input",
                        str(app),
                        "--runtime-provenance",
                        str(web_manifest),
                        web_pin,
                        "--quiet",
                    ]
                ),
                2,
            )

        # Empty authenticodeSubject when key is present -> rejected
        empty_auth_manifest, empty_auth_pin = self._write_provenance_manifest(
            "empty_auth_manifest.json",
            self._make_coreclr_manifest_doc(coreclr_sha, authenticode_subject="   "),
        )
        with self.assertRaisesRegex(auditor.AuditInputError, "authenticodeSubject"):
            auditor.audit_windows_pe(app, runtime_provenance=(empty_auth_manifest, empty_auth_pin))

        # Omitting authenticodeSubject on non-Windows target (e.g. Web) is valid and passes
        web = self._clean_web_dir("web_prov_ok")
        fw = web / "_framework"
        fw.mkdir()
        wasm_bytes = build_wasm(
            exports=["mono_wasm_invoke"],
            data_payload=b"\x00D:/a/_work/1/s/src/runtime/src/mono/wasm/runtime.c\x00",
        )
        (fw / "dotnet.native.wasm").write_bytes(wasm_bytes)
        wasm_sha = hashlib.sha256(wasm_bytes).hexdigest()
        # Without provenance -> FAILED
        self.assertEqual(auditor.audit_web_dir(web)["status"], "FAILED")
        # With pinned web manifest (no authenticodeSubject) -> PASSED
        web_ok_manifest, web_ok_pin = self._write_provenance_manifest(
            "web_ok_manifest.json",
            self._make_coreclr_manifest_doc(
                wasm_sha,
                rel="_framework/dotnet.native.wasm",
                target="web",
                authenticode_subject=None,
            ),
        )
        web_rep = auditor.audit_web_dir(web, runtime_provenance=(web_ok_manifest, web_ok_pin))
        self.assertEqual(web_rep["status"], "PASSED")
        self.assertEqual(web_rep["findingCount"], 0)
        self.assertEqual(web_rep["runtimeProvenance"]["verifiedFindingCount"], 1)

    # --- 32-36: Android dotnet/android hosted-CI runtime provenance & nested assembly store ---

    def _build_android_dotnet_apk(
        self,
        name: str = "NovaAndroidManaged.apk",
        *,
        monodroid_extra: bytes = b"/Users/runner/work/1/s/android/src/native/clr/host/host.cc\x00",
        store_extra: bytes = b"/Users/runner/work/1/s/android/src/Mono.A\x00",
    ) -> tuple[Path, bytes, bytes]:
        monodroid_so = build_elf64_aarch64(
            needed=["libandroid.so", "liblog.so"],
            symbols=["monodroid_runtime_init"],
            extra_rodata=monodroid_extra,
        )
        store_so = build_elf64_aarch64(
            needed=[],
            symbols=["xaba_payload"],
            extra_rodata=store_extra,
        )
        apk = self._clean_apk(
            name,
            extra={
                "lib/arm64-v8a/libmonodroid.so": monodroid_so,
                "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so": store_so,
            },
        )
        return apk, monodroid_so, store_so

    def _make_android_manifest_doc(
        self,
        files: dict[str, dict[str, object]],
    ) -> dict[str, object]:
        return {
            "schema": auditor.RUNTIME_PROVENANCE_SCHEMA,
            "target": "android",
            "runtimeName": "Microsoft.Android.Runtime.35.android-arm64",
            "runtimeVersion": "35.0.105",
            "vendor": "Microsoft Corporation",
            "files": files,
        }

    def test_32_android_runtime_provenance_passes_pinned_apk_and_default_fails(self) -> None:
        apk, monodroid_so, store_so = self._build_android_dotnet_apk("AndroidProvPass.apk")
        monodroid_sha = hashlib.sha256(monodroid_so).hexdigest()
        store_sha = hashlib.sha256(store_so).hexdigest()
        nested_dll_sha = "a" * 64

        # Default mode (no provenance) -> FAILED (exit 1)
        default_rep = auditor.audit_android_apk(apk)
        self.assertEqual(default_rep["status"], "FAILED")
        self.assertEqual(default_rep["findingCount"], 2)
        self.assertNotIn("runtimeProvenance", default_rep)
        self.assertEqual(auditor.main(["--target", "android", "--input", str(apk), "--quiet"]), 1)

        # Shared manifest including APK .so entries AND a nested assembly-store member entry
        manifest_path, pin = self._write_provenance_manifest(
            "dotnet_android_provenance.json",
            self._make_android_manifest_doc(
                {
                    "lib/arm64-v8a/libmonodroid.so": {
                        "sha256": monodroid_sha,
                        "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                        "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                    },
                    "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so": {
                        "sha256": store_sha,
                        "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                        "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                    },
                    "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so!Mono.Android.Runtime.dll": {
                        "sha256": nested_dll_sha,
                        "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                        "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                    },
                }
            ),
        )

        out_json = self.root / "reports/android_prov_pass.json"
        rc = auditor.main(
            [
                "--target",
                "android",
                "--input",
                str(apk),
                "--runtime-provenance",
                str(manifest_path),
                pin,
                "--out",
                str(out_json),
                "--quiet",
            ]
        )
        self.assertEqual(rc, 0)
        parsed = json.loads(out_json.read_text(encoding="utf-8"))
        self.assertEqual(parsed["status"], "PASSED")
        self.assertEqual(parsed["findingCount"], 0)
        self.assertEqual(parsed["findings"], [])
        prov = parsed["runtimeProvenance"]
        self.assertEqual(prov["verifiedFindingCount"], 2)
        self.assertEqual(
            prov["verifiedFiles"],
            [
                "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so",
                "lib/arm64-v8a/libmonodroid.so",
            ],
        )

    def test_33_android_runtime_provenance_fails_on_tampered_monodroid_so(self) -> None:
        apk, monodroid_so, store_so = self._build_android_dotnet_apk("AndroidProvTamperBase.apk")
        monodroid_sha = hashlib.sha256(monodroid_so).hexdigest()
        store_sha = hashlib.sha256(store_so).hexdigest()
        manifest_path, pin = self._write_provenance_manifest(
            "dotnet_android_tamper.json",
            self._make_android_manifest_doc(
                {
                    "lib/arm64-v8a/libmonodroid.so": {
                        "sha256": monodroid_sha,
                        "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                        "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                    },
                    "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so": {
                        "sha256": store_sha,
                        "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                        "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                    },
                }
            ),
        )

        # Flip 1 byte in libmonodroid.so ELF while keeping it structurally valid
        tampered_monodroid = bytearray(monodroid_so)
        tampered_monodroid[monodroid_so.index(b"host.cc")] ^= 0x01
        tampered_apk = self._clean_apk(
            "AndroidProvTampered.apk",
            extra={
                "lib/arm64-v8a/libmonodroid.so": bytes(tampered_monodroid),
                "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so": store_so,
            },
        )
        report = auditor.audit_android_apk(tampered_apk, runtime_provenance=(manifest_path, pin))
        self.assertEqual(report["status"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("RUNTIME_PROVENANCE_DIGEST_MISMATCH", rule_ids)
        self.assertIn("LOCAL_WORKSPACE_PATH", rule_ids)
        self.assertEqual(
            report["runtimeProvenance"]["verifiedFiles"],
            ["lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"],
        )
        self.assertEqual(report["runtimeProvenance"]["verifiedFindingCount"], 1)

    def test_34_android_runtime_provenance_rejects_broad_or_non_runner_users_prefixes(self) -> None:
        apk, monodroid_so, _store_so = self._build_android_dotnet_apk("AndroidProvBadPrefix.apk")
        monodroid_sha = hashlib.sha256(monodroid_so).hexdigest()

        rejected_prefixes = [
            "/Users/runner/",
            "/Users/runner/Desktop/",
            "/Users/runner/work/",
            "/Users/runner/work/1/",
            "/Users/runner/work/1/s/",
            "/Users/runner/work/1/s/android/",
            "/Users/runner/work/1/s/android//",
            "/Users/runner/work/1/s/android/.",
            "/Users/runner/work/1/s/android/src/../../other/",
            "/Users/alice/work/1/s/android/src/",
            "/Users/admin/work/1/s/android/src/",
            "/home/runner/work/1/s/android/src/",
            "F:/NovaEngine/shells/android/",
            "C:/Users/runner/work/1/s/android/src/",
        ]
        for idx, bad_prefix in enumerate(rejected_prefixes):
            with self.subTest(bad_prefix=bad_prefix):
                mpath, mpin = self._write_provenance_manifest(
                    f"android_bad_prefix_{idx}.json",
                    self._make_android_manifest_doc(
                        {
                            "lib/arm64-v8a/libmonodroid.so": {
                                "sha256": monodroid_sha,
                                "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                                "allowedPrefixes": [bad_prefix],
                            }
                        }
                    ),
                )
                with self.assertRaises(auditor.AuditInputError):
                    auditor.audit_android_apk(apk, runtime_provenance=(mpath, mpin))
                with contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(
                        auditor.main(
                            [
                                "--target",
                                "android",
                                "--input",
                                str(apk),
                                "--runtime-provenance",
                                str(mpath),
                                mpin,
                                "--quiet",
                            ]
                        ),
                        2,
                    )

        # Even a valid hosted-CI runner prefix is rejected when it overlaps caller --extra-path
        ok_mpath, ok_mpin = self._write_provenance_manifest(
            "android_extra_overlap.json",
            self._make_android_manifest_doc(
                {
                    "lib/arm64-v8a/libmonodroid.so": {
                        "sha256": monodroid_sha,
                        "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                        "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                    }
                }
            ),
        )
        with self.assertRaisesRegex(auditor.AuditInputError, "overlaps --extra-path"):
            auditor.audit_android_apk(
                apk,
                extra_paths=["/Users/runner/work/1/s/android"],
                runtime_provenance=(ok_mpath, ok_mpin),
            )

    def test_35_android_runtime_provenance_rejects_first_party_and_invalid_nested_keys(self) -> None:
        apk, monodroid_so, _store_so = self._build_android_dotnet_apk("AndroidProvBadKeys.apk")
        dummy_sha = hashlib.sha256(monodroid_so).hexdigest()

        store = "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"
        forbidden_keys = [
            "lib/arm64-v8a/libnova_android_host.so",
            "NovaAndroid.dll",
            "NovaAndroid.r2r.dll",
            f"{store}!NovaAndroid.dll",
            f"{store}!NovaAndroid.r2r.dll",
            f"{store}!Game.dll",
            f"{store}!nova_runtime.dll",
            f"{store}!libnova_android_host.dll",
            f"{store}!mscordbi.dll",
            f"{store}!mscordaccore.dll",
            f"{store}!mscordaccore_arm64.dll",
            f"{store}!Microsoft.DiaSymReader.Native.arm64.dll",
            f"{store}!Mono.Android.Runtime.pdb",
            f"{store}!sub/Mono.Android.Runtime.dll",
            f"{store}!..Mono.Android.Runtime.dll",
            f"{store}!.Mono.Android.Runtime.dll",
            f"{store}!Mono.Android.Runtime.dll!pdb",
            "lib/arm64-v8a/libmonodroid.so!Mono.Android.Runtime.dll",
        ]
        for idx, bad_key in enumerate(forbidden_keys):
            with self.subTest(bad_key=bad_key):
                mpath, mpin = self._write_provenance_manifest(
                    f"android_bad_key_{idx}.json",
                    self._make_android_manifest_doc(
                        {
                            bad_key: {
                                "sha256": dummy_sha,
                                "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                                "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                            }
                        }
                    ),
                )
                with self.assertRaises(auditor.AuditInputError):
                    auditor.audit_android_apk(apk, runtime_provenance=(mpath, mpin))
                with contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(
                        auditor.main(
                            [
                                "--target",
                                "android",
                                "--input",
                                str(apk),
                                "--runtime-provenance",
                                str(mpath),
                                mpin,
                                "--quiet",
                            ]
                        ),
                        2,
                    )

    def test_36_nested_assembly_store_member_pdb_verified_via_helper_api(self) -> None:
        store = "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"
        member_key = f"{store}!Mono.Android.Runtime.dll"
        member_sha = "1" * 64
        store_sha = "2" * 64

        mpath, mpin = self._write_provenance_manifest(
            "android_nested_helper.json",
            self._make_android_manifest_doc(
                {
                    store: {
                        "sha256": store_sha,
                        "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                        "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                    },
                    member_key: {
                        "sha256": member_sha,
                        "allowedRuleIds": ["LOCAL_WORKSPACE_PATH"],
                        "allowedPrefixes": ["/Users/runner/work/1/s/android/src/"],
                    },
                }
            ),
        )
        provenance = auditor.load_runtime_provenance((mpath, mpin), expected_target="android")

        findings = [
            auditor.Finding(
                ruleId="LOCAL_WORKSPACE_PATH",
                category="local_path",
                location=f"{member_key}!pdb",
                match="/Users/runner/work/1/s/android/src/Mono.Android/obj/Mono.Android.Runtime.pdb",
                detail="forbidden local POSIX home directory path",
                encoding="pe-codeview",
            ),
            auditor.Finding(
                ruleId="LOCAL_WORKSPACE_PATH",
                category="local_path",
                location=member_key,
                match="/Users/runner/work/1/s/android/src/Mono.Android/Runtime.cs",
                detail="forbidden local POSIX home directory path",
                encoding="ascii",
            ),
        ]
        remaining, prov_report = auditor.apply_runtime_provenance(
            findings,
            file_digests={member_key: member_sha},
            provenance=provenance,
        )
        self.assertEqual(remaining, [])
        self.assertEqual(prov_report["verifiedFiles"], [member_key])
        self.assertEqual(prov_report["verifiedFindingCount"], 2)

        # Ensure outer store provenance NEVER exempts an unpinned sibling (e.g. NovaAndroid.dll!pdb)
        sibling_finding = auditor.Finding(
            ruleId="LOCAL_WORKSPACE_PATH",
            category="local_path",
            location=f"{store}!NovaAndroid.dll!pdb",
            match="/Users/runner/work/1/s/android/src/fake.pdb",
            detail="forbidden local POSIX home directory path",
            encoding="pe-codeview",
        )
        remaining_sib, _ = auditor.apply_runtime_provenance(
            [sibling_finding],
            file_digests={store: store_sha, member_key: member_sha},
            provenance=provenance,
        )
        self.assertEqual(remaining_sib, [sibling_finding])

        # Tampered nested assembly digest produces RUNTIME_PROVENANCE_DIGEST_MISMATCH
        remaining_bad, prov_bad = auditor.apply_runtime_provenance(
            findings,
            file_digests={member_key: "f" * 64},
            provenance=provenance,
        )
        self.assertEqual(prov_bad["verifiedFiles"], [])
        self.assertEqual(prov_bad["verifiedFindingCount"], 0)
        self.assertIn("RUNTIME_PROVENANCE_DIGEST_MISMATCH", {f.ruleId for f in remaining_bad})
        self.assertIn("LOCAL_WORKSPACE_PATH", {f.ruleId for f in remaining_bad})


if __name__ == "__main__":
    unittest.main()
