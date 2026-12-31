"""Cross-platform managed ABI parity test suite for NovaEngine SPEC-010.

Audits struct layouts, calling conventions, [DllImport] / P/Invoke function names
and signatures, state/lifecycle flags, input/status ordinals, project build contracts,
and NOVA_LIBRARY_DEVELOPMENT shipping-API stripping across:
  - Windows  (templates/library/windows/, engine/modules/coreclr/, shells/windows_dx12/library/,
              tests/library/platform/project/Game.cs & project.h)
  - Web      (engine/modules/managed/web/, shells/web/library/host.cpp, templates/library/web/)
  - Android  (engine/modules/managed/android/, shells/android/library/, templates/library/android/)
  - iOS      (engine/modules/managed/ios/, shells/ios/library/host.{hpp,mm}, templates/library/ios/)
against the authoritative C/C++ public headers and ABI specification:
  - sdk/csharp/{abi.json, generate.py, Nova.Language.cs}
  - engine/library/public/nova/{runtime.hpp, frame.hpp}
  - engine/scripting/language/public/nova/language_host.hpp
  - engine/modules/coreclr/public/nova/coreclr.hpp
"""

from __future__ import annotations

import hashlib
import importlib.util
import json
from pathlib import Path
import re
import unittest
import xml.etree.ElementTree as ET


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]

SDK_CSHARP = ROOT / "sdk" / "csharp"
ABI_JSON = SDK_CSHARP / "abi.json"
GENERATE_PY = SDK_CSHARP / "generate.py"
NOVA_LANGUAGE_CS = SDK_CSHARP / "Nova.Language.cs"

RUNTIME_HPP = ROOT / "engine" / "library" / "public" / "nova" / "runtime.hpp"
FRAME_HPP = ROOT / "engine" / "library" / "public" / "nova" / "frame.hpp"
LANGUAGE_HOST_HPP = ROOT / "engine" / "scripting" / "language" / "public" / "nova" / "language_host.hpp"
CORECLR_HPP = ROOT / "engine" / "modules" / "coreclr" / "public" / "nova" / "coreclr.hpp"
CORECLR_LAUNCHER_CPP = ROOT / "engine" / "modules" / "coreclr" / "coreclr_launcher.cpp"
CORECLR_CPP = ROOT / "engine" / "modules" / "coreclr" / "src" / "coreclr.cpp"

ANDROID_CS = ROOT / "engine" / "modules" / "managed" / "android" / "MainActivity.cs"
ANDROID_CSPROJ = ROOT / "engine" / "modules" / "managed" / "android" / "NovaAndroid.csproj"
ANDROID_HOST_CPP = ROOT / "shells" / "android" / "library" / "host.cpp"
ANDROID_NATIVE_CPP = ROOT / "shells" / "android" / "library" / "native_activity.cpp"
ANDROID_CMAKE = ROOT / "templates" / "library" / "android" / "CMakeLists.txt"

IOS_CS = ROOT / "engine" / "modules" / "managed" / "ios" / "AppDelegate.cs"
IOS_CSPROJ = ROOT / "engine" / "modules" / "managed" / "ios" / "NovaIos.csproj"
IOS_HOST_HPP = ROOT / "shells" / "ios" / "library" / "host.hpp"
IOS_HOST_MM = ROOT / "shells" / "ios" / "library" / "host.mm"
IOS_CMAKE = ROOT / "templates" / "library" / "ios" / "CMakeLists.txt"

WEB_CS = ROOT / "engine" / "modules" / "managed" / "web" / "Browser.cs"
WEB_CSPROJ = ROOT / "engine" / "modules" / "managed" / "web" / "NovaBrowser.csproj"
WEB_OPACITY_CPP = ROOT / "engine" / "modules" / "managed" / "web" / "opacity.cpp"
WEB_BOOTSTRAP_JS = ROOT / "engine" / "modules" / "managed" / "web" / "bootstrap.js"
WEB_HOST_CPP = ROOT / "shells" / "web" / "library" / "host.cpp"
WEB_MAIN_JS = ROOT / "templates" / "library" / "web" / "main.js"
WEB_NATIVE_JS = ROOT / "templates" / "library" / "web" / "native.js"
WEB_CMAKE = ROOT / "templates" / "library" / "web" / "CMakeLists.txt"

WINDOWS_GAME_CSPROJ = ROOT / "templates" / "library" / "windows" / "Game.csproj"
WINDOWS_CMAKE = ROOT / "templates" / "library" / "windows" / "CMakeLists.txt"
WINDOWS_MAIN_CPP = ROOT / "shells" / "windows_dx12" / "library" / "main.cpp"
WINDOWS_WINDOW_CPP = ROOT / "shells" / "windows_dx12" / "library" / "window.cpp"

PROJECT_GAME_CS = ROOT / "tests" / "library" / "platform" / "project" / "Game.cs"
PROJECT_H = ROOT / "tests" / "library" / "platform" / "project" / "project.h"
PROJECT_CPP = ROOT / "tests" / "library" / "platform" / "project" / "project.cpp"

PLATFORMS = ("windows", "web", "android", "ios")


# ---------------------------------------------------------------------------
# Static parsing & layout helpers (pure Python 3.11+ stdlib)
# ---------------------------------------------------------------------------


def _load_generator():
    spec = importlib.util.spec_from_file_location("nova_abi_layout_generate", GENERATE_PY)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _strip_comments(text: str) -> str:
    """Strip C/C++/C# // and /* ... */ comments while preserving string literals and newlines."""
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
        if ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
            out.append(" ")
            continue
        if ch in ('"', "'"):
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = text[i]
                out.append(c)
                if c == "\\" and i + 1 < n:
                    out.append(text[i + 1])
                    i += 2
                    continue
                i += 1
                if c == quote:
                    break
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _preprocess_development_flag(source: str, dev_enabled: bool) -> str:
    """Evaluate NOVA_LIBRARY_DEVELOPMENT preprocessor branches (#if/#ifdef/#ifndef/#else/#endif).

    Other unrelated preprocessor directives are left active so the returned text
    accurately represents the C/C++ declarations visible in Shipping (dev_enabled=False)
    vs Development (dev_enabled=True) builds.
    """
    lines = source.splitlines()
    # Stack entries: (is_dev_branch, branch_active)
    stack: list[tuple[bool, bool]] = []
    output: list[str] = []

    def all_active() -> bool:
        return all(active for _, active in stack)

    for line in lines:
        stripped = line.strip()
        if stripped.startswith("#"):
            directive = re.sub(r"\s+", " ", stripped)
            if directive.startswith(("#if ", "#ifdef ", "#ifndef ")):
                if "NOVA_LIBRARY_DEVELOPMENT" in directive:
                    if directive.startswith("#ifndef "):
                        cond = not dev_enabled
                    elif directive.startswith("#ifdef "):
                        cond = dev_enabled
                    else:
                        expr = directive[len("#if "):].strip()
                        if expr in (
                            "NOVA_LIBRARY_DEVELOPMENT",
                            "defined(NOVA_LIBRARY_DEVELOPMENT) && NOVA_LIBRARY_DEVELOPMENT != 0",
                            "NOVA_LIBRARY_DEVELOPMENT != 0",
                        ):
                            cond = dev_enabled
                        elif expr in (
                            "!NOVA_LIBRARY_DEVELOPMENT",
                            "NOVA_LIBRARY_DEVELOPMENT == 0",
                            "!defined(NOVA_LIBRARY_DEVELOPMENT) || NOVA_LIBRARY_DEVELOPMENT == 0",
                        ):
                            cond = not dev_enabled
                        else:
                            raise ValueError(f"Unsupported NOVA_LIBRARY_DEVELOPMENT condition: {directive!r}")
                    stack.append((True, cond))
                else:
                    stack.append((False, True))
                continue
            if directive.startswith("#else"):
                if stack:
                    is_dev, active = stack.pop()
                    stack.append((is_dev, (not active) if is_dev else True))
                continue
            if directive.startswith("#elif "):
                if stack:
                    is_dev, _ = stack.pop()
                    if "NOVA_LIBRARY_DEVELOPMENT" in directive:
                        cond = dev_enabled if "!= 0" in directive or directive.endswith("NOVA_LIBRARY_DEVELOPMENT") else not dev_enabled
                        stack.append((True, cond))
                    else:
                        stack.append((is_dev, True))
                continue
            if directive.startswith("#endif"):
                if stack:
                    stack.pop()
                continue
        if all_active():
            output.append(line)
    return "\n".join(output)


