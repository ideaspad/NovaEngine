"""Verify Nova Foundation header closure, standalone headers and linked imports.

Checks (BUILD-02/03, MIG-01..03):
  * upstream sources.json / LICENSE-Godot.txt match probes/foundation and digests
  * every Foundation C++ include is relative inside engine/foundation or an
    ADR-0012-permitted support header; no Godot object/global-state coupling
  * every public header compiles standalone with -Wall -Wextra -Werror and
    -fno-exceptions -fno-rtti on the selected compiler; transitive dependencies
    contain no forbidden STL container/string header
  * link map and binary imports contain no window/GPU/UI/audio library or API
  * the test binary imports the nova_foundation static library symbol
"""

import argparse
import hashlib
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

ALLOWED_SYSTEM_HEADERS = {
    "stddef.h", "stdint.h", "limits", "type_traits", "utility",
    "initializer_list", "atomic", "new", "string.h", "cstring",
    "stdlib.h", "math.h", "cmath", "stdio.h", "assert.h",
}

# ADR-0012 permits C++20 thread primitives; keep production Foundation headers
# strictly free of <thread> and allow it only in Foundation unit tests.
ALLOWED_TEST_SYSTEM_HEADERS = ALLOWED_SYSTEM_HEADERS | {"thread"}

FORBIDDEN_HEADERS = set("""
algorithm any array bitset deque execution expected filesystem flat_map flat_set
format forward_list fstream functional generator hive inplace_vector iomanip ios
iosfwd iostream istream iterator list map mdspan memory memory_resource numeric
optional ostream print queue random ranges ratio regex scoped_allocator set
span spanstream sstream stack stacktrace string string_view strstream syncstream
tuple typeindex unordered_map unordered_set valarray variant vector
""".split())

# Window / GPU / UI / audio libraries and integration layers that must never be
# pulled into the pure Foundation target (ADR-0024).
FORBIDDEN_LIBRARY_TOKENS = [
    "opengl", "vulkan", "libsdl", "sdl2", "sdl3", "glfw", "egl", "glesv2",
    "glesv3", "aaudio", "opensles", "openal", "freetype", "harfbuzz",
    "rmlui", "dascript", "jnigraphics", "android_native_app_glue",
    "d3d11", "d3d12", "dxgi", "user32", "gdi32", "xaudio2", "opengl32",
    "metal", "metalkit", "quartzcore", "uikit", "avfoundation", "audiotoolbox",
]

FORBIDDEN_WASM_TOKENS = [
    "webgl", "opengl", "sdl", "audio", "openal", "glfw", "vulkan",
    "xaudio", "freetype", "rmlui", "gles", "webgpu", "canvas",
]

FORBIDDEN_ANDROID_LIBS = [
    "libegl", "libglesv2", "libglesv3", "libvulkan", "libaaudio",
    "libopensles", "libandroid", "libjnigraphics", "libfreetype",
    "libharfbuzz", "librmlui", "libsdl",
]

ALLOWED_ANDROID_LIBS = {
    "libc.so", "libm.so", "libdl.so", "liblog.so", "libc++_shared.so",
}

COUPLING_TOKENS = re.compile(
    r"\b(?:godot|ClassDB|SceneTree|MainLoop|RenderingServer|EditorNode|"
    r"OS::|Engine::|Node::|Object::|RID_Owner|PagedAllocator|SafeRefCount|"
    r"Variant)\b",
    re.IGNORECASE,
)

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)


def strip_comments_and_strings(text):
    """Preserve line count; blank out comments and string/char literals."""
    out = []
    i = 0
    n = len(text)
    state = "code"
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "code":
            if ch == "/" and nxt == "/":
                state = "line_comment"
                out.append("  ")
                i += 2
                continue
            if ch == "/" and nxt == "*":
                state = "block_comment"
                out.append("  ")
                i += 2
                continue
            if ch == '"':
                state = "string"
                out.append(" ")
                i += 1
                continue
            if ch == "'":
                state = "char"
                out.append(" ")
                i += 1
                continue
            out.append(ch)
            i += 1
        elif state == "line_comment":
            if ch == "\n":
                state = "code"
                out.append("\n")
            else:
                out.append(" ")
            i += 1
        elif state == "block_comment":
            if ch == "*" and nxt == "/":
                state = "code"
                out.append("  ")
                i += 2
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
        elif state in ("string", "char"):
            if ch == "\\" and i + 1 < n:
                out.append("  ")
                i += 2
                continue
            if (state == "string" and ch == '"') or (state == "char" and ch == "'"):
                state = "code"
                out.append(" ")
                i += 1
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
    return "".join(out)


