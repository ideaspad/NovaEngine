"""Unit, negative, and live-APK smoke tests for tests/library/audit/check_binary_surface.py."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zipfile

_AUDIT_DIR = Path(__file__).resolve().parent
if str(_AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(_AUDIT_DIR))

import check_binary_surface as surface  # noqa: E402
from historical_inputs import android_inputs

LIVE_ANDROID_RUNS = android_inputs()[0]


# ============================================================================
# Synthetic Pure-Python Binary Builders
# ============================================================================

def _build_pe(
    *,
    machine: int = 0x8664,
    bits: int = 64,
    imports: tuple[str, ...] = ("KERNEL32.dll", "d3d12.dll", "dxgi.dll"),
    delay_imports: tuple[str, ...] = (),
    pdb_path: str | None = None,
    extra_sections: tuple[str, ...] = (),
) -> bytes:
    """Build a minimal valid PE32/PE32+ image with import table, optional delay imports, and CodeView RSDS."""
    dos = bytearray(0x80)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 0x80)

    rdata_rva = 0x2000
    rdata_raw = 0x400
    rdata = bytearray()

    # Import table at start of .rdata
    imp_rva = 0
    imp_size = 0
    if imports:
        imp_rva = rdata_rva + len(rdata)
        desc_count = len(imports) + 1
        desc_off = len(rdata)
        rdata.extend(bytes(desc_count * 20))
        for idx, dll in enumerate(imports):
            name_rva = rdata_rva + len(rdata)
            rdata.extend(dll.encode("ascii") + b"\x00")
            struct.pack_into("<IIIII", rdata, desc_off + idx * 20, 0x2F00, 0, 0, name_rva, 0x2F80)
        imp_size = desc_count * 20

    # Delay-load import table
    dl_rva = 0
    dl_size = 0
    if delay_imports:
        dl_rva = rdata_rva + len(rdata)
        desc_count = len(delay_imports) + 1
        desc_off = len(rdata)
        rdata.extend(bytes(desc_count * 32))
        for idx, dll in enumerate(delay_imports):
            name_rva = rdata_rva + len(rdata)
            rdata.extend(dll.encode("ascii") + b"\x00")
            struct.pack_into("<IIIIIIII", rdata, desc_off + idx * 32, 1, name_rva, 0, 0, 0, 0, 0, 0)
        dl_size = desc_count * 32

    # CodeView RSDS debug directory
    dbg_rva = 0
    dbg_size = 0
    if pdb_path is not None:
        cv_payload = b"RSDS" + bytes(16) + struct.pack("<I", 1) + pdb_path.encode("utf-8") + b"\x00"
        cv_off = len(rdata)
        rdata.extend(cv_payload)
        dbg_rva = rdata_rva + len(rdata)
        dbg_size = 28
        rdata.extend(
            struct.pack(
                "<IIHHIIII",
                0,
                0,
                0,
                0,
                surface.PE_DEBUG_TYPE_CODEVIEW,
                len(cv_payload),
                rdata_rva + cv_off,
                rdata_raw + cv_off,
            )
        )

    sec_specs: list[tuple[str, int, int, int, int]] = [
        (".text", 0x1000, 0x200, 0x200, 0x200),
        (".rdata", rdata_rva, max(len(rdata), 0x200), rdata_raw, max(len(rdata), 0x200)),
    ]
    next_rva = 0x4000
    next_raw = rdata_raw + max(len(rdata), 0x200)
    for extra in extra_sections:
        sec_specs.append((extra, next_rva, 0x100, next_raw, 0x100))
        next_rva += 0x1000
        next_raw += 0x100

    opt_size = 240 if bits == 64 else 224
    opt = bytearray(opt_size)
    struct.pack_into("<H", opt, 0, 0x20B if bits == 64 else 0x10B)
    struct.pack_into("<H", opt, 68, 2)  # WINDOWS_GUI
    dd_count_off = 108 if bits == 64 else 92
    dd_off = 112 if bits == 64 else 96
    struct.pack_into("<I", opt, dd_count_off, 16)
    struct.pack_into("<II", opt, dd_off + 1 * 8, imp_rva, imp_size)
    struct.pack_into("<II", opt, dd_off + 6 * 8, dbg_rva, dbg_size)
    struct.pack_into("<II", opt, dd_off + 13 * 8, dl_rva, dl_size)

    pe_hdr = b"PE\x00\x00" + struct.pack("<HHIIIHH", machine, len(sec_specs), 0, 0, 0, opt_size, 0x0022)
    sec_tbl = bytearray()
    for sname, vaddr, vsize, raw_ptr, raw_sz in sec_specs:
        name_bytes = sname.encode("ascii")[:8].ljust(8, b"\x00")
        sec_tbl.extend(name_bytes + struct.pack("<IIIIIIHHI", vsize, vaddr, raw_sz, raw_ptr, 0, 0, 0, 0, 0x40000040))

    total_len = next_raw
    img = bytearray(total_len)
    img[0 : len(dos)] = dos
    img[0x80 : 0x80 + len(pe_hdr)] = pe_hdr
    img[0x80 + len(pe_hdr) : 0x80 + len(pe_hdr) + len(opt)] = opt
    sec_start = 0x80 + len(pe_hdr) + len(opt)
    img[sec_start : sec_start + len(sec_tbl)] = sec_tbl
    img[rdata_raw : rdata_raw + len(rdata)] = rdata
    return bytes(img)


def _build_elf64(
    *,
    e_machine: int = 183,
    ei_class: int = 2,
    needed: tuple[str, ...] = ("libc.so", "libm.so", "libdl.so", "liblog.so", "libandroid.so", "libEGL.so", "libGLESv3.so"),
    rpath: str | None = None,
    extra_sections: tuple[str, ...] = (),
    strip_section_headers: bool = False,
) -> bytes:
    """Build a minimal valid ELF64 (or ELF32 negative test) shared library with DT_NEEDED and optional debug sections."""
    if ei_class == 1:
        # Minimal ELF32 header for negative 32-bit test
        hdr = bytearray(52)
        hdr[0:4] = b"\x7fELF"
        hdr[4] = 1
        hdr[5] = 1
        hdr[6] = 1
        struct.pack_into("<HHI", hdr, 16, 3, e_machine, 1)
        return bytes(hdr)

    dynstr = bytearray(b"\x00")
    needed_offs: list[int] = []
    for lib in needed:
        needed_offs.append(len(dynstr))
        dynstr.extend(lib.encode("utf-8") + b"\x00")
    rpath_off = None
    if rpath is not None:
        rpath_off = len(dynstr)
        dynstr.extend(rpath.encode("utf-8") + b"\x00")

    # Layout:
    # 0x000: ELF64 header (64 B)
    # 0x040: Program headers (2 * 56 = 112 B: PT_LOAD + PT_DYNAMIC)
    # 0x100: .dynstr
    # 0x300: .dynamic
    # 0x500: .shstrtab
    # 0x700: Section headers (if not stripped)
    dynstr_off = 0x100
    dynamic_off = 0x300
    shstr_off = 0x500
    shoff = 0x700

    dynamic = bytearray()
    dynamic.extend(struct.pack("<qQ", surface.DT_STRTAB, dynstr_off))
    dynamic.extend(struct.pack("<qQ", surface.DT_STRSZ, len(dynstr)))
    for off in needed_offs:
        dynamic.extend(struct.pack("<qQ", surface.DT_NEEDED, off))
    if rpath_off is not None:
        dynamic.extend(struct.pack("<qQ", surface.DT_RUNPATH, rpath_off))
    dynamic.extend(struct.pack("<qQ", surface.DT_NULL, 0))

    shstr = bytearray(b"\x00")
    sec_defs: list[tuple[int, int, int, int, int]] = [(0, 0, 0, 0, 0)]  # SHT_NULL

    def _add_sec(name: str, sh_type: int, off: int, sz: int, link: int = 0) -> int:
        name_off = len(shstr)
        shstr.extend(name.encode("utf-8") + b"\x00")
        sec_defs.append((name_off, sh_type, off, sz, link))
        return len(sec_defs) - 1

    dynstr_idx = _add_sec(".dynstr", 3, dynstr_off, len(dynstr))
    _add_sec(".dynamic", surface.SHT_DYNAMIC, dynamic_off, len(dynamic), dynstr_idx)
    for extra in extra_sections:
        _add_sec(extra, 1, 0x600, 16)
    shstr_idx = _add_sec(".shstrtab", 3, shstr_off, 0)
    # Patch shstrtab size after adding its own name
    n_off, s_type, s_off, _, s_link = sec_defs[shstr_idx]
    sec_defs[shstr_idx] = (n_off, s_type, s_off, len(shstr), s_link)

    total_len = (shoff + len(sec_defs) * 64) if not strip_section_headers else 0x500
    buf = bytearray(total_len)

    # ELF64 header
    buf[0:4] = b"\x7fELF"
    buf[4] = 2  # ELFCLASS64
    buf[5] = 1  # ELFDATA2LSB
    buf[6] = 1  # EV_CURRENT
    struct.pack_into(
        "<HHIQQQIHHHHHH",
        buf,
        16,
        3,  # ET_DYN
        e_machine,
        1,
        0,
        0x40,  # e_phoff
        0 if strip_section_headers else shoff,
        0,
        64,
        56,
        2,
        64,
        0 if strip_section_headers else len(sec_defs),
        0 if strip_section_headers else shstr_idx,
    )
    # PT_LOAD covering whole file at vaddr == file offset
    struct.pack_into("<IIQQQQQQ", buf, 0x40, surface.PT_LOAD, 5, 0, 0, 0, total_len, total_len, 0x1000)
    # PT_DYNAMIC
    struct.pack_into("<IIQQQQQQ", buf, 0x40 + 56, surface.PT_DYNAMIC, 6, dynamic_off, dynamic_off, dynamic_off, len(dynamic), len(dynamic), 8)

    buf[dynstr_off : dynstr_off + len(dynstr)] = dynstr
    buf[dynamic_off : dynamic_off + len(dynamic)] = dynamic
    if not strip_section_headers:
        buf[shstr_off : shstr_off + len(shstr)] = shstr
        for idx, (sn, st, so, ss, sl) in enumerate(sec_defs):
            struct.pack_into("<IIQQQQIIQQ", buf, shoff + idx * 64, sn, st, 0, 0, so, ss, sl, 0, 8, 0)
    return bytes(buf)


def _build_macho64(
    *,
    cputype: int = 0x0100000C,
    filetype: int = 2,
    platform_id: int = 2,
    minos: tuple[int, int, int] = (15, 0, 0),
    dylibs: tuple[str, ...] = ("/usr/lib/libSystem.B.dylib", "/System/Library/Frameworks/Metal.framework/Metal"),
    rpaths: tuple[str, ...] = (),
    include_dwarf: bool = False,
    stab_count: int = 0,
) -> bytes:
    """Build a minimal valid 64-bit little-endian Mach-O binary."""
    cmds = bytearray()
    ncmds = 0

    def _pad8(b: bytes) -> bytes:
        rem = len(b) % 8
        return b if rem == 0 else b + bytes(8 - rem)

    # LC_BUILD_VERSION
    packed_minos = (minos[0] << 16) | (minos[1] << 8) | minos[2]
    cmds.extend(struct.pack("<IIIIII", surface.LC_BUILD_VERSION, 24, platform_id, packed_minos, packed_minos, 0))
    ncmds += 1

    # LC_LOAD_DYLIB
    for dylib in dylibs:
        raw_str = _pad8(dylib.encode("utf-8") + b"\x00")
        cmdsize = 24 + len(raw_str)
        cmds.extend(struct.pack("<IIIIII", surface.LC_LOAD_DYLIB, cmdsize, 24, 0, 0x00010000, 0x00010000))
        cmds.extend(raw_str)
        ncmds += 1

    # LC_RPATH
    for rp in rpaths:
        raw_str = _pad8(rp.encode("utf-8") + b"\x00")
        cmdsize = 12 + len(raw_str)
        # Align total cmdsize to 8 bytes
        total_sz = (cmdsize + 7) & ~7
        cmds.extend(struct.pack("<III", surface.LC_RPATH, total_sz, 12))
        cmds.extend((rp.encode("utf-8") + b"\x00").ljust(total_sz - 12, b"\x00"))
        ncmds += 1

    # Optional __DWARF LC_SEGMENT_64
    if include_dwarf:
        seg = bytearray(72 + 80)
        struct.pack_into("<II", seg, 0, surface.LC_SEGMENT_64, len(seg))
        seg[8:15] = b"__DWARF"
        struct.pack_into("<I", seg, 64, 1)
        seg[72 : 72 + 12] = b"__debug_info"
        seg[72 + 16 : 72 + 23] = b"__DWARF"
        cmds.extend(seg)
        ncmds += 1

    # Optional LC_SYMTAB with N_STAB debug entries
    extra_tail = bytearray()
    if stab_count > 0:
        symoff = 32 + len(cmds) + 24
        cmds.extend(struct.pack("<IIIIII", surface.LC_SYMTAB, 24, symoff, stab_count, symoff + stab_count * 16, 4))
        ncmds += 1
        for _ in range(stab_count):
            # nlist_64: n_strx(4), n_type(1=0x64 N_SO), n_sect(1), n_desc(2), n_value(8)
            extra_tail.extend(struct.pack("<IBBHQ", 0, 0x64, 0, 0, 0))
        extra_tail.extend(b"\x00\x00\x00\x00")

    hdr = struct.pack("<IIIIIIII", surface.MACHO_MAGIC_64_LE, cputype, 0, filetype, ncmds, len(cmds), 0, 0)
    return hdr + bytes(cmds) + bytes(extra_tail)


def _uleb(value: int) -> bytes:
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
    b = text.encode("utf-8")
    return _uleb(len(b)) + b


def _wasm_section(sec_id: int, payload: bytes) -> bytes:
    return bytes([sec_id]) + _uleb(len(payload)) + payload


def _build_wasm(
    *,
    version: int = 1,
    imports: tuple[tuple[str, str], ...] = (("env", "glClear"),),
    exports: tuple[str, ...] = ("memory", "NovaWebTick"),
    custom_sections: tuple[str, ...] = (),
    memory64: bool = False,
) -> bytes:
    """Build a minimal valid WebAssembly v1 binary with imports, exports, memory, and custom sections."""
    out = bytearray(b"\x00asm" + struct.pack("<I", version))

    # Import section (id=2): func imports pointing to type 0
    if imports:
        payload = bytearray(_uleb(len(imports)))
        for mod, field in imports:
            payload.extend(_wasm_str(mod) + _wasm_str(field) + b"\x00\x00")
        out.extend(_wasm_section(2, bytes(payload)))

    # Memory section (id=5)
    mem_flags = 0x04 if memory64 else 0x00
    out.extend(_wasm_section(5, _uleb(1) + bytes([mem_flags]) + _uleb(1)))

    # Export section (id=7)
    if exports:
        payload = bytearray(_uleb(len(exports)))
        for idx, ename in enumerate(exports):
            payload.extend(_wasm_str(ename) + b"\x00" + _uleb(idx))
        out.extend(_wasm_section(7, bytes(payload)))

    # Custom sections (id=0)
    for cname in custom_sections:
        out.extend(_wasm_section(0, _wasm_str(cname) + b"\x00"))

    return bytes(out)


# ============================================================================
# Unit & Negative Tests
# ============================================================================

class PeBinarySurfaceTests(unittest.TestCase):
    def test_valid_x64_shipping_pe_passes(self) -> None:
        pe = _build_pe()
        report = surface.audit_binary_bytes(pe, name="NovaGame.exe", profile="shipping", language="native")
        self.assertTrue(report.ok, f"findings={report.findings}")
        self.assertEqual(report.binaries[0].arch, "x86_64")
        self.assertEqual(report.binaries[0].imports, ("KERNEL32.dll", "d3d12.dll", "dxgi.dll"))

    def test_pe_32bit_architecture_rejected(self) -> None:
        pe = _build_pe(machine=0x014C, bits=32)
        report = surface.audit_binary_bytes(pe, name="NovaGame32.exe", profile="shipping")
        self.assertFalse(report.ok)
        self.assertIn("pe_invalid_architecture", {f.code for f in report.findings})

    def test_pe_debug_crt_rejected_in_shipping_allowed_in_development(self) -> None:
        pe = _build_pe(imports=("KERNEL32.dll", "vcruntime140d.dll"))
        ship = surface.audit_binary_bytes(pe, name="NovaGame.exe", profile="shipping")
        self.assertFalse(ship.ok)
        self.assertIn("pe_forbidden_import", {f.code for f in ship.findings})

        dev = surface.audit_binary_bytes(pe, name="NovaGame.exe", profile="development")
        self.assertTrue(dev.ok, f"findings={dev.findings}")

    def test_pe_delay_load_renderdoc_rejected_in_shipping(self) -> None:
        pe = _build_pe(delay_imports=("renderdoc.dll",))
        report = surface.audit_binary_bytes(pe, name="NovaGame.exe", profile="shipping")
        self.assertFalse(report.ok)
        self.assertIn("pe_forbidden_import", {f.code for f in report.findings})

    def test_pe_native_importing_hostfxr_rejected(self) -> None:
        pe = _build_pe(imports=("KERNEL32.dll", "hostfxr.dll"))
        report = surface.audit_binary_bytes(pe, name="NovaGame.exe", profile="shipping", language="native")
        self.assertFalse(report.ok)
        self.assertIn("pe_native_vm_import", {f.code for f in report.findings})

    def test_pe_shipping_pdb_workspace_path_leak_rejected_allowed_in_dev(self) -> None:
        pe = _build_pe(pdb_path=r"F:\NovaEngine\build\NovaGame.pdb")
        ship = surface.audit_binary_bytes(pe, name="NovaGame.exe", profile="shipping")
        self.assertFalse(ship.ok)
        self.assertIn("pe_shipping_pdb_path_leak", {f.code for f in ship.findings})

        dev = surface.audit_binary_bytes(pe, name="NovaGame.exe", profile="development")
        self.assertTrue(dev.ok, f"findings={dev.findings}")

    def test_pe_shipping_debug_section_rejected(self) -> None:
        pe = _build_pe(extra_sections=(".debug_i",))
        report = surface.audit_binary_bytes(pe, name="NovaGame.exe", profile="shipping")
        self.assertFalse(report.ok)
        self.assertIn("pe_shipping_debug_sections", {f.code for f in report.findings})


class ElfBinarySurfaceTests(unittest.TestCase):
    def test_valid_arm64_gles3_and_vulkan_elfs_pass(self) -> None:
        gles_elf = _build_elf64()
        r1 = surface.audit_binary_bytes(gles_elf, name="libnova_android_host.so", profile="shipping", backend="gles3")
        self.assertTrue(r1.ok, f"findings={r1.findings}")

        vk_elf = _build_elf64(needed=("libc.so", "libm.so", "libdl.so", "liblog.so", "libandroid.so", "libvulkan.so"))
        r2 = surface.audit_binary_bytes(vk_elf, name="libnova_android_host.so", profile="shipping", backend="vulkan")
        self.assertTrue(r2.ok, f"findings={r2.findings}")

    def test_stripped_elf_falls_back_to_pt_dynamic(self) -> None:
        elf = _build_elf64(strip_section_headers=True)
        report = surface.audit_binary_bytes(elf, name="stripped.so", profile="shipping", backend="gles3")
        self.assertTrue(report.ok, f"findings={report.findings}")
        self.assertTrue(report.binaries[0].metadata["stripped_section_headers"])
        self.assertIn("libGLESv3.so", report.binaries[0].imports)

    def test_elf_wrong_arch_and_32bit_rejected(self) -> None:
        x64 = _build_elf64(e_machine=62)
        r1 = surface.audit_binary_bytes(x64, name="x64.so", profile="shipping")
        self.assertFalse(r1.ok)
        self.assertIn("elf_invalid_architecture", {f.code for f in r1.findings})

        arm32 = _build_elf64(e_machine=40, ei_class=1)
        r2 = surface.audit_binary_bytes(arm32, name="arm32.so", profile="shipping")
        self.assertFalse(r2.ok)
        self.assertIn("elf_not_64bit", {f.code for f in r2.findings})

    def test_elf_backend_conflict_and_unapproved_needed_rejected(self) -> None:
        mixed = _build_elf64(needed=("libc.so", "libEGL.so", "libGLESv3.so", "libvulkan.so", "librogue.so"))
        report = surface.audit_binary_bytes(mixed, name="host.so", profile="shipping", backend="gles3")
        codes = {f.code for f in report.findings}
        self.assertIn("elf_backend_library_conflict", codes)
        self.assertIn("elf_unapproved_needed", codes)

    def test_elf_shipping_debug_sections_and_rpath_leak_rejected_allowed_in_dev(self) -> None:
        elf = _build_elf64(extra_sections=(".debug_info", ".debug_line"), rpath="F:/NovaEngine/out")
        ship = surface.audit_binary_bytes(elf, name="host.so", profile="shipping", backend="gles3")
        codes = {f.code for f in ship.findings}
        self.assertIn("elf_shipping_debug_sections", codes)
        self.assertIn("elf_shipping_rpath_leak", codes)

        dev = surface.audit_binary_bytes(elf, name="host.so", profile="development", backend="gles3")
        self.assertTrue(dev.ok, f"findings={dev.findings}")

    def test_elf_native_vm_import_rejected(self) -> None:
        elf = _build_elf64(needed=("libc.so", "libcoreclr.so"))
        report = surface.audit_binary_bytes(elf, name="host.so", profile="shipping", language="native")
        self.assertIn("elf_native_vm_import", {f.code for f in report.findings})

    def test_elf_gnu_debuglink_forbidden_on_host_allowed_on_vendor_runtime(self) -> None:
        host_with_link = _build_elf64(extra_sections=(".gnu_debuglink",))
        r_host = surface.audit_binary_bytes(host_with_link, name="libnova_android_host.so", profile="shipping", backend="gles3")
        self.assertFalse(r_host.ok)
        self.assertIn("elf_shipping_debug_sections", {f.code for f in r_host.findings})
        self.assertEqual(r_host.binaries[0].metadata["gnu_debuglink_sections"], [".gnu_debuglink"])

        vendor_with_link = surface.parse_elf(_build_elf64(needed=("libc.so",), extra_sections=(".gnu_debuglink",)), name="libcoreclr.so")
        vendor_findings = surface.audit_binary_info(
            vendor_with_link,
            profile="shipping",
            language="managed",
            is_host_binary=False,
        )
        self.assertEqual(vendor_findings, [])
        self.assertEqual(vendor_with_link.metadata["gnu_debuglink_sections"], [".gnu_debuglink"])

        vendor_with_dwarf = surface.parse_elf(_build_elf64(needed=("libc.so",), extra_sections=(".debug_info",)), name="libcoreclr.so")
        dwarf_findings = surface.audit_binary_info(
            vendor_with_dwarf,
            profile="shipping",
            language="managed",
            is_host_binary=False,
        )
        self.assertIn("elf_shipping_debug_sections", {f.code for f in dwarf_findings})


class MachoBinarySurfaceTests(unittest.TestCase):
    def test_valid_ios_arm64_metal_macho_passes(self) -> None:
        macho = _build_macho64()
        report = surface.audit_binary_bytes(macho, name="NovaGame", profile="shipping", backend="metal")
        self.assertTrue(report.ok, f"findings={report.findings}")
        self.assertEqual(report.binaries[0].arch, "arm64")
        self.assertEqual(report.binaries[0].metadata["minos"], [15, 0, 0])

    def test_macho_fat_binary_rejected(self) -> None:
        fat = struct.pack(">II", 0xCAFEBABE, 2) + struct.pack(">IIIII", 0x0100000C, 0, 0, 0, 0) + struct.pack(">IIIII", 0x01000007, 0, 0, 0, 0)
        report = surface.audit_binary_bytes(fat, name="NovaGame", profile="shipping", backend="metal")
        self.assertFalse(report.ok)
        self.assertIn("macho_fat_binary_forbidden", {f.code for f in report.findings})

    def test_macho_simulator_and_low_minos_and_x86_64_rejected(self) -> None:
        sim = _build_macho64(cputype=0x01000007, platform_id=7, minos=(14, 0, 0))
        report = surface.audit_binary_bytes(sim, name="NovaGame", profile="shipping", backend="metal")
        codes = {f.code for f in report.findings}
        self.assertIn("macho_invalid_architecture", codes)
        self.assertIn("macho_simulator_platform_forbidden", codes)
        self.assertIn("macho_minos_too_low", codes)

    def test_macho_non_system_dylib_rpath_and_opengles_rejected(self) -> None:
        bad = _build_macho64(
            dylibs=(
                "/usr/lib/libSystem.B.dylib",
                "@rpath/libcustom.dylib",
                "/System/Library/Frameworks/OpenGLES.framework/OpenGLES",
            ),
            rpaths=("@executable_path/Frameworks",),
        )
        report = surface.audit_binary_bytes(bad, name="NovaGame", profile="shipping", backend="metal")
        codes = {f.code for f in report.findings}
        self.assertIn("macho_non_system_dylib", codes)
        self.assertIn("macho_forbidden_dylib", codes)
        self.assertIn("macho_rpath_forbidden", codes)
        self.assertIn("macho_missing_metal_framework", codes)

    def test_macho_shipping_dwarf_and_stabs_rejected_allowed_in_dev(self) -> None:
        dbg = _build_macho64(include_dwarf=True, stab_count=2)
        ship = surface.audit_binary_bytes(dbg, name="NovaGame", profile="shipping", backend="metal")
        codes = {f.code for f in ship.findings}
        self.assertIn("macho_shipping_debug_sections", codes)
        self.assertIn("macho_shipping_stab_symbols", codes)

        dev = surface.audit_binary_bytes(dbg, name="NovaGame", profile="development", backend="metal")
        self.assertTrue(dev.ok, f"findings={dev.findings}")


class WasmBinarySurfaceTests(unittest.TestCase):
    def test_valid_shipping_wasm32_passes(self) -> None:
        wasm = _build_wasm(custom_sections=("producers",))
        report = surface.audit_binary_bytes(wasm, name="nova.wasm", profile="shipping", language="native")
        self.assertTrue(report.ok, f"findings={report.findings}")
        self.assertEqual(report.binaries[0].arch, "wasm32")
        self.assertEqual(report.binaries[0].imports, ("env.glClear",))

    def test_wasm_shipping_debug_sections_rejected_allowed_in_dev(self) -> None:
        wasm = _build_wasm(custom_sections=("name", "sourceMappingURL", ".debug_info"))
        ship = surface.audit_binary_bytes(wasm, name="nova.wasm", profile="shipping")
        self.assertFalse(ship.ok)
        self.assertIn("wasm_shipping_debug_sections", {f.code for f in ship.findings})

        dev = surface.audit_binary_bytes(wasm, name="nova.wasm", profile="development")
        self.assertTrue(dev.ok, f"findings={dev.findings}")

    def test_wasm_shipping_dev_exports_and_native_vm_symbols_rejected(self) -> None:
        wasm = _build_wasm(
            imports=(("env", "novaTraceEmit"),),
            exports=("novaInspect", "mono_wasm_invoke"),
        )
        report = surface.audit_binary_bytes(wasm, name="nova.wasm", profile="shipping", language="native")
        codes = {f.code for f in report.findings}
        self.assertIn("wasm_shipping_dev_export", codes)
        self.assertIn("wasm_shipping_dev_import", codes)
        self.assertIn("wasm_native_vm_symbol", codes)

    def test_wasm_memory64_and_bad_version_rejected(self) -> None:
        mem64 = _build_wasm(memory64=True)
        r1 = surface.audit_binary_bytes(mem64, name="m64.wasm", profile="shipping")
        self.assertIn("wasm_invalid_architecture", {f.code for f in r1.findings})

        bad_ver = _build_wasm(version=2)
        r2 = surface.audit_binary_bytes(bad_ver, name="v2.wasm", profile="shipping")
        self.assertIn("parse_error", {f.code for f in r2.findings})


class ContainerAndCliTests(unittest.TestCase):
    def test_synthetic_apk_positive_and_negative_controls(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            apk = Path(tmp) / "good.apk"
            with zipfile.ZipFile(apk, "w") as zf:
                zf.writestr("lib/arm64-v8a/libnova_android_host.so", _build_elf64())
            r_ok = surface.audit_path(apk, profile="shipping", language="native", backend="gles3")
            self.assertTrue(r_ok.ok, f"findings={r_ok.findings}")

            bad_apk = Path(tmp) / "bad.apk"
            with zipfile.ZipFile(bad_apk, "w") as zf:
                zf.writestr("lib/arm64-v8a/libnova_android_host.so", _build_elf64())
                zf.writestr("lib/x86_64/libextra.so", _build_elf64(e_machine=62))
                zf.writestr("lib/arm64-v8a/libmscordaccore.so", _build_elf64(needed=("libc.so",)))
            r_bad = surface.audit_path(bad_apk, profile="shipping", language="native", backend="gles3")
            codes = {f.code for f in r_bad.findings}
            self.assertIn("apk_non_arm64_abi", codes)
            self.assertIn("apk_shipping_forbidden_diag_lib", codes)
            self.assertIn("apk_native_vm_payload", codes)

    def test_synthetic_ipa_positive_and_dylib_rejection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            ipa = Path(tmp) / "good.ipa"
            with zipfile.ZipFile(ipa, "w") as zf:
                zf.writestr("Payload/NovaGame.app/NovaGame", _build_macho64())
            r_ok = surface.audit_path(ipa, profile="shipping", language="native", backend="metal")
            self.assertTrue(r_ok.ok, f"findings={r_ok.findings}")

            bad_ipa = Path(tmp) / "bad.ipa"
            with zipfile.ZipFile(bad_ipa, "w") as zf:
                zf.writestr("Payload/NovaGame.app/NovaGame", _build_macho64())
                zf.writestr("Payload/NovaGame.app/Frameworks/Bad.dylib", b"stub")
            r_bad = surface.audit_path(bad_ipa, profile="shipping", language="native", backend="metal")
            self.assertIn("ipa_forbidden_dynamic_library", {f.code for f in r_bad.findings})

    def test_cli_json_and_nonzero_exit(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            good = Path(tmp) / "good.wasm"
            good.write_bytes(_build_wasm())
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = surface.main([str(good), "--profile", "shipping", "--json"])
            self.assertEqual(rc, 0)
            payload = json.loads(buf.getvalue())
            self.assertTrue(payload["ok"])
            self.assertEqual(payload["binaries"][0]["format"], "wasm")

            bad = Path(tmp) / "bad.wasm"
            bad.write_bytes(_build_wasm(custom_sections=("name",)))
            buf2 = io.StringIO()
            with redirect_stdout(buf2):
                rc2 = surface.main([str(bad), "--profile", "shipping", "--json"])
            self.assertEqual(rc2, 1)
            payload2 = json.loads(buf2.getvalue())
            self.assertFalse(payload2["ok"])


class LiveAndroidApkSmokeTests(unittest.TestCase):
    @unittest.skipUnless(LIVE_ANDROID_RUNS.is_dir(), "F:/NovaRuns/LBSHIP04-android not present on this host")
    def test_live_android_apks_read_only_smoke(self) -> None:
        gles_sn = LIVE_ANDROID_RUNS / "apk3-gles3-sn/app/NovaGame.apk"
        if gles_sn.is_file():
            r = surface.audit_apk(gles_sn, profile="shipping", language="native", backend="gles3")
            self.assertTrue(r.ok, f"apk3-gles3-sn unexpected findings: {r.findings}")
            self.assertEqual(len(r.binaries), 1)
            self.assertEqual(r.binaries[0].arch, "aarch64")
            self.assertIn("libGLESv3.so", r.binaries[0].imports)
            self.assertNotIn("libvulkan.so", r.binaries[0].imports)
            self.assertEqual(r.binaries[0].debug_sections, ())

        vk_sn = LIVE_ANDROID_RUNS / "apk3-vulkan-sn/app/NovaGame.apk"
        if vk_sn.is_file():
            r = surface.audit_apk(vk_sn, profile="shipping", language="native", backend="vulkan")
            self.assertTrue(r.ok, f"apk3-vulkan-sn unexpected findings: {r.findings}")
            self.assertIn("libvulkan.so", r.binaries[0].imports)
            self.assertNotIn("libGLESv3.so", r.binaries[0].imports)
            self.assertEqual(r.binaries[0].debug_sections, ())

        gles_dm = LIVE_ANDROID_RUNS / "apk4-gles3-dm/app/NovaGame.apk"
        if gles_dm.is_file():
            r = surface.audit_apk(gles_dm, profile="development", language="managed", backend="gles3")
            self.assertTrue(r.ok, f"apk4-gles3-dm unexpected findings: {r.findings}")
            host = next(b for b in r.binaries if b.name.endswith("libnova_android_host.so"))
            self.assertTrue(len(host.debug_sections) > 0, "expected .debug* sections in development host .so")

        vk_sm = LIVE_ANDROID_RUNS / "apk4-vulkan-sm/app/NovaGame.apk"
        if vk_sm.is_file():
            # Pre-Wave-2 apk4-vulkan-sm fails closed ONLY on libmscordaccore.so + libmscordbi.so
            # (zero elf_shipping_debug_sections false positives on prebuilt .NET .gnu_debuglink sections).
            r = surface.audit_apk(vk_sm, profile="shipping", language="managed", backend="vulkan")
            self.assertFalse(r.ok)
            codes = {f.code for f in r.findings}
            self.assertIn("apk_shipping_forbidden_diag_lib", codes)
            self.assertNotIn("elf_shipping_debug_sections", codes)
            self.assertTrue(
                codes <= {"apk_shipping_forbidden_diag_lib", "elf_shipping_forbidden_lib"},
                f"unexpected findings on apk4-vulkan-sm: {r.findings}",
            )
            coreclr = next(b for b in r.binaries if b.name.endswith("libcoreclr.so"))
            self.assertEqual(coreclr.debug_sections, ())
            self.assertEqual(coreclr.metadata["gnu_debuglink_sections"], [".gnu_debuglink"])


if __name__ == "__main__":
    unittest.main()