def _parse_cpp_enum(path: Path, enum_name: str) -> dict[str, int]:
    """Parse `enum class <enum_name> : uint32_t { ... };` from a C++ header."""
    cleaned = _strip_comments(path.read_text(encoding="utf-8"))
    match = re.search(
        rf"\benum\s+class\s+{re.escape(enum_name)}\s*(?::\s*([A-Za-z0-9_:]+)\s*)?\{{([^}}]*)\}}\s*;",
        cleaned,
        re.S,
    )
    if not match:
        raise AssertionError(f"enum class {enum_name} not found in {path}")
    entries: dict[str, int] = {}
    next_val = 0
    for token in match.group(2).split(","):
        item = token.strip()
        if not item:
            continue
        if "=" in item:
            name, raw_val = [part.strip() for part in item.split("=", 1)]
            val = int(re.sub(r"[uUlL]+$", "", raw_val), 0)
        else:
            name = item
            val = next_val
        entries[name] = val
        next_val = val + 1
    return entries


def _parse_cs_consts(source: str) -> dict[str, str | int]:
    """Extract `const <type> Name = <literal>;` constants from C# source."""
    cleaned = _strip_comments(source)
    result: dict[str, str | int] = {}
    for m in re.finditer(
        r"\bconst\s+(int|uint|string)\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*([^;]+);",
        cleaned,
    ):
        kind, name, raw_val = m.group(1), m.group(2), m.group(3).strip()
        if kind == "string" and raw_val.startswith('"') and raw_val.endswith('"'):
            result[name] = raw_val[1:-1]
        elif kind in ("int", "uint"):
            lit = re.sub(r"[uUlL]+$", "", raw_val)
            try:
                result[name] = int(lit, 0)
            except ValueError:
                pass
    return result


def _parse_cpp_int_constants(source: str) -> dict[str, int]:
    """Extract `#define NAME <int>` and `constexpr int NAME = <int>;` constants."""
    cleaned = _strip_comments(source)
    result: dict[str, int] = {}
    for m in re.finditer(r"^\s*#define\s+([A-Z0-9_]+)\s+(0x[0-9a-fA-F]+|\d+)[uUlL]*\s*$", cleaned, re.M):
        result[m.group(1)] = int(m.group(2), 0)
    for m in re.finditer(
        r"\bconstexpr\s+(?:int|uint32_t)\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(0x[0-9a-fA-F]+|\d+)[uUlL]*\s*;",
        cleaned,
    ):
        result[m.group(1)] = int(m.group(2), 0)
    return result


def _normalize_cs_param_type(param: str) -> str:
    """Normalize a C# P/Invoke parameter declaration to a canonical ABI type tag."""
    cleaned = re.sub(r"\[[^\]]*\]", "", param).strip()
    cleaned = re.sub(r"\s+", " ", cleaned)
    parts = cleaned.split(" ")
    # Drop parameter name (last token).
    type_str = " ".join(parts[:-1]).strip() if len(parts) >= 2 else cleaned
    has_lputf8 = "LPUTF8Str" in param
    if type_str == "string" and has_lputf8:
        return "utf8_cstr"
    mapping = {
        "void": "void",
        "int": "i32",
        "uint": "u32",
        "ulong": "u64",
        "double": "f64",
        "float": "f32",
        "nint": "ptr",
        "IntPtr": "ptr",
        "uint*": "u32*",
        "NovaLangScope*": "NovaLangScope*",
        "NovaLangHaloToken*": "NovaLangHaloToken*",
        "NovaLangHaloResult*": "NovaLangHaloResult*",
    }
    return mapping.get(type_str, type_str)


def _normalize_c_param_type(param: str) -> str:
    """Normalize a C/C++ extern "C" parameter declaration to the same canonical ABI type tag."""
    cleaned = re.sub(r"\s+", " ", param).strip()
    if not cleaned or cleaned == "void":
        return "void"
    # Strip trailing identifier name if present (e.g., `const char* contentRoot` -> `const char*`).
    cleaned = re.sub(r"\s+([A-Za-z_][A-Za-z0-9_]*)$", "", cleaned)
    cleaned = re.sub(r"\s*\*\s*", "*", cleaned).strip()
    if cleaned in ("const char*", "char*"):
        return "utf8_cstr"
    if cleaned in ("void*", "const void*", "ANativeWindow*", "CAMetalLayer*"):
        return "ptr"
    if cleaned in ("int", "int32_t"):
        return "i32"
    if cleaned in ("uint32_t", "unsigned", "unsigned int"):
        return "u32"
    if cleaned == "uint64_t":
        return "u64"
    if cleaned == "double":
        return "f64"
    if cleaned == "float":
        return "f32"
    if cleaned in ("uint32_t*", "const uint32_t*"):
        return "u32*"
    # Normalize `const NovaLangX*` -> `NovaLangX*` (C# pointers do not carry const).
    if cleaned.startswith("const "):
        cleaned = cleaned[len("const "):]
    return cleaned


def _extract_balanced_parens(text: str, open_pos: int) -> tuple[str, int]:
    """Extract substring inside balanced (...) starting at open_pos."""
    depth = 0
    for i in range(open_pos, len(text)):
        if text[i] == "(":
            depth += 1
        elif text[i] == ")":
            depth -= 1
            if depth == 0:
                return text[open_pos + 1 : i], i + 1
    raise AssertionError(f"unbalanced '(' at offset {open_pos}")


def _split_top_level_commas(text: str) -> list[str]:
    parts: list[str] = []
    cur: list[str] = []
    depth = 0
    for ch in text:
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth -= 1
        elif ch == "," and depth == 0:
            item = "".join(cur).strip()
            if item:
                parts.append(item)
            cur = []
            continue
        cur.append(ch)
    tail = "".join(cur).strip()
    if tail:
        parts.append(tail)
    return parts


def _parse_dllimports(source: str) -> dict[str, dict[str, object]]:
    """Parse all [DllImport(...)] extern declarations from a C# source file."""
    consts = _parse_cs_consts(source)
    cleaned = _strip_comments(source)
    header_re = re.compile(
        r"\[DllImport\((?P<attr>[^\)]+)\)\]\s*"
        r"(?:public|private|internal|protected)\s+static\s+extern\s+(?:unsafe\s+)?"
        r"(?P<ret>[A-Za-z0-9_<>]+\*?)\s+(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*\(",
        re.S,
    )
    found: dict[str, dict[str, object]] = {}
    for m in header_re.finditer(cleaned):
        attr = m.group("attr")
        lib_match = re.match(r'\s*(?:"([^"]+)"|([A-Za-z_][A-Za-z0-9_]*))', attr)
        if not lib_match:
            raise AssertionError(f"cannot parse DllImport library from: {attr!r}")
        if lib_match.group(1) is not None:
            lib = lib_match.group(1)
        else:
            const_name = lib_match.group(2)
            lib = str(consts.get(const_name, const_name))
        cc_match = re.search(r"CallingConvention\s*=\s*CallingConvention\.([A-Za-z0-9_]+)", attr)
        call_conv = cc_match.group(1) if cc_match else None
        ep_match = re.search(r'EntryPoint\s*=\s*"([^"]+)"', attr)
        name = m.group("name")
        entry_point = ep_match.group(1) if ep_match else name
        params_text, after_paren = _extract_balanced_parens(cleaned, m.end() - 1)
        if not cleaned[after_paren:].lstrip().startswith(";"):
            continue
        raw_params = _split_top_level_commas(params_text)
        params = tuple(_normalize_cs_param_type(p) for p in raw_params)
        ret = _normalize_cs_param_type(m.group("ret") + " _")
        found[name] = {
            "library": lib,
            "entry_point": entry_point,
            "calling_convention": call_conv,
            "return_type": ret,
            "params": params,
        }
    return found