def sha256_file(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def license_matches_checkout(data, expected):
    # Git can convert an all-LF text blob to CRLF on Windows. Require the
    # complete inverse transform, rejecting mixed endings and other changes.
    if hashlib.sha256(data).hexdigest() == expected:
        return True
    canonical = data.replace(b"\r\n", b"\n")
    return (canonical.replace(b"\n", b"\r\n") == data
            and hashlib.sha256(canonical).hexdigest() == expected)


def check_ledger(root, errors, notes):
    upstream = root / "engine/foundation/upstream"
    probe = root / "probes/foundation"
    sources_path = upstream / "sources.json"
    if not sources_path.is_file():
        errors.append("missing engine/foundation/upstream/sources.json")
        return
    sources = json.loads(sources_path.read_text(encoding="utf8"))
    probe_sources = json.loads((probe / "sources.json").read_text(encoding="utf8"))
    if sources.get("godot") != probe_sources.get("godot"):
        errors.append("upstream sources.json Godot ledger differs from probes/foundation/sources.json")
    godot = sources["godot"]
    if godot.get("commit") != "f62fdbde15035c5576dad93e586201f4d41ef0cb":
        errors.append("upstream commit is not pinned to f62fdbde15035c5576dad93e586201f4d41ef0cb")
    license_path = upstream / "LICENSE-Godot.txt"
    expected_license = godot["sha256"]["LICENSE.txt"]
    license_bytes = license_path.read_bytes()
    if not license_matches_checkout(license_bytes, expected_license):
        errors.append("LICENSE-Godot.txt SHA-256 differs from upstream LICENSE.txt digest")
    elif sha256_file(license_path) != expected_license:
        notes.append(f"license: CRLF checkout, verified LF blob sha256={expected_license}")
    if license_bytes != (probe / "LICENSE-Godot.txt").read_bytes():
        errors.append("LICENSE-Godot.txt differs from probes/foundation copy")
    notes.append(
        f"ledger: Godot {godot.get('ref')} {godot.get('commit')} with "
        f"{len(godot.get('sha256', {})) + len(godot.get('reviewed_headers', {}))} pinned digests")


def check_sources(root, errors, notes):
    foundation = root / "engine/foundation"
    files = sorted(
        p for p in foundation.rglob("*")
        if p.suffix.lower() in {".hpp", ".h", ".cpp", ".cc", ".cxx"}
    )
    if not files:
        errors.append("no C++ files found under engine/foundation")
        return
    include_count = 0
    for path in files:
        raw = path.read_text(encoding="utf-8-sig")
        stripped = strip_comments_and_strings(raw)
        rel = path.relative_to(root).as_posix()
        rel_foundation_parts = path.relative_to(foundation).parts
        is_test_file = bool(rel_foundation_parts) and rel_foundation_parts[0] == "tests"
        allowed_headers = ALLOWED_TEST_SYSTEM_HEADERS if is_test_file else ALLOWED_SYSTEM_HEADERS
        for match in COUPLING_TOKENS.finditer(stripped):
            line = stripped.count("\n", 0, match.start()) + 1
            errors.append(f"{rel}:{line}: forbidden Godot/global coupling token {match.group(0)}")
        for match in INCLUDE_RE.finditer(raw):
            delimiter, target = match.group(1), match.group(2)
            line = raw.count("\n", 0, match.start()) + 1
            include_count += 1
            if delimiter == "<":
                pause_intrinsic = rel == "engine/foundation/text/string_name.hpp" and target == "intrin.h"
                if target not in allowed_headers and not pause_intrinsic:
                    errors.append(f"{rel}:{line}: include <{target}> is outside the ADR-0012 support set")
                if target.replace("\\", "/").split("/")[-1].lower() in FORBIDDEN_HEADERS:
                    errors.append(f"{rel}:{line}: forbidden STL header <{target}>")
            else:
                resolved = (path.parent / target).resolve()
                try:
                    resolved.relative_to(foundation.resolve())
                except ValueError:
                    errors.append(f"{rel}:{line}: include \"{target}\" escapes engine/foundation")
                    continue
                if not resolved.is_file():
                    errors.append(f"{rel}:{line}: missing local include \"{target}\"")
    notes.append(f"source closure: {len(files)} C++ files, {include_count} includes checked")


def run_checker_self_test(errors, notes):
    """Negative control: the checker must reject injected forbidden headers,
    <thread> in production headers, OS headers in tests, and Godot coupling."""
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        foundation = root / "engine/foundation"
        tests_dir = foundation / "tests"
        tests_dir.mkdir(parents=True)
        (foundation / "bad_base.hpp").write_text("#pragma once\n#include <vector>\n", encoding="ascii")
        (foundation / "bad_transitive.hpp").write_text('#pragma once\n#include "bad_base.hpp"\n', encoding="ascii")
        (foundation / "bad_coupling.hpp").write_text("#pragma once\nint value = godot::Object::cast;\n", encoding="ascii")
        (foundation / "bad_thread.hpp").write_text("#pragma once\n#include <thread>\n", encoding="ascii")
        (tests_dir / "bad_os.cpp").write_text("#include <windows.h>\n#include <pthread.h>\n", encoding="ascii")
        (tests_dir / "good_thread.cpp").write_text("#include <thread>\n", encoding="ascii")
        synthetic_errors = []
        synthetic_notes = []
        check_sources(root, synthetic_errors, synthetic_notes)
        joined = "\n".join(synthetic_errors)
        caught = (
            "forbidden STL header <vector>" in joined
            and "bad_base.hpp" in joined
            and "forbidden Godot" in joined
            and "bad_thread.hpp:2: include <thread> is outside" in joined
            and "bad_os.cpp:1: include <windows.h> is outside" in joined
            and "bad_os.cpp:2: include <pthread.h> is outside" in joined
            and "good_thread.cpp" not in joined
        )
        if not caught:
            errors.append("checker self-test failed to reject synthetic forbidden include/coupling")
        else:
            notes.append(
                "checker self-test: synthetic forbidden STL, production <thread>, test OS headers, "
                "and coupling token rejected; test <thread> allowed"
            )


def run_compiler(compiler, args, timeout=120):
    command = [compiler, *args]
    try:
        return subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=timeout)
    except OSError:
        if compiler.lower().endswith((".bat", ".cmd")):
            return subprocess.run(["cmd", "/c", *command], capture_output=True, text=True,
                                  errors="replace", timeout=timeout)
        raise


