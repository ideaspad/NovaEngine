"""Pure-Python 3.11+ static binary format & surface auditor for NovaEngine SPEC-010 (LBAUDIT-01).

Parses and audits binary headers, dynamic library imports, debug sections, and
architecture/profile constraints across all four NovaEngine target formats using
Python's standard library only (zero external tools like dumpbin/readelf/otool/wasm-objdump):

  - PE32 / PE32+ (Windows .exe/.dll):
      COFF machine/characteristics, optional header, sections, PE import table +
      delay-load imports, CodeView RSDS/NB10 PDB paths, debug sections.
  - ELF64 / ELF32 (Android ARM64 .so / executables):
      ELF class/endianness/machine/type, section headers (or PT_DYNAMIC fallback
      when stripped), DT_NEEDED, DT_SONAME, DT_RPATH/DT_RUNPATH, DWARF .debug*
      and .symtab sections.
  - Mach-O 64-bit / 32-bit / Fat (iOS ARM64 Metal executables & dylibs):
      Mach header, Fat/Universal slice rejection, CPU_TYPE_ARM64, LC_BUILD_VERSION
      / LC_VERSION_MIN_IPHONEOS (PLATFORM_IOS=2, minos>=15.0), LC_LOAD*_DYLIB,
      LC_RPATH, LC_SEGMENT_64 __DWARF/__debug_* sections, LC_SYMTAB N_STAB checks.
  - WebAssembly v1 (.wasm):
      Magic/version, Import section, Export section, Memory limits (wasm32 vs
      wasm64), Custom debug sections (name, sourceMappingURL, .debug_*,
      external_debug_info).

Also supports container auditing for Android .apk and iOS .ipa ZIP archives.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import stat
import struct
import sys
from typing import Any
import zipfile


# --- PE constants ---
PE_MACHINE_NAMES: dict[int, str] = {
    0x014C: "i386",
    0x8664: "x86_64",
    0x01C4: "arm",
    0xAA64: "arm64",
}
PE_DEBUG_TYPE_CODEVIEW = 2
PE_SHIPPING_FORBIDDEN_DLLS = frozenset({
    "vcruntime140d.dll",
    "vcruntime140_1d.dll",
    "ucrtbased.dll",
    "msvcp140d.dll",
    "concrt140d.dll",
    "mfc140d.dll",
    "renderdoc.dll",
    "d3d12sdklayers.dll",
    "dxgidebug.dll",
    "winpixeventruntime.dll",
})
PE_NATIVE_FORBIDDEN_VM_DLLS = frozenset({
    "hostfxr.dll",
    "hostpolicy.dll",
    "coreclr.dll",
    "clrjit.dll",
    "mono-2.0-sgen.dll",
})

# --- ELF constants ---
ELF_MACHINE_NAMES: dict[int, str] = {
    3: "i386",
    40: "arm",
    62: "x86_64",
    183: "aarch64",
    243: "riscv",
}
ELF_TYPE_NAMES: dict[int, str] = {
    1: "ET_REL",
    2: "ET_EXEC",
    3: "ET_DYN",
    4: "ET_CORE",
}
PT_LOAD = 1
PT_DYNAMIC = 2
SHT_DYNAMIC = 6
DT_NULL = 0
DT_NEEDED = 1
DT_STRTAB = 5
DT_STRSZ = 10
DT_SONAME = 14
DT_RPATH = 15
DT_RUNPATH = 29

ANDROID_SYSTEM_NEEDED = frozenset({
    "libc.so",
    "libm.so",
    "libdl.so",
    "liblog.so",
    "libandroid.so",
    "libz.so",
    "libEGL.so",
    "libGLESv2.so",
    "libGLESv3.so",
    "libvulkan.so",
    "libOpenSLES.so",
    "libaaudio.so",
    "libjnigraphics.so",
    "libmediandk.so",
    "libnativewindow.so",
    "libcamera2ndk.so",
    "libstdc++.so",
})
ANDROID_SHIPPING_FORBIDDEN_LIBS = frozenset({
    "libmscordaccore.so",
    "libmscordbi.so",
})
ANDROID_NATIVE_FORBIDDEN_VM_LIBS = frozenset({
    "libcoreclr.so",
    "libclrjit.so",
    "libmonodroid.so",
    "libmonosgen-2.0.so",
    "libxamarin-app.so",
    "libmscordaccore.so",
    "libmscordbi.so",
})

# --- Mach-O constants ---
MACHO_MAGIC_64_LE = 0xFEEDFACF
MACHO_MAGIC_64_BE = 0xCFFAEDFE
MACHO_MAGIC_32_LE = 0xFEEDFACE
MACHO_MAGIC_32_BE = 0xCEFAEDFE
MACHO_FAT_MAGICS = frozenset({0xCAFEBABE, 0xBEBAFECA, 0xCAFEBABF, 0xBFBAFECA})

MACHO_CPU_NAMES: dict[int, str] = {
    0x00000007: "i386",
    0x01000007: "x86_64",
    0x0000000C: "arm",
    0x0100000C: "arm64",
}
MACHO_FILETYPE_NAMES: dict[int, str] = {
    1: "MH_OBJECT",
    2: "MH_EXECUTE",
    6: "MH_DYLIB",
    8: "MH_BUNDLE",
    10: "MH_DSYM",
}
LC_SYMTAB = 0x00000002
LC_LOAD_DYLIB = 0x0000000C
LC_SEGMENT_64 = 0x00000019
LC_RPATH = 0x8000001C
LC_LOAD_WEAK_DYLIB = 0x80000018
LC_REEXPORT_DYLIB = 0x8000001F
LC_LAZY_LOAD_DYLIB = 0x00000020
LC_LOAD_UPWARD_DYLIB = 0x80000023
LC_VERSION_MIN_IPHONEOS = 0x00000025
LC_BUILD_VERSION = 0x00000032
LC_DYLIB_LOAD_COMMANDS = frozenset({
    LC_LOAD_DYLIB,
    LC_LOAD_WEAK_DYLIB,
    LC_REEXPORT_DYLIB,
    LC_LAZY_LOAD_DYLIB,
    LC_LOAD_UPWARD_DYLIB,
})
MACHO_PLATFORM_NAMES: dict[int, str] = {
    1: "macos",
    2: "ios",
    3: "tvos",
    4: "watchos",
    6: "maccatalyst",
    7: "iossimulator",
    8: "tvossimulator",
    9: "watchossimulator",
}
MACHO_FORBIDDEN_DYLIB_TOKENS = (
    "opengles",
    "glkit",
    "moltenvk",
    "vulkan",
    "gles",
    "coreclr",
    "monosgen",
    "libmono",
)

# --- WASM constants ---
WASM_IMPORT_KINDS: dict[int, str] = {
    0: "func",
    1: "table",
    2: "memory",
    3: "global",
    4: "tag",
}
WASM_SHIPPING_DEBUG_SECTIONS = frozenset({
    "name",
    "sourceMappingURL",
    "external_debug_info",
})
WASM_SHIPPING_DEV_PREFIXES = (
    "novaInspect",
    "NovaTrace",
    "novaTrace",
    "NovaWebQueryObservation",
    "nova_dev_",
)
WASM_NATIVE_VM_PREFIXES = (
    "mono_wasm_",
    "mono_",
    "dotnet_",
)

LOCAL_PATH_LEAK_TOKENS = (
    "f:/novaengine",
    "f:\\novaengine",
    "c:/users/",
    "c:\\users\\",
    "/users/",
    "/home/",
    "/volumes/",
)


class BinaryParseError(ValueError):
    """Raised when a binary image is malformed or truncated."""


@dataclass(frozen=True)
class SurfaceFinding:
    code: str
    severity: str
    target: str
    message: str

    def to_dict(self) -> dict[str, Any]:
        return {
            "code": self.code,
            "severity": self.severity,
            "target": self.target,
            "message": self.message,
        }


@dataclass(frozen=True)
class BinaryInfo:
    name: str
    format: str
    bits: int
    endianness: str
    arch: str
    file_type: str
    size_bytes: int
    sha256: str
    imports: tuple[str, ...]
    exports: tuple[str, ...]
    sections: tuple[str, ...]
    debug_sections: tuple[str, ...]
    metadata: dict[str, Any]

    def to_dict(self) -> dict[str, Any]:
        return {
            "name": self.name,
            "format": self.format,
            "bits": self.bits,
            "endianness": self.endianness,
            "arch": self.arch,
            "file_type": self.file_type,
            "size_bytes": self.size_bytes,
            "sha256": self.sha256,
            "imports": list(self.imports),
            "exports": list(self.exports),
            "sections": list(self.sections),
            "debug_sections": list(self.debug_sections),
            "metadata": self.metadata,
        }


@dataclass(frozen=True)
class BinaryAuditReport:
    target: str
    profile: str
    language: str
    backend: str | None
    ok: bool
    binaries: tuple[BinaryInfo, ...]
    findings: tuple[SurfaceFinding, ...]

    def to_dict(self) -> dict[str, Any]:
        return {
            "target": self.target,
            "profile": self.profile,
            "language": self.language,
            "backend": self.backend,
            "ok": self.ok,
            "binaries": [b.to_dict() for b in self.binaries],
            "findings": [f.to_dict() for f in self.findings],
        }


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise BinaryParseError(message)


def _check_plain_path(path: Path) -> None:
    """Reject symlinks and Windows NTFS reparse points before resolving."""
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode) or (
        getattr(st, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    ):
        raise BinaryParseError(f"linked or reparse entry rejected: {path}")


def _read_cstr(data: bytes, offset: int, limit: int = 4096) -> str:
    _require(0 <= offset < len(data), f"C-string offset {offset} out of bounds (len={len(data)})")
    end = data.find(b"\x00", offset, min(len(data), offset + limit))
    if end == -1:
        end = min(len(data), offset + limit)
    return data[offset:end].decode("utf-8", errors="replace")


def detect_format(data: bytes) -> str:
    """Detect binary container/executable format from magic bytes."""
    if len(data) >= 4:
        if data[:4] == b"\x7fELF":
            return "elf"
        if data[:4] == b"\x00asm":
            return "wasm"
        magic_le = struct.unpack_from("<I", data, 0)[0]
        magic_be = struct.unpack_from(">I", data, 0)[0]
        if magic_le in (MACHO_MAGIC_64_LE, MACHO_MAGIC_32_LE) or magic_be in (
            MACHO_MAGIC_64_LE,
            MACHO_MAGIC_32_LE,
        ) or magic_be in MACHO_FAT_MAGICS or magic_le in MACHO_FAT_MAGICS:
            return "macho"
    if len(data) >= 64 and data[:2] == b"MZ":
        pe_off = struct.unpack_from("<I", data, 0x3C)[0]
        if pe_off + 4 <= len(data) and data[pe_off : pe_off + 4] == b"PE\x00\x00":
            return "pe"
    return "unknown"


# ============================================================================
# 1. PE (PE32 / PE32+) Parser
# ============================================================================

def _pe_rva_to_offset(rva: int, sections: list[tuple[str, int, int, int, int]]) -> int | None:
    if rva == 0:
        return None
    for _, vaddr, vsize, raw_ptr, raw_size in sections:
        span = max(vsize, raw_size)
        if vaddr <= rva < vaddr + span:
            delta = rva - vaddr
            if delta < raw_size:
                return raw_ptr + delta
            return None
    return None


def parse_pe(data: bytes, *, name: str = "<pe>") -> BinaryInfo:
    """Parse Windows PE32 / PE32+ headers, sections, import/delay-import DLLs, and debug directory."""
    _require(len(data) >= 64 and data[:2] == b"MZ", f"{name}: missing MZ DOS header")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    _require(pe_off + 24 <= len(data) and data[pe_off : pe_off + 4] == b"PE\x00\x00", f"{name}: missing PE signature")

    machine, num_sections, _ts, _sym_ptr, _num_syms, opt_size, characteristics = struct.unpack_from(
        "<HHIIIHH", data, pe_off + 4
    )
    opt_off = pe_off + 24
    _require(opt_off + opt_size <= len(data) and opt_size >= 24, f"{name}: truncated PE optional header")

    opt_magic = struct.unpack_from("<H", data, opt_off)[0]
    if opt_magic == 0x20B:
        bits = 64
        dd_count_off = opt_off + 108
        dd_off = opt_off + 112
        subsystem = struct.unpack_from("<H", data, opt_off + 68)[0] if opt_size >= 70 else 0
    elif opt_magic == 0x10B:
        bits = 32
        dd_count_off = opt_off + 92
        dd_off = opt_off + 96
        subsystem = struct.unpack_from("<H", data, opt_off + 68)[0] if opt_size >= 70 else 0
    else:
        raise BinaryParseError(f"{name}: unsupported PE optional header magic 0x{opt_magic:04x}")

    num_dd = struct.unpack_from("<I", data, dd_count_off)[0] if dd_count_off + 4 <= opt_off + opt_size else 0
    data_dirs: list[tuple[int, int]] = []
    for idx in range(min(num_dd, 16)):
        entry_off = dd_off + idx * 8
        if entry_off + 8 <= opt_off + opt_size:
            data_dirs.append(struct.unpack_from("<II", data, entry_off))
        else:
            data_dirs.append((0, 0))

    sec_table_off = opt_off + opt_size
    _require(sec_table_off + num_sections * 40 <= len(data), f"{name}: truncated PE section table")

    sec_records: list[tuple[str, int, int, int, int]] = []
    sec_names: list[str] = []
    debug_sections: list[str] = []
    for idx in range(num_sections):
        off = sec_table_off + idx * 40
        raw_name = data[off : off + 8].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, off + 8)
        sec_records.append((raw_name, vaddr, vsize, raw_ptr, raw_size))
        sec_names.append(raw_name)
        lower = raw_name.lower()
        if lower.startswith(".debug") or lower.startswith(".zdebug") or lower == ".stab":
            debug_sections.append(raw_name)

    # Import Table (DataDirectory[1])
    imports: list[str] = []
    if len(data_dirs) > 1 and data_dirs[1][0] != 0:
        imp_off = _pe_rva_to_offset(data_dirs[1][0], sec_records)
        if imp_off is not None:
            pos = imp_off
            while pos + 20 <= len(data):
                orig_thunk, _td, _fwd, dll_name_rva, first_thunk = struct.unpack_from("<IIIII", data, pos)
                if orig_thunk == 0 and dll_name_rva == 0 and first_thunk == 0:
                    break
                name_off = _pe_rva_to_offset(dll_name_rva, sec_records)
                if name_off is not None:
                    dll = _read_cstr(data, name_off)
                    if dll:
                        imports.append(dll)
                pos += 20

    # Delay-Load Import Table (DataDirectory[13])
    delay_imports: list[str] = []
    if len(data_dirs) > 13 and data_dirs[13][0] != 0:
        dl_off = _pe_rva_to_offset(data_dirs[13][0], sec_records)
        if dl_off is not None:
            pos = dl_off
            while pos + 32 <= len(data):
                attrs, dll_name_rva, hmod_rva, iat_rva = struct.unpack_from("<IIII", data, pos)
                if attrs == 0 and dll_name_rva == 0 and hmod_rva == 0 and iat_rva == 0:
                    break
                name_off = _pe_rva_to_offset(dll_name_rva, sec_records)
                if name_off is not None:
                    dll = _read_cstr(data, name_off)
                    if dll:
                        delay_imports.append(dll)
                        imports.append(dll)
                pos += 32

    # Debug Directory (DataDirectory[6])
    pdb_paths: list[str] = []
    debug_types: list[int] = []
    if len(data_dirs) > 6 and data_dirs[6][0] != 0 and data_dirs[6][1] >= 28:
        dbg_off = _pe_rva_to_offset(data_dirs[6][0], sec_records)
        dbg_size = data_dirs[6][1]
        if dbg_off is not None:
            count = dbg_size // 28
            for idx in range(count):
                entry = dbg_off + idx * 28
                if entry + 28 > len(data):
                    break
                _, _, _, _, dbg_type, size_of_data, _addr_raw, ptr_raw = struct.unpack_from("<IIHHIIII", data, entry)
                debug_types.append(dbg_type)
                if dbg_type == PE_DEBUG_TYPE_CODEVIEW and ptr_raw > 0 and size_of_data >= 24 and ptr_raw + size_of_data <= len(data):
                    cv = data[ptr_raw : ptr_raw + size_of_data]
                    if cv[:4] == b"RSDS":
                        pdb = cv[24:].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
                        if pdb:
                            pdb_paths.append(pdb)
                    elif cv[:4] == b"NB10" and len(cv) >= 16:
                        pdb = cv[16:].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
                        if pdb:
                            pdb_paths.append(pdb)

    is_dll = bool(characteristics & 0x2000)
    return BinaryInfo(
        name=name,
        format="pe",
        bits=bits,
        endianness="little",
        arch=PE_MACHINE_NAMES.get(machine, f"0x{machine:04x}"),
        file_type="PE_DLL" if is_dll else "PE_EXE",
        size_bytes=len(data),
        sha256=_sha256(data),
        imports=tuple(dict.fromkeys(imports)),
        exports=(),
        sections=tuple(sec_names),
        debug_sections=tuple(debug_sections),
        metadata={
            "machine_code": machine,
            "subsystem": subsystem,
            "debug_stripped_flag": bool(characteristics & 0x0200),
            "delay_imports": delay_imports,
            "debug_types": debug_types,
            "pdb_paths": pdb_paths,
        },
    )


# ============================================================================
# 2. ELF (ELF64 / ELF32) Parser
# ============================================================================

def _elf_vaddr_to_offset(vaddr: int, load_segments: list[tuple[int, int, int]]) -> int | None:
    for p_vaddr, p_offset, p_filesz in load_segments:
        if p_vaddr <= vaddr < p_vaddr + p_filesz:
            return p_offset + (vaddr - p_vaddr)
    return None


def parse_elf(data: bytes, *, name: str = "<elf>") -> BinaryInfo:
    """Parse ELF64/ELF32 header, sections, DT_NEEDED, DT_SONAME, DT_RPATH/RUNPATH, and debug sections."""
    _require(len(data) >= 52 and data[:4] == b"\x7fELF", f"{name}: missing ELF magic")
    ei_class = data[4]
    ei_data = data[5]
    _require(ei_class in (1, 2), f"{name}: invalid ELF class {ei_class}")
    _require(ei_data in (1, 2), f"{name}: invalid ELF endianness {ei_data}")
    bits = 64 if ei_class == 2 else 32
    endian = "<" if ei_data == 1 else ">"
    endian_name = "little" if ei_data == 1 else "big"

    if bits == 64:
        _require(len(data) >= 64, f"{name}: truncated ELF64 header")
        e_type, e_machine, _ver, _entry, e_phoff, e_shoff, _flags, _ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = (
            struct.unpack_from(f"{endian}HHIQQQIHHHHHH", data, 16)
        )
    else:
        e_type, e_machine, _ver, _entry, e_phoff, e_shoff, _flags, _ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = (
            struct.unpack_from(f"{endian}HHIIIIIHHHHHH", data, 16)
        )

    # Program headers (for PT_LOAD / PT_DYNAMIC fallback when stripped)
    load_segments: list[tuple[int, int, int]] = []
    pt_dynamic: tuple[int, int] | None = None
    if e_phoff and e_phnum:
        min_ph = 56 if bits == 64 else 32
        _require(e_phentsize >= min_ph and e_phoff + e_phnum * e_phentsize <= len(data), f"{name}: truncated ELF program headers")
        for idx in range(e_phnum):
            off = e_phoff + idx * e_phentsize
            if bits == 64:
                p_type, _p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _p_align = struct.unpack_from(
                    f"{endian}IIQQQQQQ", data, off
                )
            else:
                p_type, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _p_flags, _p_align = struct.unpack_from(
                    f"{endian}IIIIIIII", data, off
                )
            if p_type == PT_LOAD:
                load_segments.append((p_vaddr, p_offset, p_filesz))
            elif p_type == PT_DYNAMIC:
                pt_dynamic = (p_offset, p_filesz)

    # Section headers
    sec_names: list[str] = []
    debug_sections: list[str] = []
    gnu_debuglink_sections: list[str] = []
    has_symtab = False
    sec_headers: list[tuple[int, int, int, int, int]] = []  # (sh_name, sh_type, sh_offset, sh_size, sh_link)

    if e_shoff and e_shnum:
        min_sh = 64 if bits == 64 else 40
        _require(e_shentsize >= min_sh and e_shoff + e_shnum * e_shentsize <= len(data), f"{name}: truncated ELF section headers")
        for idx in range(e_shnum):
            off = e_shoff + idx * e_shentsize
            if bits == 64:
                sh_name, sh_type, _flags, _addr, sh_offset, sh_size, sh_link = struct.unpack_from(
                    f"{endian}IIQQQQI", data, off
                )
            else:
                sh_name, sh_type, _flags, _addr, sh_offset, sh_size, sh_link = struct.unpack_from(
                    f"{endian}IIIIIII", data, off
                )
            sec_headers.append((sh_name, sh_type, sh_offset, sh_size, sh_link))

        shstr = b""
        if e_shstrndx < len(sec_headers):
            _, _, str_off, str_sz, _ = sec_headers[e_shstrndx]
            _require(str_off + str_sz <= len(data), f"{name}: truncated ELF shstrtab")
            shstr = data[str_off : str_off + str_sz]

        for sh_name, _sh_type, _sh_off, _sh_sz, _sh_link in sec_headers:
            if sh_name < len(shstr):
                nul = shstr.find(b"\x00", sh_name)
                sname = (shstr[sh_name:] if nul < 0 else shstr[sh_name:nul]).decode("utf-8", errors="replace")
                if sname:
                    sec_names.append(sname)
                    if sname == ".symtab":
                        has_symtab = True
                    if sname.startswith((".debug", ".zdebug", ".stab")):
                        debug_sections.append(sname)
                    elif sname.startswith(".gnu_debug"):
                        gnu_debuglink_sections.append(sname)

    # Dynamic table parsing (prefer SHT_DYNAMIC, fall back to PT_DYNAMIC)
    needed: list[str] = []
    soname: str | None = None
    rpaths: list[str] = []
    dyn_entries: list[tuple[int, int]] = []
    dynstr: bytes = b""

    dyn_sec = next((s for s in sec_headers if s[1] == SHT_DYNAMIC), None)
    dyn_step = 16 if bits == 64 else 8
    dyn_fmt = f"{endian}qQ" if bits == 64 else f"{endian}iI"

    if dyn_sec is not None:
        _, _, d_off, d_sz, d_link = dyn_sec
        _require(d_off + d_sz <= len(data), f"{name}: truncated .dynamic section")
        if d_link < len(sec_headers):
            _, _, ds_off, ds_sz, _ = sec_headers[d_link]
            _require(ds_off + ds_sz <= len(data), f"{name}: truncated .dynstr section")
            dynstr = data[ds_off : ds_off + ds_sz]
        for pos in range(d_off, d_off + d_sz - dyn_step + 1, dyn_step):
            tag, val = struct.unpack_from(dyn_fmt, data, pos)
            if tag == DT_NULL:
                break
            dyn_entries.append((tag, val))
    elif pt_dynamic is not None:
        d_off, d_sz = pt_dynamic
        _require(d_off + d_sz <= len(data), f"{name}: truncated PT_DYNAMIC segment")
        strtab_va = None
        strtab_sz = None
        for pos in range(d_off, d_off + d_sz - dyn_step + 1, dyn_step):
            tag, val = struct.unpack_from(dyn_fmt, data, pos)
            if tag == DT_NULL:
                break
            dyn_entries.append((tag, val))
            if tag == DT_STRTAB:
                strtab_va = val
            elif tag == DT_STRSZ:
                strtab_sz = val
        if strtab_va is not None:
            strtab_off = _elf_vaddr_to_offset(strtab_va, load_segments)
            if strtab_off is not None:
                end = min(len(data), strtab_off + strtab_sz) if strtab_sz else len(data)
                dynstr = data[strtab_off:end]

    if dynstr:
        for tag, val in dyn_entries:
            if tag in (DT_NEEDED, DT_SONAME, DT_RPATH, DT_RUNPATH) and val < len(dynstr):
                nul = dynstr.find(b"\x00", val)
                text = (dynstr[val:] if nul < 0 else dynstr[val:nul]).decode("utf-8", errors="replace")
                if tag == DT_NEEDED and text:
                    needed.append(text)
                elif tag == DT_SONAME and text:
                    soname = text
                elif tag in (DT_RPATH, DT_RUNPATH) and text:
                    rpaths.append(text)

    return BinaryInfo(
        name=name,
        format="elf",
        bits=bits,
        endianness=endian_name,
        arch=ELF_MACHINE_NAMES.get(e_machine, f"0x{e_machine:04x}"),
        file_type=ELF_TYPE_NAMES.get(e_type, f"ET_{e_type}"),
        size_bytes=len(data),
        sha256=_sha256(data),
        imports=tuple(dict.fromkeys(needed)),
        exports=(),
        sections=tuple(sec_names),
        debug_sections=tuple(debug_sections),
        metadata={
            "machine_code": e_machine,
            "soname": soname,
            "rpaths": rpaths,
            "has_symtab": has_symtab,
            "stripped_section_headers": not bool(sec_headers),
            "gnu_debuglink_sections": gnu_debuglink_sections,
        },
    )


# ============================================================================
# 3. Mach-O (64-bit / 32-bit / Fat) Parser
# ============================================================================

def _unpack_macho_version(packed: int) -> tuple[int, int, int]:
    return ((packed >> 16) & 0xFFFF, (packed >> 8) & 0xFF, packed & 0xFF)


def parse_macho(data: bytes, *, name: str = "<macho>") -> BinaryInfo:
    """Parse Mach-O 64/32-bit or Fat header, LC_LOAD*_DYLIB, LC_RPATH, LC_BUILD_VERSION, and __DWARF sections."""
    _require(len(data) >= 8, f"{name}: truncated Mach-O header")
    magic_be = struct.unpack_from(">I", data, 0)[0]
    magic_le = struct.unpack_from("<I", data, 0)[0]

    # Fat / Universal binary
    if magic_be in (0xCAFEBABE, 0xCAFEBABF):
        is_fat64 = magic_be == 0xCAFEBABF
        nfat = struct.unpack_from(">I", data, 4)[0]
        entry_sz = 32 if is_fat64 else 20
        _require(8 + nfat * entry_sz <= len(data), f"{name}: truncated Fat Mach-O header")
        slices: list[str] = []
        for idx in range(nfat):
            cputype = struct.unpack_from(">I", data, 8 + idx * entry_sz)[0]
            slices.append(MACHO_CPU_NAMES.get(cputype, f"0x{cputype:08x}"))
        return BinaryInfo(
            name=name,
            format="macho",
            bits=64 if is_fat64 else 32,
            endianness="big",
            arch=",".join(slices) or "fat",
            file_type="MH_FAT",
            size_bytes=len(data),
            sha256=_sha256(data),
            imports=(),
            exports=(),
            sections=(),
            debug_sections=(),
            metadata={"is_fat": True, "fat_slices": slices},
        )

    if magic_le == MACHO_MAGIC_64_LE:
        endian, endian_name, bits, hdr_size = "<", "little", 64, 32
    elif magic_be == MACHO_MAGIC_64_LE:
        endian, endian_name, bits, hdr_size = ">", "big", 64, 32
    elif magic_le == MACHO_MAGIC_32_LE:
        endian, endian_name, bits, hdr_size = "<", "little", 32, 28
    elif magic_be == MACHO_MAGIC_32_LE:
        endian, endian_name, bits, hdr_size = ">", "big", 32, 28
    else:
        raise BinaryParseError(f"{name}: unrecognized Mach-O magic 0x{magic_le:08x}")

    _require(len(data) >= hdr_size, f"{name}: truncated Mach-O header")
    cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags = struct.unpack_from(f"{endian}IIIIII", data, 4)
    _require(hdr_size + sizeofcmds <= len(data), f"{name}: truncated Mach-O load commands")

    dylibs: list[str] = []
    rpaths: list[str] = []
    sections: list[str] = []
    debug_sections: list[str] = []
    platforms: list[str] = []
    minos: tuple[int, int, int] | None = None
    stab_debug_symbols = 0

    pos = hdr_size
    end_cmds = hdr_size + sizeofcmds
    for _ in range(ncmds):
        _require(pos + 8 <= end_cmds, f"{name}: truncated load command header")
        cmd, cmdsize = struct.unpack_from(f"{endian}II", data, pos)
        _require(cmdsize >= 8 and pos + cmdsize <= end_cmds, f"{name}: invalid load command size {cmdsize}")

        if cmd in LC_DYLIB_LOAD_COMMANDS:
            _require(cmdsize >= 24, f"{name}: truncated dylib load command")
            str_off = struct.unpack_from(f"{endian}I", data, pos + 8)[0]
            _require(str_off < cmdsize, f"{name}: dylib name offset out of range")
            raw_str = data[pos + str_off : pos + cmdsize].split(b"\x00", 1)[0]
            dylibs.append(raw_str.decode("utf-8", errors="replace"))
        elif cmd == LC_RPATH:
            _require(cmdsize >= 12, f"{name}: truncated LC_RPATH command")
            str_off = struct.unpack_from(f"{endian}I", data, pos + 8)[0]
            _require(str_off < cmdsize, f"{name}: LC_RPATH offset out of range")
            raw_str = data[pos + str_off : pos + cmdsize].split(b"\x00", 1)[0]
            rpaths.append(raw_str.decode("utf-8", errors="replace"))
        elif cmd == LC_BUILD_VERSION:
            _require(cmdsize >= 24, f"{name}: truncated LC_BUILD_VERSION")
            plat_id, minos_packed, _sdk, _ntools = struct.unpack_from(f"{endian}IIII", data, pos + 8)
            platforms.append(MACHO_PLATFORM_NAMES.get(plat_id, f"platform_{plat_id}"))
            minos = _unpack_macho_version(minos_packed)
        elif cmd == LC_VERSION_MIN_IPHONEOS:
            _require(cmdsize >= 16, f"{name}: truncated LC_VERSION_MIN_IPHONEOS")
            minos_packed = struct.unpack_from(f"{endian}I", data, pos + 8)[0]
            platforms.append("ios")
            minos = _unpack_macho_version(minos_packed)
        elif cmd == LC_SEGMENT_64 and bits == 64:
            _require(cmdsize >= 72, f"{name}: truncated LC_SEGMENT_64")
            segname = data[pos + 8 : pos + 24].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
            nsects = struct.unpack_from(f"{endian}I", data, pos + 64)[0]
            _require(72 + nsects * 80 <= cmdsize, f"{name}: truncated LC_SEGMENT_64 sections")
            if segname == "__DWARF":
                debug_sections.append("__DWARF")
            for sidx in range(nsects):
                soff = pos + 72 + sidx * 80
                sectname = data[soff : soff + 16].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
                ssegname = data[soff + 16 : soff + 32].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
                full = f"{ssegname},{sectname}"
                sections.append(full)
                if ssegname == "__DWARF" or sectname.startswith("__debug"):
                    debug_sections.append(full)
        elif cmd == LC_SYMTAB and bits == 64:
            _require(cmdsize >= 24, f"{name}: truncated LC_SYMTAB")
            symoff, nsyms, _stroff, _strsize = struct.unpack_from(f"{endian}IIII", data, pos + 8)
            if symoff > 0 and symoff + nsyms * 16 <= len(data):
                for sidx in range(nsyms):
                    n_type = data[symoff + sidx * 16 + 4]
                    if n_type & 0xE0:  # N_STAB debug symbol
                        stab_debug_symbols += 1

        pos += cmdsize

    return BinaryInfo(
        name=name,
        format="macho",
        bits=bits,
        endianness=endian_name,
        arch=MACHO_CPU_NAMES.get(cputype, f"0x{cputype:08x}"),
        file_type=MACHO_FILETYPE_NAMES.get(filetype, f"MH_{filetype}"),
        size_bytes=len(data),
        sha256=_sha256(data),
        imports=tuple(dict.fromkeys(dylibs)),
        exports=(),
        sections=tuple(sections),
        debug_sections=tuple(dict.fromkeys(debug_sections)),
        metadata={
            "is_fat": False,
            "cputype": cputype,
            "cpusubtype": cpusubtype,
            "flags": flags,
            "platforms": platforms,
            "minos": list(minos) if minos is not None else None,
            "rpaths": rpaths,
            "stab_debug_symbols": stab_debug_symbols,
        },
    )


# ============================================================================
# 4. WebAssembly (WASM v1) Parser
# ============================================================================

def _read_uleb128(data: bytes, pos: int, end: int) -> tuple[int, int]:
    result = 0
    shift = 0
    while True:
        _require(pos < end, "truncated LEB128 integer in WASM")
        byte = data[pos]
        pos += 1
        result |= (byte & 0x7F) << shift
        if (byte & 0x80) == 0:
            return result, pos
        shift += 7
        _require(shift <= 63, "LEB128 integer overflow in WASM")


def _read_wasm_name(data: bytes, pos: int, end: int) -> tuple[str, int]:
    length, pos = _read_uleb128(data, pos, end)
    _require(pos + length <= end, "truncated UTF-8 name in WASM")
    return data[pos : pos + length].decode("utf-8", errors="replace"), pos + length


def _skip_wasm_limits(data: bytes, pos: int, end: int) -> tuple[bool, int]:
    """Skip WASM limits; returns (is_memory64, next_pos)."""
    _require(pos < end, "truncated WASM limits flags")
    flags = data[pos]
    pos += 1
    is_mem64 = bool(flags & 0x04)
    _, pos = _read_uleb128(data, pos, end)  # min
    if flags & 0x01:
        _, pos = _read_uleb128(data, pos, end)  # max
    return is_mem64, pos


def parse_wasm(data: bytes, *, name: str = "<wasm>") -> BinaryInfo:
    """Parse WebAssembly v1 header, Import/Export sections, Memory64 bit, and Custom debug sections."""
    _require(len(data) >= 8 and data[:4] == b"\x00asm", f"{name}: missing WASM magic")
    version = struct.unpack_from("<I", data, 4)[0]
    _require(version == 1, f"{name}: unsupported WASM version {version}")

    imports: list[str] = []
    exports: list[str] = []
    sections: list[str] = []
    custom_sections: list[str] = []
    debug_sections: list[str] = []
    is_memory64 = False

    pos = 8
    total = len(data)
    while pos < total:
        sec_id = data[pos]
        pos += 1
        sec_size, pos = _read_uleb128(data, pos, total)
        sec_end = pos + sec_size
        _require(sec_end <= total, f"{name}: truncated WASM section {sec_id}")

        if sec_id == 0:  # Custom section
            cname, _ = _read_wasm_name(data, pos, sec_end)
            sections.append(f"custom:{cname}")
            custom_sections.append(cname)
            if cname in WASM_SHIPPING_DEBUG_SECTIONS or cname.startswith(".debug"):
                debug_sections.append(cname)
        elif sec_id == 2:  # Import section
            sections.append("import")
            count, cur = _read_uleb128(data, pos, sec_end)
            for _ in range(count):
                mod, cur = _read_wasm_name(data, cur, sec_end)
                field, cur = _read_wasm_name(data, cur, sec_end)
                _require(cur < sec_end, f"{name}: truncated WASM import descriptor")
                kind = data[cur]
                cur += 1
                if kind == 0:  # func -> typeidx
                    _, cur = _read_uleb128(data, cur, sec_end)
                elif kind == 1:  # table -> reftype + limits
                    _require(cur < sec_end, f"{name}: truncated WASM table reftype")
                    cur += 1
                    _, cur = _skip_wasm_limits(data, cur, sec_end)
                elif kind == 2:  # memory -> limits
                    mem64, cur = _skip_wasm_limits(data, cur, sec_end)
                    is_memory64 = is_memory64 or mem64
                elif kind == 3:  # global -> valtype + mutability
                    _require(cur + 2 <= sec_end, f"{name}: truncated WASM global import")
                    cur += 2
                elif kind == 4:  # tag -> attr + typeidx
                    _require(cur < sec_end, f"{name}: truncated WASM tag import")
                    cur += 1
                    _, cur = _read_uleb128(data, cur, sec_end)
                else:
                    raise BinaryParseError(f"{name}: unknown WASM import kind {kind}")
                imports.append(f"{mod}.{field}")
        elif sec_id == 5:  # Memory section
            sections.append("memory")
            count, cur = _read_uleb128(data, pos, sec_end)
            for _ in range(count):
                mem64, cur = _skip_wasm_limits(data, cur, sec_end)
                is_memory64 = is_memory64 or mem64
        elif sec_id == 7:  # Export section
            sections.append("export")
            count, cur = _read_uleb128(data, pos, sec_end)
            for _ in range(count):
                ename, cur = _read_wasm_name(data, cur, sec_end)
                _require(cur < sec_end, f"{name}: truncated WASM export kind")
                cur += 1  # kind
                _, cur = _read_uleb128(data, cur, sec_end)  # index
                exports.append(ename)
        else:
            sections.append(f"section_{sec_id}")

        pos = sec_end

    return BinaryInfo(
        name=name,
        format="wasm",
        bits=64 if is_memory64 else 32,
        endianness="little",
        arch="wasm64" if is_memory64 else "wasm32",
        file_type="WASM_MODULE",
        size_bytes=len(data),
        sha256=_sha256(data),
        imports=tuple(imports),
        exports=tuple(exports),
        sections=tuple(sections),
        debug_sections=tuple(debug_sections),
        metadata={
            "wasm_version": version,
            "custom_sections": custom_sections,
            "memory64": is_memory64,
        },
    )


def parse_binary(data: bytes, *, name: str = "<memory>", fmt: str = "auto") -> BinaryInfo:
    """Parse a raw binary buffer using auto-detection or an explicit format selector."""
    detected = detect_format(data) if fmt == "auto" else fmt
    if detected == "pe":
        return parse_pe(data, name=name)
    if detected == "elf":
        return parse_elf(data, name=name)
    if detected == "macho":
        return parse_macho(data, name=name)
    if detected == "wasm":
        return parse_wasm(data, name=name)
    raise BinaryParseError(f"{name}: unrecognized or unsupported binary format ({detected!r})")


# ============================================================================
# Policy Auditors (Shipping vs Development / Native vs Managed / Backend)
# ============================================================================

def _has_local_path_leak(text: str) -> bool:
    lower = text.lower()
    return any(tok in lower for tok in LOCAL_PATH_LEAK_TOKENS)


def audit_binary_info(
    info: BinaryInfo,
    *,
    profile: str = "shipping",
    language: str = "native",
    backend: str | None = None,
    allowed_extra_needed: frozenset[str] = frozenset(),
    is_host_binary: bool = True,
) -> list[SurfaceFinding]:
    """Evaluate architecture, dynamic import, debug section, and shipping/dev policies on BinaryInfo."""
    if profile not in ("development", "shipping"):
        raise ValueError(f"invalid profile {profile!r}")
    if language not in ("native", "managed"):
        raise ValueError(f"invalid language {language!r}")

    findings: list[SurfaceFinding] = []
    shipping = profile == "shipping"
    native = language == "native"

    if info.format == "pe":
        if info.bits != 64 or info.arch != "x86_64":
            findings.append(
                SurfaceFinding(
                    "pe_invalid_architecture",
                    "error",
                    info.name,
                    f"expected 64-bit x86_64 PE32+, got {info.bits}-bit {info.arch}",
                )
            )
        for dll in info.imports:
            low = dll.lower()
            if shipping and low in PE_SHIPPING_FORBIDDEN_DLLS:
                findings.append(
                    SurfaceFinding(
                        "pe_forbidden_import",
                        "error",
                        info.name,
                        f"shipping PE imports forbidden debug/dev DLL {dll!r}",
                    )
                )
            if native and low in PE_NATIVE_FORBIDDEN_VM_DLLS:
                findings.append(
                    SurfaceFinding(
                        "pe_native_vm_import",
                        "error",
                        info.name,
                        f"native PE must not import managed VM DLL {dll!r}",
                    )
                )
        if shipping and info.debug_sections:
            findings.append(
                SurfaceFinding(
                    "pe_shipping_debug_sections",
                    "error",
                    info.name,
                    f"shipping PE retains debug sections: {list(info.debug_sections)}",
                )
            )
        if shipping:
            for pdb in info.metadata.get("pdb_paths", ()):
                if _has_local_path_leak(pdb):
                    findings.append(
                        SurfaceFinding(
                            "pe_shipping_pdb_path_leak",
                            "error",
                            info.name,
                            f"shipping PE embeds local workspace path in CodeView PDB record: {pdb!r}",
                        )
                    )

    elif info.format == "elf":
        if info.bits != 64:
            findings.append(
                SurfaceFinding("elf_not_64bit", "error", info.name, f"expected ELF64, got {info.bits}-bit ELF")
            )
        if info.arch != "aarch64" or info.endianness != "little":
            findings.append(
                SurfaceFinding(
                    "elf_invalid_architecture",
                    "error",
                    info.name,
                    f"expected little-endian aarch64 ELF, got {info.endianness}-endian {info.arch}",
                )
            )

        allowed_needed = ANDROID_SYSTEM_NEEDED | allowed_extra_needed
        for lib in info.imports:
            low = lib.lower()
            if shipping and low in ANDROID_SHIPPING_FORBIDDEN_LIBS:
                findings.append(
                    SurfaceFinding(
                        "elf_shipping_forbidden_lib",
                        "error",
                        info.name,
                        f"shipping ELF links forbidden diagnostic library {lib!r}",
                    )
                )
            if native and low in ANDROID_NATIVE_FORBIDDEN_VM_LIBS:
                findings.append(
                    SurfaceFinding(
                        "elf_native_vm_import",
                        "error",
                        info.name,
                        f"native ELF must not link managed runtime library {lib!r}",
                    )
                )
            if lib not in allowed_needed:
                findings.append(
                    SurfaceFinding(
                        "elf_unapproved_needed",
                        "error",
                        info.name,
                        f"ELF DT_NEEDED references unapproved library {lib!r}",
                    )
                )

        if is_host_binary and backend == "gles3":
            if "libvulkan.so" in info.imports:
                findings.append(
                    SurfaceFinding(
                        "elf_backend_library_conflict",
                        "error",
                        info.name,
                        "gles3 host ELF must not link libvulkan.so",
                    )
                )
            for req in ("libEGL.so", "libGLESv3.so"):
                if req not in info.imports:
                    findings.append(
                        SurfaceFinding(
                            "elf_backend_library_missing",
                            "error",
                            info.name,
                            f"gles3 host ELF missing required DT_NEEDED {req!r}",
                        )
                    )
        elif is_host_binary and backend == "vulkan":
            for bad in ("libEGL.so", "libGLESv3.so", "libGLESv2.so"):
                if bad in info.imports:
                    findings.append(
                        SurfaceFinding(
                            "elf_backend_library_conflict",
                            "error",
                            info.name,
                            f"vulkan host ELF must not link {bad!r}",
                        )
                    )
            if "libvulkan.so" not in info.imports:
                findings.append(
                    SurfaceFinding(
                        "elf_backend_library_missing",
                        "error",
                        info.name,
                        "vulkan host ELF missing required DT_NEEDED 'libvulkan.so'",
                    )
                )

        if shipping and info.debug_sections:
            findings.append(
                SurfaceFinding(
                    "elf_shipping_debug_sections",
                    "error",
                    info.name,
                    f"shipping ELF retains debug sections: {list(info.debug_sections)}",
                )
            )
        gnu_debuglinks = info.metadata.get("gnu_debuglink_sections", ())
        if shipping and is_host_binary and gnu_debuglinks:
            findings.append(
                SurfaceFinding(
                    "elf_shipping_debug_sections",
                    "error",
                    info.name,
                    f"shipping host ELF retains GNU debuglink sections: {list(gnu_debuglinks)}",
                )
            )
        if shipping:
            for rpath in info.metadata.get("rpaths", ()):
                if _has_local_path_leak(rpath):
                    findings.append(
                        SurfaceFinding(
                            "elf_shipping_rpath_leak",
                            "error",
                            info.name,
                            f"shipping ELF embeds local workspace path in DT_RPATH/DT_RUNPATH: {rpath!r}",
                        )
                    )

    elif info.format == "macho":
        if info.metadata.get("is_fat"):
            findings.append(
                SurfaceFinding(
                    "macho_fat_binary_forbidden",
                    "error",
                    info.name,
                    f"iOS binary must be single-slice arm64, got Fat binary ({info.arch})",
                )
            )
            return findings
        if info.bits != 64 or info.arch != "arm64" or info.endianness != "little":
            findings.append(
                SurfaceFinding(
                    "macho_invalid_architecture",
                    "error",
                    info.name,
                    f"expected 64-bit little-endian arm64 Mach-O, got {info.bits}-bit {info.endianness} {info.arch}",
                )
            )
        if info.file_type != "MH_EXECUTE":
            findings.append(
                SurfaceFinding(
                    "macho_invalid_filetype",
                    "error",
                    info.name,
                    f"expected MH_EXECUTE for App Store static-only binary, got {info.file_type}",
                )
            )
        platforms = info.metadata.get("platforms", ())
        if "iossimulator" in platforms:
            findings.append(
                SurfaceFinding(
                    "macho_simulator_platform_forbidden",
                    "error",
                    info.name,
                    "Mach-O targets iOS Simulator (PLATFORM_IOSSIMULATOR=7); physical iPhoneOS arm64 required",
                )
            )
        elif "ios" not in platforms:
            findings.append(
                SurfaceFinding(
                    "macho_missing_ios_platform",
                    "error",
                    info.name,
                    f"Mach-O missing PLATFORM_IOS (2) in LC_BUILD_VERSION/LC_VERSION_MIN_IPHONEOS (found {platforms})",
                )
            )
        minos = info.metadata.get("minos")
        if minos is None or tuple(minos) < (15, 0, 0):
            findings.append(
                SurfaceFinding(
                    "macho_minos_too_low",
                    "error",
                    info.name,
                    f"Mach-O minimum iOS version must be >= 15.0.0, got {minos!r}",
                )
            )
        if info.metadata.get("rpaths"):
            findings.append(
                SurfaceFinding(
                    "macho_rpath_forbidden",
                    "error",
                    info.name,
                    f"App Store static-only Mach-O forbids LC_RPATH: {info.metadata['rpaths']}",
                )
            )
        for dylib in info.imports:
            low = dylib.lower()
            if not (dylib.startswith("/usr/lib/") or dylib.startswith("/System/Library/Frameworks/")):
                findings.append(
                    SurfaceFinding(
                        "macho_non_system_dylib",
                        "error",
                        info.name,
                        f"App Store static-only Mach-O forbids non-system dylib import {dylib!r}",
                    )
                )
            if any(tok in low for tok in MACHO_FORBIDDEN_DYLIB_TOKENS):
                findings.append(
                    SurfaceFinding(
                        "macho_forbidden_dylib",
                        "error",
                        info.name,
                        f"Mach-O links forbidden graphics/VM dylib {dylib!r}",
                    )
                )
        if backend == "metal" and not any("metal.framework" in d.lower() for d in info.imports):
            findings.append(
                SurfaceFinding(
                    "macho_missing_metal_framework",
                    "error",
                    info.name,
                    "Metal Mach-O binary missing /System/Library/Frameworks/Metal.framework import",
                )
            )
        if shipping and info.debug_sections:
            findings.append(
                SurfaceFinding(
                    "macho_shipping_debug_sections",
                    "error",
                    info.name,
                    f"shipping Mach-O retains DWARF debug sections: {list(info.debug_sections)}",
                )
            )
        if shipping and info.metadata.get("stab_debug_symbols", 0) > 0:
            findings.append(
                SurfaceFinding(
                    "macho_shipping_stab_symbols",
                    "error",
                    info.name,
                    f"shipping Mach-O retains {info.metadata['stab_debug_symbols']} N_STAB debug symbols",
                )
            )

    elif info.format == "wasm":
        if info.arch != "wasm32":
            findings.append(
                SurfaceFinding(
                    "wasm_invalid_architecture",
                    "error",
                    info.name,
                    f"expected wasm32 module, got {info.arch}",
                )
            )
        if shipping and info.debug_sections:
            findings.append(
                SurfaceFinding(
                    "wasm_shipping_debug_sections",
                    "error",
                    info.name,
                    f"shipping WASM retains debug custom sections: {list(info.debug_sections)}",
                )
            )
        if shipping:
            for exp in info.exports:
                if any(exp.startswith(pref) for pref in WASM_SHIPPING_DEV_PREFIXES):
                    findings.append(
                        SurfaceFinding(
                            "wasm_shipping_dev_export",
                            "error",
                            info.name,
                            f"shipping WASM exports forbidden development symbol {exp!r}",
                        )
                    )
            for imp in info.imports:
                field = imp.split(".", 1)[-1]
                if any(field.startswith(pref) for pref in WASM_SHIPPING_DEV_PREFIXES):
                    findings.append(
                        SurfaceFinding(
                            "wasm_shipping_dev_import",
                            "error",
                            info.name,
                            f"shipping WASM imports forbidden development symbol {imp!r}",
                        )
                    )
        if native:
            for sym in (*info.exports, *(i.split(".", 1)[-1] for i in info.imports)):
                if any(sym.startswith(pref) for pref in WASM_NATIVE_VM_PREFIXES):
                    findings.append(
                        SurfaceFinding(
                            "wasm_native_vm_symbol",
                            "error",
                            info.name,
                            f"native WASM contains managed runtime symbol {sym!r}",
                        )
                    )

    return findings


def audit_binary_bytes(
    data: bytes,
    *,
    name: str,
    profile: str = "shipping",
    language: str = "native",
    backend: str | None = None,
    fmt: str = "auto",
) -> BinaryAuditReport:
    """Parse and audit a single raw binary buffer."""
    try:
        info = parse_binary(data, name=name, fmt=fmt)
    except BinaryParseError as exc:
        return BinaryAuditReport(
            target=name,
            profile=profile,
            language=language,
            backend=backend,
            ok=False,
            binaries=(),
            findings=(SurfaceFinding("parse_error", "error", name, str(exc)),),
        )
    findings = audit_binary_info(info, profile=profile, language=language, backend=backend)
    return BinaryAuditReport(
        target=name,
        profile=profile,
        language=language,
        backend=backend,
        ok=(len(findings) == 0),
        binaries=(info,),
        findings=tuple(findings),
    )


def audit_apk(
    apk_path: Path,
    *,
    profile: str = "shipping",
    language: str = "native",
    backend: str | None = None,
) -> BinaryAuditReport:
    """Audit all native ELF shared libraries and ABI/shipping constraints inside an Android APK."""
    findings: list[SurfaceFinding] = []
    binaries: list[BinaryInfo] = []
    target_str = apk_path.as_posix()

    try:
        _check_plain_path(apk_path)
    except (OSError, BinaryParseError) as exc:
        return BinaryAuditReport(
            target=target_str,
            profile=profile,
            language=language,
            backend=backend,
            ok=False,
            binaries=(),
            findings=(SurfaceFinding("invalid_path", "error", target_str, str(exc)),),
        )

    try:
        with zipfile.ZipFile(apk_path, "r") as zf:
            names = sorted(zf.namelist())
            other_abis = [n for n in names if n.startswith("lib/") and not n.startswith("lib/arm64-v8a/")]
            if other_abis:
                findings.append(
                    SurfaceFinding(
                        "apk_non_arm64_abi",
                        "error",
                        target_str,
                        f"APK contains non-arm64-v8a libraries: {other_abis[:5]}",
                    )
                )

            so_entries = [n for n in names if n.startswith("lib/arm64-v8a/") and n.endswith(".so")]
            host_entry = "lib/arm64-v8a/libnova_android_host.so"
            if host_entry not in so_entries:
                findings.append(
                    SurfaceFinding("apk_missing_host_so", "error", target_str, f"APK missing {host_entry}")
                )

            bundled_basenames = frozenset(Path(n).name for n in so_entries)
            if profile == "shipping":
                for lib_name in sorted(ANDROID_SHIPPING_FORBIDDEN_LIBS):
                    if lib_name in bundled_basenames:
                        findings.append(
                            SurfaceFinding(
                                "apk_shipping_forbidden_diag_lib",
                                "error",
                                f"{target_str}!lib/arm64-v8a/{lib_name}",
                                f"shipping APK bundles forbidden CoreCLR diagnostic library {lib_name!r}",
                            )
                        )
            if language == "native":
                vm_entries = [
                    n
                    for n in names
                    if n.endswith(".dll") or Path(n).name.lower() in ANDROID_NATIVE_FORBIDDEN_VM_LIBS
                ]
                if vm_entries:
                    findings.append(
                        SurfaceFinding(
                            "apk_native_vm_payload",
                            "error",
                            target_str,
                            f"native APK contains forbidden managed VM files: {vm_entries[:5]}",
                        )
                    )
            elif "libcoreclr.so" not in bundled_basenames:
                findings.append(
                    SurfaceFinding(
                        "apk_managed_missing_coreclr",
                        "error",
                        target_str,
                        "managed APK missing lib/arm64-v8a/libcoreclr.so",
                    )
                )

            for entry in so_entries:
                raw = zf.read(entry)
                is_host = entry == host_entry
                try:
                    info = parse_elf(raw, name=entry)
                except BinaryParseError as exc:
                    findings.append(SurfaceFinding("parse_error", "error", entry, str(exc)))
                    continue
                binaries.append(info)
                # Intra-bundle CoreCLR/Mono .so dependencies are allowed for managed non-host libraries.
                extra_allowed = bundled_basenames if (language == "managed" and not is_host) else frozenset()
                findings.extend(
                    audit_binary_info(
                        info,
                        profile=profile,
                        language=language,
                        backend=backend if is_host else None,
                        allowed_extra_needed=extra_allowed,
                        is_host_binary=is_host,
                    )
                )
    except (OSError, zipfile.BadZipFile) as exc:
        findings.append(SurfaceFinding("parse_error", "error", target_str, f"invalid APK archive: {exc}"))

    return BinaryAuditReport(
        target=target_str,
        profile=profile,
        language=language,
        backend=backend,
        ok=(len(findings) == 0),
        binaries=tuple(binaries),
        findings=tuple(findings),
    )


def audit_ipa(
    ipa_path: Path,
    *,
    profile: str = "shipping",
    language: str = "native",
    backend: str | None = "metal",
) -> BinaryAuditReport:
    """Audit Mach-O executable and App Store static-only constraints inside an iOS .ipa archive."""
    findings: list[SurfaceFinding] = []
    binaries: list[BinaryInfo] = []
    target_str = ipa_path.as_posix()

    try:
        _check_plain_path(ipa_path)
    except (OSError, BinaryParseError) as exc:
        return BinaryAuditReport(
            target=target_str,
            profile=profile,
            language=language,
            backend=backend,
            ok=False,
            binaries=(),
            findings=(SurfaceFinding("invalid_path", "error", target_str, str(exc)),),
        )

    try:
        with zipfile.ZipFile(ipa_path, "r") as zf:
            names = sorted(zf.namelist())
            forbidden_dyn = [
                n for n in names if n.lower().endswith((".dylib", ".so")) or ".framework/" in n.lower()
            ]
            if forbidden_dyn:
                findings.append(
                    SurfaceFinding(
                        "ipa_forbidden_dynamic_library",
                        "error",
                        target_str,
                        f"App Store static-only IPA contains dynamic libraries/frameworks: {forbidden_dyn[:5]}",
                    )
                )

            macho_found = False
            for entry in names:
                if entry.endswith("/") or not entry.startswith("Payload/"):
                    continue
                parts = entry.split("/")
                if len(parts) == 3 and parts[1].endswith(".app") and not parts[2].endswith(
                    (".plist", ".json", ".pack", ".png", ".car", ".nib", ".mobileprovision")
                ):
                    raw = zf.read(entry)
                    if detect_format(raw) == "macho":
                        macho_found = True
                        try:
                            info = parse_macho(raw, name=entry)
                        except BinaryParseError as exc:
                            findings.append(SurfaceFinding("parse_error", "error", entry, str(exc)))
                            continue
                        binaries.append(info)
                        findings.extend(
                            audit_binary_info(info, profile=profile, language=language, backend=backend)
                        )
            if not macho_found:
                findings.append(
                    SurfaceFinding("ipa_missing_macho_executable", "error", target_str, "no Mach-O executable found under Payload/*.app/")
                )
    except (OSError, zipfile.BadZipFile) as exc:
        findings.append(SurfaceFinding("parse_error", "error", target_str, f"invalid IPA archive: {exc}"))

    return BinaryAuditReport(
        target=target_str,
        profile=profile,
        language=language,
        backend=backend,
        ok=(len(findings) == 0),
        binaries=tuple(binaries),
        findings=tuple(findings),
    )


def audit_path(
    path: Path,
    *,
    profile: str = "shipping",
    language: str = "native",
    backend: str | None = None,
    fmt: str = "auto",
) -> BinaryAuditReport:
    """Audit a standalone binary file (PE/ELF/Mach-O/WASM) or container archive (APK/IPA)."""
    p = Path(path)
    if fmt == "apk" or (fmt == "auto" and p.suffix.lower() == ".apk"):
        return audit_apk(p, profile=profile, language=language, backend=backend)
    if fmt == "ipa" or (fmt == "auto" and p.suffix.lower() == ".ipa"):
        return audit_ipa(p, profile=profile, language=language, backend=backend or "metal")
    try:
        _check_plain_path(p)
        data = p.read_bytes()
    except (OSError, BinaryParseError) as exc:
        return BinaryAuditReport(
            target=p.as_posix(),
            profile=profile,
            language=language,
            backend=backend,
            ok=False,
            binaries=(),
            findings=(SurfaceFinding("invalid_path", "error", p.as_posix(), str(exc)),),
        )
    return audit_binary_bytes(data, name=p.as_posix(), profile=profile, language=language, backend=backend, fmt=fmt)


def _format_human(report: BinaryAuditReport) -> str:
    lines = [
        f"Binary Surface Audit: {'PASS' if report.ok else 'FAIL'} "
        f"(profile={report.profile}, language={report.language}, backend={report.backend or 'any'})",
        f"Target: {report.target}",
        f"Binaries inspected: {len(report.binaries)}",
    ]
    for b in report.binaries:
        lines.append(
            f"  * {b.name}: {b.format.upper()} {b.bits}-bit {b.arch} ({b.file_type}), "
            f"{b.size_bytes} B, imports={len(b.imports)}, debug_sections={len(b.debug_sections)}"
        )
    if report.findings:
        lines.append(f"Findings ({len(report.findings)}):")
        for f in report.findings:
            lines.append(f"  - [{f.code}] ({f.target}) {f.message}")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Static binary format & surface auditor (PE, ELF64/ARM64, Mach-O ARM64, WASM, APK, IPA)."
    )
    parser.add_argument("target", type=Path, help="Path to binary (.exe/.dll/.so/.wasm/Mach-O) or container (.apk/.ipa).")
    parser.add_argument("--profile", choices=("shipping", "development"), default="shipping")
    parser.add_argument("--language", choices=("native", "managed"), default="native")
    parser.add_argument("--backend", choices=("d3d12", "webgl2", "gles3", "vulkan", "metal"), default=None)
    parser.add_argument("--format", dest="fmt", choices=("auto", "pe", "elf", "macho", "wasm", "apk", "ipa"), default="auto")
    parser.add_argument("--json", action="store_true", help="Emit deterministic JSON report.")
    args = parser.parse_args(argv)

    report = audit_path(args.target, profile=args.profile, language=args.language, backend=args.backend, fmt=args.fmt)
    if args.json:
        print(json.dumps(report.to_dict(), indent=2, sort_keys=True))
    else:
        print(_format_human(report))
    return 0 if report.ok else 1


if __name__ == "__main__":
    sys.exit(main())