def _parse_extern_c_functions(source: str) -> dict[str, dict[str, object]]:
    """Parse extern "C" function declarations/definitions from a C/C++/ObjC++ file."""
    cleaned = _strip_comments(source)
    # Collect both single `extern "C" <sig>` and `extern "C" { ... }` blocks.
    regions: list[str] = []
    for m in re.finditer(r'extern\s+"C"\s*\{', cleaned):
        depth = 0
        start = m.end()
        pos = m.end() - 1
        while pos < len(cleaned):
            if cleaned[pos] == "{":
                depth += 1
            elif cleaned[pos] == "}":
                depth -= 1
                if depth == 0:
                    regions.append(cleaned[start:pos])
                    break
            pos += 1
    for m in re.finditer(r'extern\s+"C"\s+(?!\{)([^;\{]+[\;\{])', cleaned, re.S):
        regions.append(m.group(1))

    # Match C/C++ function headers inside extern "C" regions (ignoring typedefs and struct definitions).
    fn_re = re.compile(
        r"(?:^|\n)\s*"
        r"(?:(?:NOVA_OUTFIT_ENTRY|__attribute__\s*\(\([^)]*\)\))\s+)*"
        r"(?P<ret>(?:const\s+)?[A-Za-z_][A-Za-z0-9_]*\s*\*?)\s+"
        r"(?:NOVA_LANG_CALL\s+)?"
        r"(?P<name>Nova[A-Za-z0-9_]+)\s*"
        r"\((?P<params>[^\)]*)\)\s*"
        r"(?:(?:NOVA_IOS_NOEXCEPT|noexcept)\s*)?(?:;|\{)",
        re.M | re.S,
    )
    found: dict[str, dict[str, object]] = {}
    for region in regions:
        for m in fn_re.finditer(region):
            ret_raw = re.sub(r"\s+", " ", m.group("ret")).strip()
            name = m.group("name")
            raw_params = [p.strip() for p in m.group("params").split(",") if p.strip()]
            if raw_params == ["void"]:
                raw_params = []
            params = tuple(_normalize_c_param_type(p) for p in raw_params)
            ret = _normalize_c_param_type(ret_raw)
            has_lang_call = "NOVA_LANG_CALL" in m.group(0)
            found[name] = {
                "return_type": ret,
                "params": params,
                "has_nova_lang_call": has_lang_call,
            }
    return found


def _compute_record_layout(abi: dict, kind: str, ptr_size: int) -> dict[str, object]:
    """Compute exact C99/C# LayoutKind.Sequential offsets, size, alignment, and padding."""
    prim_sizes = {
        "u8": (1, 1),
        "u32": (4, 4),
        "u64": (8, 8),
        "f32": (4, 4),
    }

    def field_size_align(spec: str) -> tuple[int, int]:
        if spec.endswith("*"):
            return (ptr_size, ptr_size)
        if spec in prim_sizes:
            return prim_sizes[spec]
        nested = _compute_record_layout(abi, spec, ptr_size)
        return (int(nested["size"]), int(nested["align"]))

    offset = 0
    max_align = 1
    internal_padding = 0
    members: list[tuple[str, int, int]] = []

    for fname, spec in abi["records"][kind].items():
        sz, al = field_size_align(spec)
        aligned = (offset + al - 1) // al * al
        internal_padding += aligned - offset
        members.append((fname, aligned, sz))
        offset = aligned + sz
        max_align = max(max_align, al)

    for fn_name in abi["functions"].get(kind, {}):
        sz, al = (ptr_size, ptr_size)
        aligned = (offset + al - 1) // al * al
        internal_padding += aligned - offset
        members.append((fn_name, aligned, sz))
        offset = aligned + sz
        max_align = max(max_align, al)

    total_size = (offset + max_align - 1) // max_align * max_align
    tail_padding = total_size - offset
    return {
        "size": total_size,
        "align": max_align,
        "members": members,
        "internal_padding": internal_padding,
        "tail_padding": tail_padding,
    }


def _parse_c_struct_fields(c_header: str, struct_name: str) -> list[tuple[str, str]]:
    match = re.search(rf"typedef\s+struct\s+{re.escape(struct_name)}\s*\{{([^}}]*)\}}\s*{re.escape(struct_name)}\s*;", c_header, re.S)
    if not match:
        raise AssertionError(f"C struct {struct_name} not found")
    fields: list[tuple[str, str]] = []
    for line in match.group(1).splitlines():
        line = line.strip()
        if not line:
            continue
        m = re.match(r"^(.+?)\s+([A-Za-z_][A-Za-z0-9_]*)\s*;$", line)
        if not m:
            raise AssertionError(f"cannot parse C struct field: {line!r}")
        fields.append((m.group(2), m.group(1).strip()))
    return fields


def _parse_cs_struct_fields(cs_source: str, struct_name: str) -> tuple[bool, list[tuple[str, str]]]:
    match = re.search(
        rf"(?P<attr>\[StructLayout\(LayoutKind\.Sequential\)\]\s*)?"
        rf"public\s+unsafe\s+struct\s+{re.escape(struct_name)}\s*\{{(?P<body>[^}}]*)\}}",
        cs_source,
        re.S,
    )
    if not match:
        raise AssertionError(f"C# struct {struct_name} not found")
    has_seq = match.group("attr") is not None
    fields: list[tuple[str, str]] = []
    for line in match.group("body").splitlines():
        line = line.strip()
        if not line:
            continue
        m = re.match(r"^public\s+(.+?)\s+([A-Za-z_][A-Za-z0-9_]*)\s*;$", line)
        if not m:
            raise AssertionError(f"cannot parse C# struct field: {line!r}")
        fields.append((m.group(2), m.group(1).strip()))
    return has_seq, fields


def _parse_csproj(path: Path) -> ET.Element:
    return ET.fromstring(path.read_text(encoding="utf-8"))


def _csproj_properties(root: ET.Element, *, unconditional_only: bool = False) -> dict[str, str]:
    props: dict[str, str] = {}
    for pg in root.findall("PropertyGroup"):
        if unconditional_only and pg.attrib.get("Condition"):
            continue
        for child in pg:
            if not (unconditional_only and child.attrib.get("Condition")):
                props[child.tag] = (child.text or "").strip()
    return props


def _csproj_items(root: ET.Element, tag: str) -> list[dict[str, str]]:
    items: list[dict[str, str]] = []
    for ig in root.findall("ItemGroup"):
        for elem in ig.findall(tag):
            entry = dict(elem.attrib)
            for child in elem:
                entry[child.tag] = (child.text or "").strip()
            items.append(entry)
    return items


# ---------------------------------------------------------------------------
# Test Suites
# ---------------------------------------------------------------------------