def parse_depfile(path):
    text = path.read_text(encoding="utf8", errors="replace")
    text = text.replace("\\\n", " ")
    if ":" not in text:
        return []
    body = text.split(":", 1)[1]
    tokens = re.findall(r"(?:\\.|[^\s])+", body)
    return [token.replace("\\ ", " ") for token in tokens]


def check_standalone_headers(root, platform, compiler, work_dir, errors, notes, flags=()):
    foundation = root / "engine/foundation"
    headers = sorted(
        p for p in foundation.rglob("*.hpp")
        if "tests" not in p.relative_to(foundation).parts
        and "upstream" not in p.relative_to(foundation).parts
    )
    resolved = shutil.which(compiler) or compiler
    work_dir.mkdir(parents=True, exist_ok=True)
    probe = work_dir / "header_probe.cpp"
    msvc = platform == "windows"
    depfile = work_dir / ("header_probe.json" if msvc else "header_probe.d")
    if not headers:
        errors.append("no public Foundation headers found")
    failures = 0
    transitive_violations = 0
    for header in headers:
        rel = header.relative_to(foundation).as_posix()
        probe.write_text(f'#include "{rel}"\n', encoding="ascii")
        depfile.unlink(missing_ok=True)
        args = [
            "/nologo", "/std:c++20", "/permissive-", "/utf-8", "/W4", "/WX",
            "/EHs-c-", "/GR-", "/Zc:__cplusplus", "/I", str(foundation), "/c",
            "/Fo" + str(work_dir / "header_probe.obj"), "/sourceDependencies",
            str(depfile), str(probe),
        ] if msvc else [
            *flags,
            "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
            "-fno-rtti", "-I", str(foundation), "-fsyntax-only", "-MMD",
            "-MF", str(depfile), str(probe),
        ]
        result = run_compiler(resolved, args)
        if result.returncode != 0:
            failures += 1
            errors.append(f"standalone header failed ({platform}): {rel}\n{result.stdout}\n{result.stderr}")
            continue
        if not depfile.is_file():
            errors.append(f"{rel}: compiler did not emit dependencies")
            continue
        # MSVC reports toolchain internals as well as project headers. -MMD
        # already excludes system headers for the Clang family.
        if msvc:
            deps = json.loads(depfile.read_text(encoding="utf-8-sig"))["Data"]["Includes"]
            deps = [dep for dep in deps if Path(dep).resolve().is_relative_to(root)]
        else:
            deps = parse_depfile(depfile)
        if header.resolve() not in {Path(dep).resolve() for dep in deps}:
            errors.append(f"{rel}: probe did not compile the requested header")
        for dep in deps:
            if Path(dep).resolve() == probe.resolve():
                continue
            base = dep.replace("\\", "/").split("/")[-1].lower()
            if base in FORBIDDEN_HEADERS or not Path(dep).resolve().is_relative_to(foundation):
                transitive_violations += 1
                errors.append(f"{rel}: forbidden project dependency {dep}")
        depfile.unlink(missing_ok=True)
    probe.unlink(missing_ok=True)
    notes.append(
        f"standalone headers ({platform}, {compiler}): {len(headers) - failures}/{len(headers)} compiled, "
        f"{transitive_violations} forbidden project dependencies")


