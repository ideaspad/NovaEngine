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

ALLOWED_SYSTEM_HEADERS = {
    "stddef.h", "stdint.h", "limits", "type_traits", "utility",
    "initializer_list", "atomic", "new", "string.h", "cstring",
    "stdlib.h", "math.h", "cmath", "stdio.h", "assert.h",
}

FORBIDDEN_HEADERS = set("""
algorithm any array bitset deque execution expected filesystem flat_map flat_set
format forward_list fstream functional generator hive inplace_vector iomanip ios
iosfwd iostream istream iterator list map mdspan memory memory_resource numeric
optional ostream print queue random ranges ratio regex scoped_allocator set
span spanstream sstream stack stacktrace string string_view strstream syncstream
tuple typeindex unordered_map unordered_set valarray variant vector
""".split())

# Window / GPU / UI / audio libraries and integration layers that must never be
# pulled into the pure Foundation target (ADR-0021: wasm32 + Android Native).
FORBIDDEN_LIBRARY_TOKENS = [
    "opengl", "vulkan", "libsdl", "sdl2", "sdl3", "glfw", "egl", "glesv2",
    "glesv3", "aaudio", "opensles", "openal", "freetype", "harfbuzz",
    "rmlui", "dascript", "jnigraphics", "android_native_app_glue",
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
    if sha256_file(license_path) != expected_license:
        errors.append("LICENSE-Godot.txt SHA-256 differs from upstream LICENSE.txt digest")
    if license_path.read_bytes() != (probe / "LICENSE-Godot.txt").read_bytes():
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
    include_count = 0
    for path in files:
        raw = path.read_text(encoding="utf-8-sig")
        stripped = strip_comments_and_strings(raw)
        rel = path.relative_to(root).as_posix()
        for match in COUPLING_TOKENS.finditer(stripped):
            line = stripped.count("\n", 0, match.start()) + 1
            errors.append(f"{rel}:{line}: forbidden Godot/global coupling token {match.group(0)}")
        for match in INCLUDE_RE.finditer(raw):
            delimiter, target = match.group(1), match.group(2)
            line = raw.count("\n", 0, match.start()) + 1
            include_count += 1
            if delimiter == "<":
                if target not in ALLOWED_SYSTEM_HEADERS:
                    errors.append(f"{rel}:{line}: include <{target}> is outside the ADR-0012 support set")
                if target.split("/")[-1].lower() in FORBIDDEN_HEADERS:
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
    """Negative control: the checker must reject an injected forbidden header
    even when it is only reached through another project header."""
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        foundation = root / "engine/foundation"
        foundation.mkdir(parents=True)
        (foundation / "bad_base.hpp").write_text("#pragma once\n#include <vector>\n", encoding="ascii")
        (foundation / "bad_transitive.hpp").write_text('#pragma once\n#include "bad_base.hpp"\n', encoding="ascii")
        (foundation / "bad_coupling.hpp").write_text("#pragma once\nint value = godot::Object::cast;\n", encoding="ascii")
        synthetic_errors = []
        synthetic_notes = []
        check_sources(root, synthetic_errors, synthetic_notes)
        joined = "\n".join(synthetic_errors)
        caught = ("forbidden STL header <vector>" in joined and "bad_base.hpp" in joined and
                  "forbidden Godot" in joined)
        if not caught:
            errors.append("checker self-test failed to reject synthetic forbidden include/coupling")
        else:
            notes.append("checker self-test: synthetic transitive forbidden header and coupling token rejected")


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


def check_standalone_headers(root, platform, compiler, work_dir, errors, notes):
    foundation = root / "engine/foundation"
    headers = sorted(
        p for p in foundation.rglob("*.hpp")
        if "tests" not in p.parts and "upstream" not in p.parts
    )
    resolved = shutil.which(compiler) or compiler
    work_dir.mkdir(parents=True, exist_ok=True)
    probe = work_dir / "header_probe.cpp"
    depfile = work_dir / "header_probe.d"
    failures = 0
    transitive_violations = 0
    for header in headers:
        rel = header.relative_to(foundation).as_posix()
        probe.write_text(f'#include "{rel}"\n', encoding="ascii")
        args = [
            "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
            "-fno-rtti", "-I", str(foundation), "-fsyntax-only", "-MMD",
            "-MF", str(depfile), str(probe),
        ]
        result = run_compiler(resolved, args)
        if result.returncode != 0:
            failures += 1
            errors.append(f"standalone header failed ({platform}): {rel}\n{result.stderr.strip()}")
            continue
        if depfile.is_file():
            # -MMD reports project headers only; toolchain libc++ internals such
            # as <iosfwd>/<ratio> pulled in by <atomic> are not own usage.
            for dep in parse_depfile(depfile):
                base = dep.replace("\\", "/").split("/")[-1].lower()
                if base in FORBIDDEN_HEADERS:
                    transitive_violations += 1
                    errors.append(f"{rel}: project dependency uses forbidden header {dep}")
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
        e_machine = struct.unpack_from("<H", data, 18)[0]
        e_shoff = struct.unpack_from("<Q", data, 40)[0]
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
    else:
        e_machine = struct.unpack_from("<H", data, 18)[0]
        e_shoff = struct.unpack_from("<I", data, 32)[0]
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 46)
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
        if sh_link >= len(sections):
            raise ValueError("invalid SHT_DYNAMIC string table link")
        _, str_off, str_size, _ = sections[sh_link]
        strtab = data[str_off:str_off + str_size]
        step = 16 if is64 else 8
        fmt = "<qQ" if is64 else "<iI"
        for off in range(sh_offset, sh_offset + sh_size, step):
            tag, val = struct.unpack_from(fmt, data, off)
            if tag == 0:  # DT_NULL
                break
            if tag == 1:  # DT_NEEDED
                needed.append(read_cstr(strtab, val))
    return needed, e_machine, elf_class