class TestStructLayoutsAndGeneratedAbiParity(unittest.TestCase):
    """Audit C99 and C# struct layouts, alignment, padding, and calling conventions across 32-bit and 64-bit targets."""

    @classmethod
    def setUpClass(cls):
        cls.gen = _load_generator()
        cls.abi = json.loads(ABI_JSON.read_text(encoding="utf-8"))
        # Build canonical synthetic manifest to generate real C99 & C# views from abi.json.
        abi_digest = hashlib.sha256(ABI_JSON.read_bytes()).hexdigest()
        cls.manifest = dict(
            cls.abi,
            schema=1,
            platform="windows",
            buildId="0123456789abcdef" * 4,
            abiDigest=abi_digest,
            haloVersion=1,
            haloSignature="0123456789abcdef",
            haloDigest="fedcba9876543210" * 4,
            typeGuid="a001002003004005",
        )
        cls.c_header = cls.gen.c_header(cls.abi, cls.manifest)
        cls.cs_source = cls.gen.cs_source(cls.abi, cls.manifest)

    def test_all_abi_records_have_sequential_layout_and_exact_field_order_parity(self):
        self.assertEqual(self.abi["callConvention"], "cdecl")
        for kind in self.abi["records"]:
            with self.subTest(record=kind):
                struct_name = f"NovaLang{kind}"
                c_fields = _parse_c_struct_fields(self.c_header, struct_name)
                has_seq, cs_fields = _parse_cs_struct_fields(self.cs_source, struct_name)
                self.assertTrue(has_seq, f"{struct_name} missing [StructLayout(LayoutKind.Sequential)]")

                expected_names = list(self.abi["records"][kind].keys()) + list(
                    self.abi["functions"].get(kind, {}).keys()
                )
                self.assertEqual([n for n, _ in c_fields], expected_names)
                self.assertEqual([n for n, _ in cs_fields], expected_names)

                # Every function pointer in C# structs must use unmanaged[Cdecl].
                fn_names = set(self.abi["functions"].get(kind, {}).keys())
                for fname, ftype in cs_fields:
                    if fname in fn_names:
                        self.assertTrue(
                            ftype.startswith("delegate* unmanaged[Cdecl]<"),
                            f"{struct_name}.{fname} must use unmanaged[Cdecl], got {ftype!r}",
                        )

    def test_exact_struct_sizes_and_zero_padding_for_64bit_and_32bit_targets(self):
        # 64-bit targets: Windows x64, Android arm64-v8a, iOS arm64 (ptr_size=8)
        expected_64 = {
            "Scope": (24, 8),
            "Request": (24, 8),
            "Batch": (48, 8),
            "Text": (48, 8),
            "Result": (12, 4),
            "TextResult": (12, 4),
            "HaloToken": (16, 8),
            "HaloDefinition": (24, 8),
            "HaloResult": (16, 8),
            "Api": (96, 8),
            "Game": (56, 8),
        }
        # 32-bit target: Web wasm32 (ptr_size=4)
        expected_32 = {
            "Scope": (24, 8),
            "Request": (24, 8),
            "Batch": (40, 4),
            "Text": (40, 4),
            "Result": (12, 4),
            "TextResult": (12, 4),
            "HaloToken": (16, 8),
            "HaloDefinition": (24, 8),
            "HaloResult": (16, 8),
            "Api": (52, 4),
            "Game": (32, 4),
        }
        self.assertEqual(set(self.abi["records"].keys()), set(expected_64.keys()))
        for ptr_size, expected_map in ((8, expected_64), (4, expected_32)):
            for kind, (exp_size, exp_align) in expected_map.items():
                with self.subTest(ptr_size=ptr_size, record=kind):
                    layout = _compute_record_layout(self.abi, kind, ptr_size)
                    self.assertEqual(layout["size"], exp_size)
                    self.assertEqual(layout["align"], exp_align)
                    self.assertEqual(layout["internal_padding"], 0, f"unexpected internal padding in {kind}")
                    self.assertEqual(layout["tail_padding"], 0, f"unexpected tail padding in {kind}")

    def test_ios_dev_snapshot_struct_layout_and_field_alignment(self):
        dev_header = _preprocess_development_flag(IOS_HOST_HPP.read_text(encoding="utf-8"), dev_enabled=True)
        fields = _parse_c_struct_fields(dev_header, "NovaIosDevSnapshot")
        expected = [
            ("runtime", "uint32_t"),
            ("generation", "uint32_t"),
            ("frame", "uint64_t"),
            ("device", "uint64_t"),
            ("targetGeneration", "uint64_t"),
            ("width", "uint32_t"),
            ("height", "uint32_t"),
            ("outfit", "uint32_t"),
            ("desired", "uint32_t"),
            ("active", "uint32_t"),
            ("lost", "uint32_t"),
            ("interrupted", "uint32_t"),
        ]
        self.assertEqual(fields, expected)
        # Verify zero internal padding for 64-bit arm64 ABI (8-byte aligned uint64_t at offsets 8, 16, 24).
        size_map = {"uint32_t": (4, 4), "uint64_t": (8, 8)}
        offset = 0
        for name, ctype in fields:
            sz, al = size_map[ctype]
            self.assertEqual(offset % al, 0, f"NovaIosDevSnapshot.{name} misaligned at offset {offset}")
            offset += sz
        self.assertEqual(offset, 60)  # 64 bytes total with 4-byte tail alignment on arm64

    def test_c99_calling_convention_macro_and_bind_table_verification(self):
        self.assertIn("#ifdef _WIN32\n#define NOVA_LANG_CALL __cdecl\n#else\n#define NOVA_LANG_CALL\n#endif", self.c_header)
        self.assertIn("delegate* unmanaged[Cdecl]<uint*, uint, NovaLangApi**, uint*, uint>", self.cs_source)
        # All C typedefs for Api/Game function pointers must carry NOVA_LANG_CALL.
        for table in ("Api", "Game"):
            for fn_name in self.abi["functions"][table]:
                fn_type = "NovaLang" + fn_name[0].upper() + fn_name[1:] + "Fn"
                self.assertIn(f"(NOVA_LANG_CALL *{fn_type})(", self.c_header)
        # Native.Bind must validate every single Api function pointer against null.
        for fn_name in self.abi["functions"]["Api"]:
            self.assertIn(f"table->{fn_name} == null", self.cs_source)

    def test_nova_language_cs_wrapper_matches_abi_structs_and_statuses(self):
        cs_text = _strip_comments(NOVA_LANGUAGE_CS.read_text(encoding="utf-8"))
        # Every NovaLangStatus.<Name> referenced in Nova.Language.cs must exist in abi.json.
        status_refs = set(re.findall(r"\bNovaLangStatus\.([A-Za-z0-9_]+)\b", cs_text))
        self.assertTrue(status_refs)
        self.assertTrue(status_refs <= set(self.abi["statusCodes"].keys()))

        # Every api-><fn>(...) called in Nova.Language.cs must exist in abi.json functions.Api
        # with exact parameter count parity.
        api_fns = self.abi["functions"]["Api"]
        called_fns = set()
        for m in re.finditer(r"\bapi->([A-Za-z_][A-Za-z0-9_]*)\s*\(", cs_text):
            fn_name = m.group(1)
            called_fns.add(fn_name)
            self.assertIn(fn_name, api_fns, f"Nova.Language.cs calls unknown Api function {fn_name}")
            args_text, _ = _extract_balanced_parens(cs_text, m.end() - 1)
            arg_count = len(_split_top_level_commas(args_text))
            expected_params = len(api_fns[fn_name]) - 1
            self.assertEqual(arg_count, expected_params, f"api->{fn_name} arg count mismatch")
        self.assertEqual(called_fns, set(api_fns.keys()), "Nova.Language.cs must exercise all Api table entries")

        # sizeof(NovaLangBatch) and sizeof(NovaLangText) must be used when populating versioned headers.
        self.assertIn("sizeof(NovaLangBatch)", cs_text)
        self.assertIn("sizeof(NovaLangText)", cs_text)

    def test_public_cpp_headers_match_language_and_coreclr_abi_bridge(self):
        runtime_text = _strip_comments(RUNTIME_HPP.read_text(encoding="utf-8"))
        frame_text = _strip_comments(FRAME_HPP.read_text(encoding="utf-8"))
        lang_host_text = _strip_comments(LANGUAGE_HOST_HPP.read_text(encoding="utf-8"))
        coreclr_text = _strip_comments(CORECLR_HPP.read_text(encoding="utf-8"))

        # RuntimeVersion must match abi.json runtimeVersion.
        runtime_consts = _parse_cpp_int_constants(runtime_text)
        self.assertEqual(runtime_consts["kRuntimeVersion"], self.abi["runtimeVersion"])

        # RuntimeToken (id, generation) matches NovaLangScope/NovaLangRequest leading fields.
        self.assertRegex(runtime_text, r"struct\s+RuntimeToken\s*\{[^}]*uint32_t\s+id\s*=\s*0;[^}]*uint32_t\s+generation\s*=\s*0;")
        self.assertEqual(list(self.abi["records"]["Scope"].items())[:2], [("id", "u32"), ("generation", "u32")])
        self.assertEqual(list(self.abi["records"]["Request"].items())[:2], [("id", "u32"), ("generation", "u32")])

        # RequestToken (runtime, serial) mirrors NovaLangRequest (id, generation, serial, ...).
        self.assertRegex(frame_text, r"struct\s+RequestToken\s*\{[^}]*RuntimeToken\s+runtime\{\};[^}]*uint64_t\s+serial\s*=\s*0;")

        # language_host.hpp must include <nova/language.h> and expose Attach/EnterFrame/LeaveFrame/Quiesce/Detach.
        self.assertIn("#include <nova/language.h>", lang_host_text)
        for fn in ("Attach", "EnterFrame", "LeaveFrame", "Quiesce", "Detach", "FromRuntime", "ToRuntime"):
            self.assertRegex(lang_host_text, rf"\b{fn}\s*\(")

        # coreclr.hpp must include <nova/language_host.hpp>, carry buildId in Config, and return Result from Load.
        self.assertIn("#include <nova/language_host.hpp>", coreclr_text)
        self.assertIn("const char* buildId = nullptr;", coreclr_text)
        self.assertRegex(coreclr_text, r"Result\s+Load\s*\(\s*const\s+Config&\s+config\s*,\s*NovaLangGame&\s+out\s*\)\s*noexcept")