def read_cstr(data, offset):
    end = data.find(b"\x00", offset)
    if end < 0:
        return ""
    return data[offset:end].decode("ascii", errors="replace")


def parse_elf_needed(data):
    """Parse DT_NEEDED shared library dependencies from an Android ELF32/ELF64 binary."""
    if len(data) < 52 or data[:4] != b"\x7fELF":
        raise ValueError("not an ELF binary")
    elf_class = data[4]
    endian = data[5]
    if elf_class not in (1, 2) or endian != 1:
        raise ValueError(f"unsupported ELF format class={elf_class} endian={endian}")
    is64 = elf_class == 2
    if is64:
        if len(data) < 62:
            raise ValueError("truncated ELF64 header")
        e_machine = struct.unpack_from("<H", data, 18)[0]
        e_shoff = struct.unpack_from("<Q", data, 40)[0]
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
        min_sh_size = 44
    else:
        e_machine = struct.unpack_from("<H", data, 18)[0]
        e_shoff = struct.unpack_from("<I", data, 32)[0]
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 46)
        min_sh_size = 28
    if e_shnum > 0 and (e_shentsize < min_sh_size or e_shoff + e_shnum * e_shentsize > len(data)):
        raise ValueError("truncated or invalid ELF section table")
    sections = []
    for i in range(e_shnum):
        at = e_shoff + i * e_shentsize
        if is64:
            sh_type = struct.unpack_from("<I", data, at + 4)[0]
            sh_offset, sh_size, sh_link = struct.unpack_from("<QQI", data, at + 24)
        else:
            sh_type = struct.unpack_from("<I", data, at + 4)[0]
            sh_offset, sh_size, sh_link = struct.unpack_from("<III", data, at + 16)
        sections.append((sh_type, sh_offset, sh_size, sh_link))
    needed = []
    for sh_type, sh_offset, sh_size, sh_link in sections:
        if sh_type != 6:  # SHT_DYNAMIC
            continue
        if sh_offset + sh_size > len(data):
            raise ValueError("truncated SHT_DYNAMIC section")
        if sh_link >= len(sections):
            raise ValueError("invalid SHT_DYNAMIC string table link")
        _, str_off, str_size, _ = sections[sh_link]
        if str_off + str_size > len(data):
            raise ValueError("truncated SHT_DYNAMIC string table")
        strtab = data[str_off:str_off + str_size]
        step = 16 if is64 else 8
        fmt = "<qQ" if is64 else "<iI"
        for off in range(sh_offset, sh_offset + sh_size - (step - 1), step):
            tag, val = struct.unpack_from(fmt, data, off)
            if tag == 0:  # DT_NULL
                break
            if tag == 1:  # DT_NEEDED
                if val >= len(strtab):
                    raise ValueError("invalid DT_NEEDED string offset")
                needed.append(read_cstr(strtab, val))
    return needed, e_machine, elf_class