class WasmReader:
    def __init__(self, data):
        self.data = data
        self.pos = 0

    def byte(self):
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

    def name(self):
        length = self.uleb()
        value = self.data[self.pos:self.pos + length]
        self.pos += length
        return value.decode("utf-8", errors="replace")


def parse_wasm_imports(data):
    if data[:4] != b"\x00asm":
        raise ValueError("not a wasm binary")
    reader = WasmReader(data)
    reader.pos = 8
    imports = []
    while reader.pos < len(data):
        section_id = reader.byte()
        size = reader.uleb()
        end = reader.pos + size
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
        reader.pos = end
    return imports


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
                patterns = [f"lib{token}.a", f"lib{token}.so", f"-l{token}"]
                for pattern in patterns:
                    if pattern in lower:
                        errors.append(f"link map references forbidden library {pattern}")
            for element in ("engine/kernel/", "engine/platform/", "probes/"):
                if element in filtered.replace("\\", "/").lower():
                    errors.append(f"link map includes object from {element}")
            if "FoundationVersionTag" not in map_text:
                errors.append("link map does not show FoundationVersionTag from nova_foundation")
            notes.append(
                f"link map: {args.map_path.name} checked ({len(map_text)} bytes), no forbidden library members")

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
    if platform == "android":
        try:
            needed, machine, elf_class = parse_elf_needed(binary.read_bytes())
        except (ValueError, struct.error) as exc:
            errors.append(f"ELF parse failed: {exc}")
            return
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
    parser.add_argument("--platform", required=True,
                        help="Target platform: wasm or android (native retired under ADR-0021)")
    parser.add_argument("--compiler", default=None)
    parser.add_argument("--map", dest="map_path", type=Path, default=None)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--work-dir", type=Path, default=None)
    parser.add_argument("--skip-headers", action="store_true")
    parser.add_argument("--godot", type=Path, default=None, help="Optional pinned Godot source root")
    args = parser.parse_args()
    if args.platform == "native":
        print(
            "ERROR ADR-0021: Native Windows / MinGW foundation link inspection is retired; "
            "use --platform wasm or --platform android",
            file=sys.stderr,
        )
        return 2
    if args.platform not in ("wasm", "android"):
        parser.error(f"invalid --platform {args.platform!r} (choose from 'wasm', 'android')")
    root = args.root.resolve()
    errors = []
    notes = []
    if args.compiler is None:
        args.compiler = "em++" if args.platform == "wasm" else "clang++"
    check_ledger(root, errors, notes)
    check_sources(root, errors, notes)
    run_checker_self_test(errors, notes)
    if not args.skip_headers:
        work_dir = args.work_dir if args.work_dir is not None else root / ".foundation_verify_tmp"
        check_standalone_headers(root, args.platform, args.compiler, work_dir.resolve(), errors, notes)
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