class TestPInvokeAndCallingConventionParity(unittest.TestCase):
    """Audit [DllImport], calling conventions, entry points, and signatures across Windows, Web, Android, and iOS."""

    def test_android_pinvokes_match_host_cpp_and_native_activity(self):
        cs_text = ANDROID_CS.read_text(encoding="utf-8")
        host_text = ANDROID_HOST_CPP.read_text(encoding="utf-8")
        native_text = ANDROID_NATIVE_CPP.read_text(encoding="utf-8")

        imports = _parse_dllimports(cs_text)
        host_exports = _parse_extern_c_functions(host_text)
        native_decls = _parse_extern_c_functions(native_text)

        expected_host_fns = (
            "NovaAndroidStart",
            "NovaAndroidState",
            "NovaAndroidInput",
            "NovaAndroidTick",
            "NovaAndroidStop",
        )
        for fn in expected_host_fns:
            with self.subTest(function=fn):
                self.assertIn(fn, imports, f"MainActivity.cs missing [DllImport] for {fn}")
                self.assertIn(fn, host_exports, f"shells/android/library/host.cpp missing extern \"C\" {fn}")
                self.assertIn(fn, native_decls, f"native_activity.cpp missing extern \"C\" {fn}")

                imp = imports[fn]
                exp = host_exports[fn]
                nat = native_decls[fn]
                self.assertEqual(imp["library"], "nova_android_host")
                self.assertEqual(imp["calling_convention"], "Cdecl")
                self.assertEqual(imp["return_type"], exp["return_type"])
                self.assertEqual(imp["params"], exp["params"])
                self.assertEqual(nat["return_type"], exp["return_type"])
                self.assertEqual(nat["params"], exp["params"])

        # NDK ANativeWindow P/Invokes must also use CallingConvention.Cdecl on "android".
        for ndk_fn, exp_ret, exp_params in (
            ("ANativeWindow_fromSurface", "ptr", ("ptr", "ptr")),
            ("ANativeWindow_release", "void", ("ptr",)),
        ):
            self.assertIn(ndk_fn, imports)
            self.assertEqual(imports[ndk_fn]["library"], "android")
            self.assertEqual(imports[ndk_fn]["calling_convention"], "Cdecl")
            self.assertEqual(imports[ndk_fn]["return_type"], exp_ret)
            self.assertEqual(imports[ndk_fn]["params"], exp_params)

        # Managed entry pointer must use unmanaged[Cdecl] matching NovaLangEntryFn.
        self.assertIn("delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;", cs_text)

    def test_ios_pinvokes_match_host_hpp_and_host_mm(self):
        cs_text = IOS_CS.read_text(encoding="utf-8")
        hpp_ship = _preprocess_development_flag(IOS_HOST_HPP.read_text(encoding="utf-8"), dev_enabled=False)
        mm_ship = _preprocess_development_flag(IOS_HOST_MM.read_text(encoding="utf-8"), dev_enabled=False)

        imports = _parse_dllimports(cs_text)
        hpp_decls = _parse_extern_c_functions(hpp_ship)
        mm_defs = _parse_extern_c_functions(mm_ship)

        expected_ios_fns = (
            "NovaIosBackendName",
            "NovaIosStart",
            "NovaIosState",
            "NovaIosInput",
            "NovaIosTick",
            "NovaIosStop",
        )
        self.assertEqual(set(imports.keys()), set(expected_ios_fns))
        self.assertEqual(set(hpp_decls.keys()), set(expected_ios_fns))

        for fn in expected_ios_fns:
            with self.subTest(function=fn):
                imp = imports[fn]
                decl = hpp_decls[fn]
                self.assertIn(fn, mm_defs, f"shells/ios/library/host.mm missing definition for {fn}")
                defn = mm_defs[fn]
                # App Store static-only: all iOS host P/Invokes must bind "__Internal" with Cdecl.
                self.assertEqual(imp["library"], "__Internal")
                self.assertEqual(imp["calling_convention"], "Cdecl")
                self.assertEqual(imp["params"], decl["params"])
                self.assertEqual(decl["params"], defn["params"])
                if fn == "NovaIosBackendName":
                    self.assertEqual(imp["return_type"], "ptr")
                    self.assertEqual(decl["return_type"], "utf8_cstr")
                    self.assertEqual(defn["return_type"], "utf8_cstr")
                else:
                    self.assertEqual(imp["return_type"], decl["return_type"])
                    self.assertEqual(decl["return_type"], defn["return_type"])

        # AppDelegate.cs must wire Game.Enter with unmanaged[Cdecl] and static DllImportResolver.
        self.assertIn("delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;", cs_text)
        self.assertIn("NativeLibrary.SetDllImportResolver(typeof(Game).Assembly", cs_text)
        self.assertIn("NativeLibrary.GetMainProgramHandle()", cs_text)

    def test_web_pinvokes_match_host_cpp_opacity_cpp_and_js_bridge(self):
        cs_text = WEB_CS.read_text(encoding="utf-8")
        host_text = WEB_HOST_CPP.read_text(encoding="utf-8")
        opacity_text = WEB_OPACITY_CPP.read_text(encoding="utf-8")
        bootstrap_text = WEB_BOOTSTRAP_JS.read_text(encoding="utf-8")
        native_js_text = WEB_NATIVE_JS.read_text(encoding="utf-8")

        imports = _parse_dllimports(cs_text)
        host_exports = _parse_extern_c_functions(host_text)
        opacity_exports = _parse_extern_c_functions(opacity_text)
        combined_exports = {**host_exports, **opacity_exports}

        expected_web_fns = (
            "NovaWebStart",
            "NovaWebState",
            "NovaWebInput",
            "NovaWebTick",
            "NovaWebStop",
            "NovaWebOpacity",
        )
        self.assertEqual(set(imports.keys()), set(expected_web_fns))
        for fn in expected_web_fns:
            with self.subTest(function=fn):
                self.assertIn(fn, combined_exports)
                imp = imports[fn]
                exp = combined_exports[fn]
                self.assertEqual(imp["library"], "nova_web_bridge")
                self.assertEqual(imp["calling_convention"], "Cdecl")
                self.assertEqual(imp["return_type"], exp["return_type"])
                self.assertEqual(imp["params"], exp["params"])

        self.assertTrue(opacity_exports["NovaWebOpacity"]["has_nova_lang_call"])
        self.assertIn("IntPtr.Size == 4 && OperatingSystem.IsBrowser()", cs_text)
        self.assertIn("static_assert(sizeof(void*) == 4);", host_text)
        self.assertIn("delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;", cs_text)

        # JSExport methods in Browser.cs must match bootstrap.js and native.js surface.
        jsexports = set(re.findall(r"\[JSExport\]\s*public\s+static\s+(?:unsafe\s+)?int\s+([A-Za-z0-9_]+)\s*\(", cs_text))
        self.assertEqual(jsexports, {"Start", "State", "Input", "Tick", "Stop"})
        for name in ("Start", "State", "Input", "Tick", "Stop"):
            self.assertIn(f"{name}: api.{name}", bootstrap_text)
            self.assertIn(f"_NovaWeb{name}", native_js_text)

    def test_windows_coreclr_and_game_cs_abi_parity(self):
        game_cs = PROJECT_GAME_CS.read_text(encoding="utf-8")
        project_h = PROJECT_H.read_text(encoding="utf-8")
        project_cpp = PROJECT_CPP.read_text(encoding="utf-8")
        launcher_cpp = CORECLR_LAUNCHER_CPP.read_text(encoding="utf-8")
        coreclr_cpp = CORECLR_CPP.read_text(encoding="utf-8")

        # Game.cs P/Invokes must match project.h & project.cpp extern "C" signatures.
        imports = _parse_dllimports(game_cs)
        h_decls = _parse_extern_c_functions(project_h)
        cpp_defs = _parse_extern_c_functions(project_cpp)
        self.assertEqual(set(imports.keys()), {"NovaGameInput", "NovaGameDraw"})
        for fn in ("NovaGameInput", "NovaGameDraw"):
            with self.subTest(function=fn):
                self.assertIn(fn, h_decls)
                self.assertIn(fn, cpp_defs)
                imp, decl, defn = imports[fn], h_decls[fn], cpp_defs[fn]
                self.assertEqual(imp["library"], "nova_web_bridge")
                self.assertEqual(imp["calling_convention"], "Cdecl")
                self.assertEqual(imp["return_type"], decl["return_type"])
                self.assertEqual(imp["params"], decl["params"])
                self.assertEqual(decl["return_type"], defn["return_type"])
                self.assertEqual(decl["params"], defn["params"])
                self.assertTrue(decl["has_nova_lang_call"])
                self.assertTrue(defn["has_nova_lang_call"])

        # Shared project protocol constants between Game.cs and project.h.
        cs_consts = _parse_cs_consts(game_cs)
        h_consts = _parse_cpp_int_constants(project_h)
        self.assertEqual(cs_consts["Version"], h_consts["NOVA_OUTFIT_VERSION"])
        self.assertEqual(cs_consts["CommandWords"], h_consts["NOVA_OUTFIT_COMMAND"])
        self.assertEqual(h_consts["NOVA_OUTFIT_EDGES"], 64)
        self.assertIn("private const int InputWords = 5 + 64;", game_cs)
        self.assertIn("#define NOVA_OUTFIT_INPUT (5u + NOVA_OUTFIT_EDGES)", project_h)

        # Every callback populated into NovaLangGame in Game.cs must carry UnmanagedCallersOnly(CallConvCdecl).
        unmanaged_cdecl = set(
            re.findall(
                r"\[UnmanagedCallersOnly\(CallConvs\s*=\s*new\[\]\s*\{\s*typeof\(CallConvCdecl\)\s*\}\)\]\s*"
                r"(?:public|private)\s+static\s+(?:uint|void)\s+([A-Za-z0-9_]+)\s*\(",
                game_cs,
            )
        )
        self.assertEqual(unmanaged_cdecl, {"Enter", "Start", "Frame", "Deliver", "Settle", "Stop"})

        # CoreCLR launcher must look up Desktop.Game, Game :: Enter and pass NOVA_LANG_BUILD_ID.
        self.assertIn('L"Desktop.Game, Game", L"Enter", NOVA_LANG_BUILD_ID', launcher_cpp)
        # CoreCLR binder must validate all NovaLangGame callbacks and table header fields.
        for member in ("version", "bytes", "api", "start", "frame", "stop", "deliver", "settle"):
            self.assertIn(f"candidate.{member}", coreclr_cpp)
        # Windows Game.cs must resolve nova_web_bridge against the main executable handle.
        self.assertIn("OperatingSystem.IsWindows()", game_cs)
        self.assertIn("NativeLibrary.GetMainProgramHandle()", game_cs)