class WasmReader:
    def __init__(self, data):
        self.data = data
        self.pos = 0

    def byte(self):
        if self.pos >= len(self.data):
            raise ValueError("truncated wasm binary")
        value = self.data[self.pos]
        self.pos += 1
        return value

    def uleb(self):
        result = 0
        shift = 0
        while True:
            value = self.byte()
            result |= (value & 0x7F) << shift
            if not (value & 0x80):
                return result
            shift += 7
            if shift > 35:
                raise ValueError("malformed wasm uleb128")

    def name(self):
        length = self.uleb()
        if self.pos + length > len(self.data):
            raise ValueError("truncated wasm name")
        value = self.data[self.pos:self.pos + length]
        self.pos += length
        return value.decode("utf-8", errors="replace")


def parse_wasm_imports(data):
    if len(data) < 8 or data[:4] != b"\x00asm":
        raise ValueError("not a wasm binary")
    reader = WasmReader(data)
    reader.pos = 8
    imports = []
    while reader.pos < len(data):
        section_id = reader.byte()
        size = reader.uleb()
        end = reader.pos + size
        if end > len(data):
            raise ValueError("truncated wasm section")
        if section_id == 2:
            count = reader.uleb()
            for _ in range(count):
                module = reader.name()
                field = reader.name()
                kind = reader.byte()
                if kind == 0:
                    reader.uleb()
                elif kind == 1:
                    reader.byte()
                    flags = reader.byte()
                    reader.uleb()
                    if flags & 1:
                        reader.uleb()
                elif kind == 2:
                    flags = reader.byte()
                    reader.uleb()
                    if flags & 1:
                        reader.uleb()
                elif kind == 3:
                    reader.byte()
                    reader.byte()
                else:
                    raise ValueError(f"unknown wasm import kind {kind}")
                imports.append((module, field, kind))
            if reader.pos > end:
                raise ValueError("wasm import section overrun")
        reader.pos = end
    return imports


def windows_dependencies(binary, compiler=None):
    """The supported Windows toolchain provides dumpbin alongside cl.exe."""
    data = binary.read_bytes()
    if len(data) < 64:
        raise ValueError("expected PE x64")
    offset = struct.unpack_from("<I", data, 60)[0]
    if data[:2] != b"MZ" or offset + 6 > len(data) or data[offset:offset + 6] != b"PE\0\0\x64\x86":
        raise ValueError("expected PE x64")
    dumpbin = "dumpbin"
    if compiler and shutil.which("dumpbin") is None:
        sibling = Path(compiler).with_name("dumpbin.exe")
        if sibling.is_file():
            dumpbin = str(sibling)
    result = run_compiler(dumpbin, ["/nologo", "/dependents", str(binary)])
    if result.returncode or "warning" in result.stdout.lower():
        raise ValueError(f"dumpbin failed: {result.stdout} {result.stderr}")
    # Both ordinary and delay-load dependencies occur on indented lines.
    return [line.strip() for line in result.stdout.splitlines()
            if line[:1].isspace() and line.strip().lower().endswith(".dll")]


def ios_dependencies(data):
    """Inspect arm64 device executable load commands, including weak/re-export loads."""
    magic, cpu, _, kind, count, size, _, _ = struct.unpack_from("<8I", data)
    if magic != 0xFEEDFACF or cpu != 0x0100000C or kind != 2:
        raise ValueError("expected arm64 Mach-O executable")
    position = 32
    end = position + size
    if end > len(data):
        raise ValueError("truncated Mach-O commands")
    ios = False
    libraries = []
    for _ in range(count):
        command, length = struct.unpack_from("<II", data, position)
        if length < 8 or length % 8 or position + length > end:
            raise ValueError("invalid load command size")
        if command == 0x32:  # LC_BUILD_VERSION, PLATFORM_IOS (not iOS simulator)
            if length < 24 or struct.unpack_from("<I", data, position + 8)[0] != 2:
                raise ValueError("expected iOS device platform")
            ios = True
        elif command in (0xC, 0x80000018, 0x8000001F, 0x20, 0x80000023):
            name_offset = struct.unpack_from("<I", data, position + 8)[0]
            if not 24 <= name_offset < length:
                raise ValueError("invalid load command name offset")
            library = read_cstr(data[position:position + length], name_offset)
            if not library:
                raise ValueError("empty or unterminated library name")
            libraries.append(library)
        position += length
    if not ios or position != end:
        raise ValueError("missing iOS build version or incomplete load commands")
    return libraries


def check_native_dependencies(platform, libraries, errors):
    if not libraries:
        errors.append(f"{platform}: no runtime dependencies found")
    for library in libraries:
        if platform == "windows":
            # Only the OS base and the MSVC / Universal C runtime are needed.
            allowed = re.fullmatch(
                r"(?:kernel32|ntdll|msvcrt|ucrtbase[d]?|api-ms-win-crt-[a-z0-9-]+|"
                r"(?:vcruntime|msvcp|concrt)\d+(?:_[a-z0-9]+)?d?)\.dll", library.lower())
        else:
            allowed = library in ("/usr/lib/libSystem.B.dylib", "/usr/lib/libc++.1.dylib",
                                  "/usr/lib/libc++abi.dylib")
        if not allowed:
            errors.append(f"{platform}: unexpected library {library}")


def check_link_and_binary(args, errors, notes):
    platform = args.platform
    if args.map_path is not None:
        if not args.map_path.is_file():
            errors.append(f"link map not found: {args.map_path}")
        else:
            map_text = args.map_path.read_text(encoding="utf8", errors="replace")
            # Linkers list searched archives on LOAD lines even when no member
            # is extracted. Only archive members and emitted sections prove real
            # linkage, so exclude LOAD bookkeeping lines from the scan.
            filtered_lines = [
                line for line in map_text.splitlines()
                if not line.lstrip().upper().startswith("LOAD ")
            ]
            filtered = "\n".join(filtered_lines)
            lower = filtered.lower()
            for token in FORBIDDEN_LIBRARY_TOKENS:
                patterns = [f"lib{token}.a", f"lib{token}.so", f"-l{token}",
                            f"{token}.lib", f"{token}.framework/", f"lib{token}.dylib"]
                for pattern in patterns:
                    if pattern in lower:
                        errors.append(f"link map references forbidden library {pattern}")
            # MSVC abbreviates a static library member to Library:Member.obj.
            # A statically linked dependency can be absent from the PE imports.
            if platform == "windows":
                for member in re.finditer(r"(?:^|\s)([\w.-]+):\S+\.obj\b", lower):
                    archive = member.group(1)
                    if archive.startswith(("nova_kernel", "nova_platform", "nova_scene")) or any(
                            token in archive for token in FORBIDDEN_LIBRARY_TOKENS):
                        errors.append(f"link map includes forbidden archive {archive}")
            for element in ("engine/kernel/", "engine/platform/", "engine/scene/", "shells/", "probes/"):
                if element in filtered.replace("\\", "/").lower():
                    errors.append(f"link map includes object from {element}")
            # A stringified assertion mentioning the function is not a symbol.
            if not re.search(r"_ZN4nova20FoundationVersionTagEv|\?FoundationVersionTag@nova@@|"
                             r"nova::FoundationVersionTag\(\)", filtered):
                errors.append("link map does not show FoundationVersionTag from nova_foundation")
            notes.append(f"link map: {args.map_path.name} checked ({len(map_text)} bytes)")

    if args.binary is None:
        errors.append("--binary is required")
        return
    binary = args.binary
    if platform == "wasm" and binary.suffix.lower() != ".wasm":
        wasm_sibling = binary.with_suffix(".wasm")
        if wasm_sibling.is_file():
            binary = wasm_sibling
    if not binary.is_file():
        errors.append(f"binary not found: {binary}")
        return
    notes.append(f"binary: {binary.name} sha256={sha256_file(binary)}")
    if platform in ("windows", "ios"):
        try:
            compiler = getattr(args, "compiler", None)
            libraries = (windows_dependencies(binary, compiler) if platform == "windows"
                         else ios_dependencies(binary.read_bytes()))
        except (ValueError, struct.error, OSError, subprocess.SubprocessError) as exc:
            errors.append(f"{platform} inspection failed: {exc}")
            return
        check_native_dependencies(platform, libraries, errors)
        notes.append(f"{platform} libraries: {libraries}")
    elif platform == "android":
        try:
            needed, machine, elf_class = parse_elf_needed(binary.read_bytes())
        except (ValueError, struct.error) as exc:
            errors.append(f"ELF parse failed: {exc}")
            return
        if machine != 0xB7 or elf_class != 2 or not needed:
            errors.append("expected dynamically linked Android arm64 ELF")
        lower_needed = [lib.lower() for lib in needed]
        for lib in lower_needed:
            for token in FORBIDDEN_ANDROID_LIBS:
                if token in lib:
                    errors.append(f"android binary links forbidden library {lib}")
            if lib not in ALLOWED_ANDROID_LIBS:
                errors.append(
                    f"android binary links unexpected library {lib} "
                    f"(allowed: {', '.join(sorted(ALLOWED_ANDROID_LIBS))})"
                )
        notes.append(
            f"android ELF{64 if elf_class == 2 else 32}: machine={machine:#x}, "
            f"DT_NEEDED={needed}; no forbidden window/GPU/UI/audio libraries")
        print(f"ANDROID_DT_NEEDED={','.join(needed)}")
    else:
        wasm_data = binary.read_bytes()
        try:
            imports = parse_wasm_imports(wasm_data)
        except (ValueError, IndexError) as exc:
            errors.append(f"wasm parse failed: {exc}")
            return
        for module, field, _kind in imports:
            combined = f"{module}.{field}".lower()
            for token in FORBIDDEN_WASM_TOKENS:
                if token in combined:
                    errors.append(f"wasm binary imports forbidden symbol {module}.{field}")
        modules = sorted({module for module, _field, _kind in imports})
        allowed_modules = {"env", "wasi_snapshot_preview1", "aot"}
        for module in modules:
            if module not in allowed_modules:
                errors.append(f"wasm binary imports from unexpected module {module}")
        js_sibling = args.binary if args.binary.suffix.lower() == ".js" else None
        if js_sibling is not None and js_sibling.is_file():
            glue = js_sibling.read_text(encoding="utf8", errors="replace")
            for token in ("SDL", "RmlUi", "OpenGL", "XAudio", "DirectSound", "Vulkan"):
                if token in glue:
                    errors.append(f"wasm glue references forbidden library token {token}")
        notes.append(
            f"wasm binary: {len(wasm_data)} bytes, {len(imports)} import(s) from modules {modules}; "
            f"sample imports {[f'{m}.{f}' for m, f, _ in imports[:6]]}")
        print("WASM_IMPORT_MODULES=" + ",".join(modules))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--platform", required=True, choices=("wasm", "android", "windows", "ios"))
    parser.add_argument("--compiler", default=None)
    parser.add_argument("--target")
    parser.add_argument("--sysroot")
    parser.add_argument("--ios-min")
    parser.add_argument("--map", dest="map_path", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--work-dir", type=Path, default=None)
    parser.add_argument("--skip-headers", action="store_true")
    parser.add_argument("--godot", type=Path, default=None, help="Optional pinned Godot source root")
    args = parser.parse_args()
    root = args.root.resolve()
    errors = []
    notes = []
    if args.compiler is None:
        args.compiler = {"wasm": "em++", "windows": "cl"}.get(args.platform, "clang++")
    check_ledger(root, errors, notes)
    check_sources(root, errors, notes)
    run_checker_self_test(errors, notes)
    if not args.skip_headers:
        flags = []
        if args.platform == "android":
            if not args.target or not args.target.startswith("aarch64-") or not args.sysroot:
                parser.error("Android header checks require --target=aarch64-... and --sysroot")
            flags = ["--target=" + args.target, "--sysroot=" + args.sysroot]
        elif args.platform == "ios":
            sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"],
                                          text=True).strip()
            flags = ["-isysroot", sdk, "-arch", "arm64"]
            if args.ios_min:
                flags.append("-miphoneos-version-min=" + args.ios_min)
        if args.work_dir:
            args.work_dir.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=args.work_dir) as temporary:
            check_standalone_headers(root, args.platform, args.compiler, Path(temporary).resolve(),
                                     errors, notes, flags)
    else:
        notes.append("standalone headers skipped, link-only diagnostic")
    check_link_and_binary(args, errors, notes)
    if args.godot is not None:
        sources = json.loads((root / "engine/foundation/upstream/sources.json").read_text(encoding="utf8"))
        godot = sources["godot"]
        digests = dict(godot.get("sha256", {}))
        digests.update(godot.get("reviewed_headers", {}))
        checked = 0
        for name, expected in digests.items():
            path = args.godot / name
            if not path.is_file() or sha256_file(path) != expected:
                errors.append(f"upstream Godot file digest mismatch: {name}")
            checked += 1
        notes.append(f"upstream Godot comparison: {checked - len([e for e in errors if 'Godot file' in e])}/{checked} digests match")
    for line in notes:
        print("NOTE " + line)
    for error in errors:
        print("ERROR " + error, file=sys.stderr)
    print("RESULT " + ("FAIL" if errors else "PASS") + f" platform={args.platform}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