class TestLifecycleFlagsInputAndStatusParity(unittest.TestCase):
    """Audit state/lifecycle bitmasks, InputKind values, and Status ordinals across all hosts and C++ headers."""

    def test_state_lifecycle_flags_match_across_web_android_and_ios(self):
        android_cs_consts = _parse_cs_consts(ANDROID_CS.read_text(encoding="utf-8"))
        android_host_consts = _parse_cpp_int_constants(ANDROID_HOST_CPP.read_text(encoding="utf-8"))
        android_native_consts = _parse_cpp_int_constants(ANDROID_NATIVE_CPP.read_text(encoding="utf-8"))
        ios_cs_consts = _parse_cs_consts(IOS_CS.read_text(encoding="utf-8"))
        ios_hpp_consts = _parse_cpp_int_constants(IOS_HOST_HPP.read_text(encoding="utf-8"))
        web_host_consts = _parse_cpp_int_constants(WEB_HOST_CPP.read_text(encoding="utf-8"))
        web_js = WEB_MAIN_JS.read_text(encoding="utf-8")

        shared_flags = (
            ("Focus", "FlagFocus", "kFocus", "NOVA_IOS_FLAG_FOCUS", "focus", 1),
            ("Visible", "FlagVisible", "kVisible", "NOVA_IOS_FLAG_VISIBLE", "visible", 2),
            ("Lost", "FlagLost", "kLost", "NOVA_IOS_FLAG_LOST", "lost", 4),
            ("Sized", "FlagSized", "kSized", "NOVA_IOS_FLAG_SIZED", "sized", 8),
            ("Cancel", "FlagCancel", "kCancel", "NOVA_IOS_FLAG_CANCEL", "cancel", 16),
        )
        for label, cs_key, cpp_key, ios_macro, js_key, expected in shared_flags:
            with self.subTest(flag=label):
                self.assertEqual(android_cs_consts[cs_key], expected)
                self.assertEqual(android_host_consts[cpp_key], expected)
                self.assertEqual(android_native_consts[cpp_key], expected)
                self.assertEqual(ios_cs_consts[cs_key], expected)
                self.assertEqual(ios_hpp_consts[ios_macro], expected)
                self.assertEqual(web_host_consts[cpp_key], expected)
                self.assertRegex(web_js, rf"\b{js_key}\s*=\s*{expected}\b")

        # iOS adds FlagInterrupted = 32 (non-overlapping power of two, bit 5).
        self.assertEqual(ios_cs_consts["FlagInterrupted"], 32)
        self.assertEqual(ios_hpp_consts["NOVA_IOS_FLAG_INTERRUPTED"], 32)
        self.assertIn("static_assert(kActive == 11);", IOS_HOST_HPP.read_text(encoding="utf-8"))
        self.assertIn("static_assert(kAllFlags == 63);", IOS_HOST_HPP.read_text(encoding="utf-8"))

    def test_input_kinds_match_frame_hpp_across_platforms(self):
        input_kind = _parse_cpp_enum(FRAME_HPP, "InputKind")
        self.assertEqual(input_kind, {"Press": 0, "Release": 1, "Capture": 2, "Uncapture": 3})

        ios_hpp_consts = _parse_cpp_int_constants(IOS_HOST_HPP.read_text(encoding="utf-8"))
        self.assertEqual(ios_hpp_consts["NOVA_IOS_INPUT_PRESS"], input_kind["Press"])
        self.assertEqual(ios_hpp_consts["NOVA_IOS_INPUT_RELEASE"], input_kind["Release"])
        self.assertEqual(ios_hpp_consts["NOVA_IOS_INPUT_CAPTURE"], input_kind["Capture"])
        self.assertEqual(ios_hpp_consts["NOVA_IOS_INPUT_UNCAPTURE"], input_kind["Uncapture"])

        android_cs_consts = _parse_cs_consts(ANDROID_CS.read_text(encoding="utf-8"))
        android_native_consts = _parse_cpp_int_constants(ANDROID_NATIVE_CPP.read_text(encoding="utf-8"))
        ios_cs_consts = _parse_cs_consts(IOS_CS.read_text(encoding="utf-8"))
        self.assertEqual(android_cs_consts["KindCapture"], input_kind["Capture"])
        self.assertEqual(android_cs_consts["KindUncapture"], input_kind["Uncapture"])
        self.assertEqual(android_native_consts["kCapture"], input_kind["Capture"])
        self.assertEqual(android_native_consts["kUncapture"], input_kind["Uncapture"])
        self.assertEqual(ios_cs_consts["KindCapture"], input_kind["Capture"])
        self.assertEqual(ios_cs_consts["KindUncapture"], input_kind["Uncapture"])

        web_js = WEB_MAIN_JS.read_text(encoding="utf-8")
        for js_name, enum_name in (
            ("press", "Press"),
            ("release", "Release"),
            ("capture", "Capture"),
            ("uncapture", "Uncapture"),
        ):
            self.assertRegex(web_js, rf"\b{js_name}\s*=\s*{input_kind[enum_name]}\b")

    def test_runtime_status_ordinals_match_managed_hosts_and_js_loop(self):
        status = _parse_cpp_enum(RUNTIME_HPP, "Status")
        self.assertEqual(status["Ok"], 0)
        self.assertEqual(status["Pending"], 1)
        self.assertEqual(status["Capacity"], 6)
        self.assertEqual(status["Cancelled"], 8)

        # iOS AppDelegate.cs status constants must match nova::Status exactly.
        ios_cs_consts = _parse_cs_consts(IOS_CS.read_text(encoding="utf-8"))
        self.assertEqual(ios_cs_consts["StatusOk"], status["Ok"])
        self.assertEqual(ios_cs_consts["StatusPending"], status["Pending"])
        self.assertEqual(ios_cs_consts["StatusCancelled"], status["Cancelled"])

        # Both Android hosts use named status values. Their Activity contract
        # suites drive the Pending path across 1025 separate frame callbacks.
        for path, parser, prefix in (
            (ANDROID_CS, _parse_cs_consts, ""),
            (ANDROID_NATIVE_CPP, _parse_cpp_int_constants, "k"),
        ):
            with self.subTest(host=path.name):
                source = _strip_comments(path.read_text(encoding="utf-8"))
                constants = parser(source)
                for name in ("Pending", "Capacity", "Cancelled"):
                    self.assertEqual(constants[prefix + name], status[name])
                self.assertRegex(
                    source,
                    r"\bint\s+(\w+)\s*=\s*NovaAndroidStop\s*\(\s*\)\s*;\s*"
                    rf"[\w.]+\s*=\s*\1\s*==\s*{prefix}Pending\s*;",
                )
                self.assertNotRegex(source, r"\bwhile\s*\(\s*NovaAndroidStop\s*\(")

        # Web main.js checks Pending (1), Capacity (6), and Cancelled (8).
        web_js = WEB_MAIN_JS.read_text(encoding="utf-8")
        self.assertIn(f"if (result === {status['Capacity']})", web_js)
        self.assertIn(f"else if (result === {status['Cancelled']} && gl.isContextLost())", web_js)
        self.assertIn(f"if (result === {status['Pending']})", web_js)

        # Also check that sdk/csharp/abi.json covers every nova::Status enumerator name.
        abi = json.loads(ABI_JSON.read_text(encoding="utf-8"))
        self.assertTrue(set(status.keys()).issubset(set(abi["statusCodes"].keys())))
        self.assertEqual(abi["statusCodes"]["Ok"], status["Ok"])


class TestShippingIsolationAndProjectContracts(unittest.TestCase):
    """Audit NOVA_LIBRARY_DEVELOPMENT shipping-API stripping and .csproj / CMake baseline contracts."""

    def test_ios_shipping_strips_dev_observation_api(self):
        hpp_raw = IOS_HOST_HPP.read_text(encoding="utf-8")
        mm_raw = IOS_HOST_MM.read_text(encoding="utf-8")

        hpp_ship = _preprocess_development_flag(hpp_raw, dev_enabled=False)
        hpp_dev = _preprocess_development_flag(hpp_raw, dev_enabled=True)
        mm_ship = _preprocess_development_flag(mm_raw, dev_enabled=False)
        mm_dev = _preprocess_development_flag(mm_raw, dev_enabled=True)

        for symbol in ("NovaIosDevSnapshot", "NovaIosQueryObservation"):
            self.assertNotIn(symbol, _strip_comments(hpp_ship), f"{symbol} leaked into iOS shipping header")
            self.assertIn(symbol, _strip_comments(hpp_dev), f"{symbol} missing from iOS dev header")
            self.assertNotIn(symbol, _strip_comments(mm_ship), f"{symbol} leaked into iOS shipping host.mm")
            self.assertIn(symbol, _strip_comments(mm_dev), f"{symbol} missing from iOS dev host.mm")

        # AppDelegate.cs must never import dev observation symbols or novaInspect.
        ios_cs = IOS_CS.read_text(encoding="utf-8")
        for forbidden in ("NovaIosQueryObservation", "NovaIosDevSnapshot", "novaInspect"):
            self.assertNotIn(forbidden, ios_cs)

    def test_web_shipping_strips_nova_inspect_and_observation_hooks(self):
        web_raw = WEB_HOST_CPP.read_text(encoding="utf-8")
        web_ship = _strip_comments(_preprocess_development_flag(web_raw, dev_enabled=False))
        web_dev = _strip_comments(_preprocess_development_flag(web_raw, dev_enabled=True))

        for symbol in ("NovaWebObserve", "NovaWebEndObservation", "novaInspect", "novaWebView"):
            self.assertNotIn(symbol, web_ship, f"{symbol} leaked into Web shipping host.cpp")
            self.assertIn(symbol, web_dev, f"{symbol} missing from Web dev host.cpp")

        web_cs = WEB_CS.read_text(encoding="utf-8")
        for forbidden in ("NovaWebObserve", "NovaWebEndObservation", "novaInspect"):
            self.assertNotIn(forbidden, web_cs)

    def test_windows_shipping_strips_wm_app_diagnostics_and_enforces_vm_isolation(self):
        win_raw = WINDOWS_WINDOW_CPP.read_text(encoding="utf-8")
        win_ship = _strip_comments(_preprocess_development_flag(win_raw, dev_enabled=False))
        win_dev = _strip_comments(_preprocess_development_flag(win_raw, dev_enabled=True))

        self.assertNotIn("WM_APP + 0x113", win_ship, "Windows dev diagnostic message leaked into shipping")
        self.assertIn("WM_APP + 0x113", win_dev, "Windows dev diagnostic message missing in development")
        self.assertNotIn("0x4e4f5601", win_ship)
        self.assertIn("0x4e4f5601", win_dev)

        main_cpp = WINDOWS_MAIN_CPP.read_text(encoding="utf-8")
        self.assertIn("kDevelopment ? resources::Profile::Development : resources::Profile::Shipping", main_cpp)
        self.assertIn("VmLoaded() == kManaged", main_cpp)

    def test_android_shipping_exposes_no_dev_hooks_and_strips_debug(self):
        android_ship = _strip_comments(_preprocess_development_flag(ANDROID_HOST_CPP.read_text(encoding="utf-8"), dev_enabled=False))
        for forbidden in ("novaInspect", "QueryObservation", "DevSnapshot"):
            self.assertNotIn(forbidden, android_ship)
        self.assertIn("NOVA_LIBRARY_DEVELOPMENT ? r::Profile::Development : r::Profile::Shipping", android_ship)
        self.assertIn("-Wl,--strip-debug", ANDROID_CMAKE.read_text(encoding="utf-8"))

        android_cs = ANDROID_CS.read_text(encoding="utf-8")
        for forbidden in ("novaInspect", "QueryObservation", "DevSnapshot"):
            self.assertNotIn(forbidden, android_cs)

    def test_managed_csproj_contracts_across_all_four_platforms(self):
        # 1. Android NovaAndroid.csproj
        android_root = _parse_csproj(ANDROID_CSPROJ)
        android_props = _csproj_properties(android_root, unconditional_only=True)
        self.assertEqual(android_props["TargetFramework"], "net10.0-android")
        self.assertEqual(android_props["RuntimeIdentifier"], "android-arm64")
        self.assertEqual(android_props["UseMonoRuntime"], "false")
        self.assertEqual(android_props["AllowUnsafeBlocks"], "true")
        self.assertEqual(android_props["Deterministic"], "true")
        android_compiles = {item["Include"] for item in _csproj_items(android_root, "Compile")}
        self.assertTrue({"MainActivity.cs", "Game.cs", "sdk/Nova.Language.cs", "sdk/Nova.Language.g.cs"} <= android_compiles)
        android_native = _csproj_items(android_root, "AndroidNativeLibrary")
        self.assertTrue(any(item.get("Abi") == "arm64-v8a" and "$(NovaHostLibrary)" in item.get("Include", "") for item in android_native))

        # 2. iOS NovaIos.csproj
        ios_root = _parse_csproj(IOS_CSPROJ)
        ios_props = _csproj_properties(ios_root, unconditional_only=True)
        self.assertEqual(ios_props["TargetFramework"], "net10.0-ios")
        self.assertEqual(ios_props["RuntimeIdentifier"], "ios-arm64")
        self.assertEqual(ios_props["SupportedOSPlatformVersion"], "15.0")
        self.assertEqual(ios_props["PublishAot"], "true")
        self.assertEqual(ios_props["PublishTrimmed"], "true")
        self.assertEqual(ios_props["UseInterpreter"], "false")
        self.assertEqual(ios_props["AllowUnsafeBlocks"], "true")
        self.assertEqual(ios_props["Deterministic"], "true")
        # NOVA_LIBRARY_DEVELOPMENT must be strictly conditional on $(NovaDevelopment) == 'true'.
        self.assertNotIn("NOVA_LIBRARY_DEVELOPMENT", ios_props.get("DefineConstants", ""))
        dev_groups = [
            pg for pg in ios_root.findall("PropertyGroup")
            if pg.attrib.get("Condition") == "'$(NovaDevelopment)' == 'true'"
        ]
        self.assertTrue(
            any("NOVA_LIBRARY_DEVELOPMENT" in (pg.findtext("DefineConstants") or "") for pg in dev_groups),
            "NovaIos.csproj must define NOVA_LIBRARY_DEVELOPMENT only when $(NovaDevelopment) == 'true'",
        )
        ship_groups = [
            pg for pg in ios_root.findall("PropertyGroup")
            if pg.attrib.get("Condition") == "'$(NovaDevelopment)' != 'true'"
        ]
        self.assertTrue(ship_groups, "NovaIos.csproj must have a shipping PropertyGroup")
        self.assertEqual(ship_groups[0].findtext("DebugSymbols"), "false")
        self.assertEqual(ship_groups[0].findtext("DebugType"), "none")
        self.assertEqual(ship_groups[0].findtext("MtouchDebug"), "false")
        ios_direct = {item["Include"] for item in _csproj_items(ios_root, "DirectPInvoke")}
        self.assertTrue({"__Internal", "nova_web_bridge"} <= ios_direct)
        ios_native = _csproj_items(ios_root, "NativeReference")
        self.assertTrue(ios_native and all(item.get("Kind") == "Static" for item in ios_native))

        # 3. Web NovaBrowser.csproj
        web_root = _parse_csproj(WEB_CSPROJ)
        web_props = _csproj_properties(web_root, unconditional_only=True)
        self.assertEqual(web_props["TargetFramework"], "net10.0")
        self.assertEqual(web_props["RuntimeIdentifier"], "browser-wasm")
        self.assertEqual(web_props["AllowUnsafeBlocks"], "true")
        self.assertEqual(web_props["WasmBuildNative"], "true")
        self.assertEqual(web_props["WasmNativeDebugSymbols"], "false")
        self.assertEqual(web_props["PublishTrimmed"], "true")
        web_native_includes = ";".join(item.get("Include", "") for item in _csproj_items(web_root, "NativeFileReference"))
        for lib in ("nova_web_bridge.a", "libnova_graphics.a", "libnova_language.a", "libnova_runtime.a"):
            self.assertIn(lib, web_native_includes)

        # 4. Windows Game.csproj
        win_root = _parse_csproj(WINDOWS_GAME_CSPROJ)
        win_props = _csproj_properties(win_root, unconditional_only=True)
        self.assertEqual(win_props["TargetFramework"], "net10.0")
        self.assertEqual(win_props["AllowUnsafeBlocks"], "true")
        self.assertEqual(win_props["DebugType"], "none")
        self.assertEqual(win_props["Deterministic"], "true")
        self.assertEqual(win_props["RollForward"], "Disable")
        win_compiles = {item["Include"] for item in _csproj_items(win_root, "Compile")}
        self.assertTrue(
            {"../project/Game.cs", "$(NovaSdkDir)/Nova.Language.g.cs", "$(NovaSdkDir)/Nova.Language.cs"} <= win_compiles
        )

    def test_all_four_cmake_templates_wire_development_and_managed_macros(self):
        for name, path in (
            ("windows", WINDOWS_CMAKE),
            ("web", WEB_CMAKE),
            ("android", ANDROID_CMAKE),
            ("ios", IOS_CMAKE),
        ):
            with self.subTest(platform=name):
                text = path.read_text(encoding="utf-8")
                self.assertIn("NOVA_LIBRARY_MANAGED=$<BOOL:${NOVA_LIBRARY_MANAGED}>", text)
                self.assertIn("NOVA_LIBRARY_DEVELOPMENT=$<BOOL:${NOVA_LIBRARY_DEVELOPMENT}>", text)
                self.assertIn('NOVA_LIBRARY_BUILD_ID="${NOVA_LIBRARY_BUILD_ID}"', text)
                self.assertIn("option(NOVA_LIBRARY_DEVELOPMENT", text)
                self.assertIn("option(NOVA_LIBRARY_MANAGED", text)


class TestNegativeMutationDetection(unittest.TestCase):
    """Negative self-tests verifying our ABI parity parsers catch real drift and shipping leaks."""

    def test_detects_unguarded_dev_symbol_leak_in_shipping_preprocess(self):
        leaked = (
            "#if defined(NOVA_LIBRARY_DEVELOPMENT) && NOVA_LIBRARY_DEVELOPMENT != 0\n"
            "int NovaIosQueryObservation(NovaIosDevSnapshot* out);\n"
            "#endif\n"
            "int NovaIosLeakedDevHook(void);\n"
        )
        ship_view = _preprocess_development_flag(leaked, dev_enabled=False)
        dev_view = _preprocess_development_flag(leaked, dev_enabled=True)
        self.assertNotIn("NovaIosQueryObservation", ship_view)
        self.assertIn("NovaIosQueryObservation", dev_view)
        self.assertIn("NovaIosLeakedDevHook", ship_view)

    def test_detects_pinvoke_calling_convention_and_signature_drift(self):
        drifted_cs = (
            'private const string HostLib = "nova_android_host";\n'
            "[DllImport(HostLib, CallingConvention = CallingConvention.StdCall)]\n"
            "private static extern int NovaAndroidState(int flags, nint nativeWindow, int width);\n"
        )
        imports = _parse_dllimports(drifted_cs)
        host_exports = _parse_extern_c_functions(ANDROID_HOST_CPP.read_text(encoding="utf-8"))
        self.assertNotEqual(imports["NovaAndroidState"]["calling_convention"], "Cdecl")
        self.assertNotEqual(imports["NovaAndroidState"]["params"], host_exports["NovaAndroidState"]["params"])

    def test_detects_struct_padding_or_layout_drift(self):
        mutated_abi = json.loads(ABI_JSON.read_text(encoding="utf-8"))
        # Swap a u32 before a u64 to introduce 4 bytes of internal alignment padding.
        mutated_abi["records"]["HaloToken"] = {"slot": "u32", "owner": "u64", "generation": "u32"}
        layout = _compute_record_layout(mutated_abi, "HaloToken", ptr_size=8)
        self.assertEqual(layout["internal_padding"], 4)
        self.assertEqual(layout["tail_padding"], 4)
        self.assertEqual(layout["size"], 24)

    def test_detects_missing_sequential_layout_attribute(self):
        broken_cs = "public unsafe struct NovaLangScope { public uint id; }\n"
        has_seq, fields = _parse_cs_struct_fields(broken_cs, "NovaLangScope")
        self.assertFalse(has_seq)
        self.assertEqual(fields, [("id", "uint")])

    def test_detects_flag_constant_drift(self):
        drifted_cs = "private const int FlagLost = 8;\n"
        consts = _parse_cs_consts(drifted_cs)
        ios_consts = _parse_cpp_int_constants(IOS_HOST_HPP.read_text(encoding="utf-8"))
        self.assertNotEqual(consts["FlagLost"], ios_consts["NOVA_IOS_FLAG_LOST"])


if __name__ == "__main__":
    unittest.main()
