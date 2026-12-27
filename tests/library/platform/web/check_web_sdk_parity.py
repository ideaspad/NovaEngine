"""Pure-Python 3.11+ Web SDK & shell parity auditor (SPEC-010 LBSHIP-03 / LBPORT-02 / LBPORT-05).

Audits:
  - `shells/web/library/host.cpp`
  - `templates/library/web/{CMakeLists.txt,index.html,main.js,native.js}`
  - `engine/modules/managed/web/{Browser.cs,NovaBrowser.csproj,bootstrap.js,opacity.cpp}`
  - `tools/project_builder/nova_builder/platform_web.py`
  - `probes/library_managed/web/` & `tests/library/managed/web/run_web.py` (LBPORT-02/LBPORT-05 guards)
  - Optional read-only cross-check against frozen `F:/NovaRuns/SHIP27/desktop-w2-b3/`

Verifies WASM export parity, shipping dev-symbol stripping, JS/C++ state-flag &
input parity, memory-growth / stale-view detachment guards, Mono interpreter
`calli` dispatch parity, and frozen b3 Web artifact parity using Python stdlib
only. Never executes audited binaries or launches a browser.
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys
import xml.etree.ElementTree as ET
import zipfile

SCHEMA = "nova.library.web_sdk_parity.v1"

DEFAULT_FROZEN_B3_DIR = Path("F:/NovaRuns/SHIP27/desktop-w2-b3")
FROZEN_B3_MATRIX_PIN = "7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1"

CANONICAL_WEB_EXPORTS = (
    "NovaWebStart",
    "NovaWebState",
    "NovaWebInput",
    "NovaWebTick",
    "NovaWebStop",
)
CANONICAL_JS_API = ("Start", "State", "Input", "Tick", "Stop")
CANONICAL_SDK_ARCHIVES_ORDER = (
    "Graphics",
    "Language",
    "Halo",
    "WorldResources",
    "World",
    "Resources",
    "Runtime",
)
CANONICAL_STATE_FLAGS = {
    "Focus": 1,
    "Visible": 2,
    "Lost": 4,
    "Sized": 8,
    "Cancel": 16,
}
CANONICAL_INPUT_KINDS = {
    "press": 0,
    "release": 1,
    "capture": 2,
    "uncapture": 3,
}
DEV_INSPECT_TOKENS = (
    "novaInspect",
    "NovaWebObserve",
    "NovaWebEndObservation",
    "novaWebView",
)
FROZEN_WEB_KEYS = (
    "web/development/native",
    "web/development/managed",
    "web/shipping/native",
    "web/shipping/managed",
)

_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_MAX_WASM_BYTES = 128 * 1024 * 1024


class ParityInputError(ValueError):
    """Raised when required source files, archives, or CLI inputs are invalid/corrupt."""


@dataclass(frozen=True)
class Finding:
    check: str
    ruleId: str
    location: str
    detail: str

    def to_dict(self) -> dict[str, str]:
        return asdict(self)


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _check_plain(path: Path) -> None:
    """Reject symlinks and Windows reparse points BEFORE any .resolve() call."""
    try:
        st = path.lstat()
    except OSError as exc:
        raise ParityInputError(f"cannot stat path {path}: {exc}") from exc
    if stat.S_ISLNK(st.st_mode) or bool(
        getattr(st, "st_file_attributes", 0)
        & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    ):
        raise ParityInputError(f"symlink or reparse point rejected: {path}")
    if not (stat.S_ISREG(st.st_mode) or stat.S_ISDIR(st.st_mode)):
        raise ParityInputError(f"unsupported file type: {path}")


def _read_plain_text(root: Path, rel: str) -> str:
    if ":" in rel or "\\" in rel or rel.startswith("/") or "\x00" in rel:
        raise ParityInputError(f"unsafe relative path: {rel!r}")
    parts = rel.split("/")
    if any(p in ("", ".", "..") for p in parts):
        raise ParityInputError(f"unsafe path traversal: {rel!r}")
    cur = root
    for part in parts[:-1]:
        cur = cur / part
        _check_plain(cur)
        if not cur.is_dir():
            raise ParityInputError(f"expected directory component: {cur}")
    target = cur / parts[-1]
    _check_plain(target)
    if not target.is_file():
        raise ParityInputError(f"missing required file: {target}")
    if not target.resolve().is_relative_to(root.resolve()):
        raise ParityInputError(f"path escaped repo root: {rel!r}")
    try:
        return target.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        raise ParityInputError(f"failed reading UTF-8 file {target}: {exc}") from exc


def _load_json_strict(raw: bytes, location: str) -> dict:
    def unique_pairs(pairs: list[tuple[str, object]]) -> dict[str, object]:
        obj: dict[str, object] = {}
        for k, v in pairs:
            if k in obj:
                raise ParityInputError(f"duplicate JSON key {k!r} in {location}")
            obj[k] = v
        return obj

    def bad_const(token: str) -> None:
        raise ParityInputError(f"non-finite JSON constant {token!r} in {location}")

    try:
        parsed = json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=unique_pairs,
            parse_constant=bad_const,
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ParityInputError(f"invalid JSON in {location}: {exc}") from exc
    if not isinstance(parsed, dict):
        raise ParityInputError(f"expected JSON object in {location}")
    return parsed


def _parse_wasm_imports_exports(data: bytes, location: str) -> tuple[list[str], list[str]]:
    """Minimal pure-Python WebAssembly v1 import/export parser (stdlib only)."""
    if len(data) < 8 or data[:8] != b"\x00asm\x01\x00\x00\x00":
        raise ParityInputError(f"{location}: invalid WebAssembly v1 header")
    if len(data) > _MAX_WASM_BYTES:
        raise ParityInputError(f"{location}: WebAssembly exceeds size limit")
    cursor = 8

    def take(size: int) -> bytes:
        nonlocal cursor
        if size < 0 or cursor + size > len(data):
            raise ParityInputError(f"{location}: truncated WebAssembly at offset {cursor}")
        chunk = data[cursor : cursor + size]
        cursor += size
        return chunk

    def u32() -> int:
        value = 0
        for shift in range(0, 35, 7):
            byte = take(1)[0]
            value |= (byte & 0x7F) << shift
            if byte < 0x80:
                if value >= (1 << 32):
                    raise ParityInputError(f"{location}: WebAssembly u32 overflow")
                return value
        raise ParityInputError(f"{location}: invalid WebAssembly LEB128 u32")

    def read_str() -> str:
        return take(u32()).decode("utf-8", errors="replace")

    def skip_limits() -> None:
        flags = take(1)[0]
        u32()
        if flags & 0x01:
            u32()

    imports: list[str] = []
    exports: list[str] = []

    while cursor < len(data):
        sec_id = take(1)[0]
        sec_size = u32()
        sec_end = cursor + sec_size
        if sec_end > len(data):
            raise ParityInputError(f"{location}: truncated WebAssembly section {sec_id}")
        if sec_id == 2:  # Import section
            count = u32()
            for _ in range(count):
                mod = read_str()
                field = read_str()
                kind = take(1)[0]
                if kind == 0:
                    u32()
                elif kind == 1:
                    take(1)
                    skip_limits()
                elif kind == 2:
                    skip_limits()
                elif kind == 3:
                    take(2)
                elif kind == 4:
                    take(1)
                    u32()
                else:
                    cursor = sec_end
                    break
                imports.append(f"{mod}.{field}")
            cursor = sec_end
        elif sec_id == 7:  # Export section
            count = u32()
            for _ in range(count):
                name = read_str()
                take(1)
                u32()
                exports.append(name)
            if cursor != sec_end:
                raise ParityInputError(f"{location}: malformed WebAssembly export section")
        else:
            cursor = sec_end

    return imports, exports


def _strip_dev_preprocessor_blocks(cpp_source: str) -> tuple[str, int]:
    """Remove `#if NOVA_LIBRARY_DEVELOPMENT ... #endif` blocks, handling nesting."""
    lines = cpp_source.splitlines(keepends=True)
    out: list[str] = []
    depth = 0
    dev_depth: int | None = None
    in_else_of_dev = False
    blocks_seen = 0

    for line in lines:
        stripped = line.strip()
        if re.match(r"^#\s*if\b", stripped):
            depth += 1
            if dev_depth is None and re.match(r"^#\s*if\s+(?:defined\s*\(\s*)?NOVA_LIBRARY_DEVELOPMENT\b", stripped):
                dev_depth = depth
                in_else_of_dev = False
                blocks_seen += 1
                continue
        elif re.match(r"^#\s*else\b", stripped):
            if dev_depth is not None and depth == dev_depth:
                in_else_of_dev = True
                continue
        elif re.match(r"^#\s*elif\b", stripped):
            if dev_depth is not None and depth == dev_depth:
                in_else_of_dev = True
                continue
        elif re.match(r"^#\s*endif\b", stripped):
            if dev_depth is not None and depth == dev_depth:
                dev_depth = None
                in_else_of_dev = False
                depth -= 1
                continue
            if depth > 0:
                depth -= 1

        if dev_depth is None or in_else_of_dev:
            out.append(line)

    return "".join(out), blocks_seen


class _AuditState:
    def __init__(self) -> None:
        self.findings: list[Finding] = []
        self.checks: dict[str, dict[str, object]] = {}

    def fail(self, check: str, rule_id: str, location: str, detail: str) -> None:
        self.findings.append(Finding(check=check, ruleId=rule_id, location=location, detail=detail))

    def record_check(self, check: str, details: dict[str, object]) -> None:
        failed = [f for f in self.findings if f.check == check]
        self.checks[check] = {
            "status": "PASSED" if not failed else "FAILED",
            "findingCount": len(failed),
            **details,
        }


def _check_wasm_export_parity(state: _AuditState, files: dict[str, str]) -> None:
    chk = "wasm_export_parity"
    host_cpp = files["shells/web/library/host.cpp"]
    cmake = files["templates/library/web/CMakeLists.txt"]
    native_js = files["templates/library/web/native.js"]
    browser_cs = files["engine/modules/managed/web/Browser.cs"]
    bootstrap_js = files["engine/modules/managed/web/bootstrap.js"]
    opacity_cpp = files["engine/modules/managed/web/opacity.cpp"]
    csproj = files["engine/modules/managed/web/NovaBrowser.csproj"]
    platform_web = files["tools/project_builder/nova_builder/platform_web.py"]

    # 1. C++ host exports + wasm32 static_assert
    for sym in CANONICAL_WEB_EXPORTS:
        if not re.search(rf'extern\s+"C"\s+int\s+{sym}\s*\(', host_cpp):
            state.fail(chk, "HOST_MISSING_EXPORT", "shells/web/library/host.cpp", f"missing extern \"C\" {sym}")
    if "static_assert(sizeof(void*) == 4);" not in host_cpp:
        state.fail(chk, "HOST_MISSING_WASM32_ASSERT", "shells/web/library/host.cpp", "missing 32-bit pointer static_assert")

    # 2. CMake Emscripten wasm32 guard & EXPORTED_FUNCTIONS parity
    if not re.search(r"if\s*\(\s*NOT\s+EMSCRIPTEN\s+OR\s+NOT\s+CMAKE_SIZEOF_VOID_P\s+EQUAL\s+4\s*\)", cmake):
        state.fail(chk, "CMAKE_MISSING_WASM32_GUARD", "templates/library/web/CMakeLists.txt", "missing wasm32 Emscripten guard")
    exp_match = re.search(r"-sEXPORTED_FUNCTIONS=([^\s\)]+)", cmake)
    if not exp_match:
        state.fail(chk, "CMAKE_MISSING_EXPORTED_FUNCTIONS", "templates/library/web/CMakeLists.txt", "missing -sEXPORTED_FUNCTIONS")
    else:
        exported_syms = [s.strip() for s in exp_match.group(1).split(",") if s.strip()]
        expected_em = [f"_{sym}" for sym in CANONICAL_WEB_EXPORTS]
        if exported_syms != expected_em:
            state.fail(
                chk,
                "CMAKE_EXPORTED_FUNCTIONS_DRIFT",
                "templates/library/web/CMakeLists.txt",
                f"expected {expected_em}, got {exported_syms}",
            )
    for required_flag in ("-sMODULARIZE=1", "-sEXPORT_ES6=1", "-sENVIRONMENT=web", "-sEXPORTED_RUNTIME_METHODS=FS", "-sFORCE_FILESYSTEM=1"):
        if required_flag not in cmake:
            state.fail(chk, "CMAKE_MISSING_EMSCRIPTEN_FLAG", "templates/library/web/CMakeLists.txt", f"missing {required_flag}")

    # 3. native.js & bootstrap.js JS module surface parity
    if 'language: "native"' not in native_js or 'profile: "@NOVA_PROFILE@"' not in native_js:
        state.fail(chk, "NATIVE_JS_METADATA_DRIFT", "templates/library/web/native.js", "missing native language/profile metadata")
    if "app._NovaWebStart(0, width, height)" not in native_js:
        state.fail(chk, "NATIVE_JS_START_NULL_ENTRY", "templates/library/web/native.js", "native Start must pass 0 entry to _NovaWebStart")
    for js_name, c_name in zip(CANONICAL_JS_API, CANONICAL_WEB_EXPORTS):
        if f"{js_name}:" not in native_js or f"app._{c_name}" not in native_js:
            state.fail(chk, "NATIVE_JS_BINDING_MISSING", "templates/library/web/native.js", f"missing {js_name} -> app._{c_name}")

    if 'import {dotnet} from "./_framework/dotnet.js";' not in bootstrap_js:
        state.fail(chk, "BOOTSTRAP_JS_MISSING_DOTNET", "engine/modules/managed/web/bootstrap.js", "missing ./_framework/dotnet.js import")
    if 'language: "managed"' not in bootstrap_js or 'profile: "@NOVA_PROFILE@"' not in bootstrap_js:
        state.fail(chk, "BOOTSTRAP_JS_METADATA_DRIFT", "engine/modules/managed/web/bootstrap.js", "missing managed language/profile metadata")
    if "await runtime.runMain(name, [])" not in bootstrap_js:
        state.fail(chk, "BOOTSTRAP_JS_MISSING_RUNMAIN", "engine/modules/managed/web/bootstrap.js", "missing runMain validation")
    for js_name in CANONICAL_JS_API:
        if f"{js_name}: api.{js_name}" not in bootstrap_js:
            state.fail(chk, "BOOTSTRAP_JS_BINDING_MISSING", "engine/modules/managed/web/bootstrap.js", f"missing {js_name}: api.{js_name}")

    # 4. Browser.cs C# P/Invoke, [JSExport], and float opacity retention
    if '[assembly: SupportedOSPlatform("browser")]' not in browser_cs:
        state.fail(chk, "BROWSER_CS_MISSING_OS_ATTR", "engine/modules/managed/web/Browser.cs", "missing SupportedOSPlatform(\"browser\")")
    if "IntPtr.Size == 4 && OperatingSystem.IsBrowser()" not in browser_cs:
        state.fail(chk, "BROWSER_CS_MISSING_WASM32_GUARD", "engine/modules/managed/web/Browser.cs", "missing WASM32 Main() guard")
    if "[DynamicDependency(nameof(NovaWebOpacity))]" not in browser_cs:
        state.fail(chk, "BROWSER_CS_MISSING_OPACITY_RETENTION", "engine/modules/managed/web/Browser.cs", "missing DynamicDependency(nameof(NovaWebOpacity))")
    if "NovaWebStart((nint)entry, width, height)" not in browser_cs:
        state.fail(chk, "BROWSER_CS_ENTRY_MARSHAL_DRIFT", "engine/modules/managed/web/Browser.cs", "Start must marshal &Game.Enter as nint")
    for c_name in (*CANONICAL_WEB_EXPORTS, "NovaWebOpacity"):
        if not re.search(
            rf"\[DllImport\(Bridge,\s*CallingConvention\s*=\s*CallingConvention\.Cdecl\)\]\s*"
            rf"private\s+static\s+extern\s+(?:unsafe\s+)?(?:int|uint)\s+{c_name}\s*\(",
            browser_cs,
        ):
            state.fail(chk, "BROWSER_CS_PINVOKE_MISSING", "engine/modules/managed/web/Browser.cs", f"missing Cdecl DllImport for {c_name}")
    for js_name in CANONICAL_JS_API:
        if not re.search(rf"\[JSExport\]\s*public\s+static\s+(?:unsafe\s+)?int\s+{js_name}\s*\(", browser_cs):
            state.fail(chk, "BROWSER_CS_JSEXPORT_MISSING", "engine/modules/managed/web/Browser.cs", f"missing [JSExport] {js_name}")

    # 5. opacity.cpp zero-STL C bridge
    if 'extern "C" uint32_t NOVA_LANG_CALL NovaWebOpacity(' not in opacity_cpp or "float value" not in opacity_cpp:
        state.fail(chk, "OPACITY_CPP_SIGNATURE_DRIFT", "engine/modules/managed/web/opacity.cpp", "NovaWebOpacity float signature mismatch")
    if "std::" in opacity_cpp:
        state.fail(chk, "OPACITY_CPP_STL_LEAK", "engine/modules/managed/web/opacity.cpp", "STL usage forbidden in opacity.cpp")

    # 6. SDK archive list & order parity across CMakeLists.txt, NovaBrowser.csproj, and platform_web.py
    cmake_arch_match = re.search(r"foreach\(name\s+IN\s+ITEMS\s+([^\)]+)\)", cmake)
    cmake_archives = cmake_arch_match.group(1).split() if cmake_arch_match else []
    if tuple(cmake_archives) != CANONICAL_SDK_ARCHIVES_ORDER:
        state.fail(
            chk,
            "CMAKE_ARCHIVE_ORDER_DRIFT",
            "templates/library/web/CMakeLists.txt",
            f"expected archive order {list(CANONICAL_SDK_ARCHIVES_ORDER)}, got {cmake_archives}",
        )

    try:
        xml_root = ET.fromstring(csproj)
    except ET.ParseError as exc:
        raise ParityInputError(f"invalid XML in NovaBrowser.csproj: {exc}") from exc
    csproj_refs = {
        part.strip()
        for el in xml_root.findall("./ItemGroup/NativeFileReference")
        for part in el.attrib.get("Include", "").split(";")
        if part.strip()
    }
    expected_csproj_refs = {
        "sdk/nova_web_bridge.a",
        "sdk/libnova_graphics.a",
        "sdk/libnova_language.a",
        "sdk/libnova_halo.a",
        "sdk/libnova_world_resources.a",
        "sdk/libnova_world.a",
        "sdk/libnova_resources.a",
        "sdk/libnova_runtime.a",
    }
    if csproj_refs != expected_csproj_refs:
        state.fail(
            chk,
            "CSPROJ_ARCHIVE_PARITY_DRIFT",
            "engine/modules/managed/web/NovaBrowser.csproj",
            f"NativeFileReference mismatch: missing={sorted(expected_csproj_refs - csproj_refs)} "
            f"extra={sorted(csproj_refs - expected_csproj_refs)}",
        )

    for sym in (*CANONICAL_WEB_EXPORTS, "NovaLangBind"):
        if f'"{sym}"' not in platform_web:
            state.fail(chk, "BUILDER_LINK_CHECK_MISSING_SYMBOL", "tools/project_builder/nova_builder/platform_web.py", f"_link() missing required symbol {sym}")
    if 'name.startswith("mono_wasm_")' not in platform_web:
        state.fail(chk, "BUILDER_LINK_MISSING_MONO_GUARD", "tools/project_builder/nova_builder/platform_web.py", "_link() missing mono_wasm_ native/managed separation guard")

    state.record_check(chk, {"exportsChecked": list(CANONICAL_WEB_EXPORTS), "archivesChecked": list(CANONICAL_SDK_ARCHIVES_ORDER)})


def _check_shipping_dev_stripping(state: _AuditState, files: dict[str, str]) -> None:
    chk = "shipping_dev_stripping"
    host_cpp = files["shells/web/library/host.cpp"]
    cmake = files["templates/library/web/CMakeLists.txt"]
    csproj = files["engine/modules/managed/web/NovaBrowser.csproj"]
    platform_web = files["tools/project_builder/nova_builder/platform_web.py"]

    # 1. host.cpp must gate all dev-inspect symbols strictly inside #if NOVA_LIBRARY_DEVELOPMENT
    stripped_host, dev_blocks = _strip_dev_preprocessor_blocks(host_cpp)
    if dev_blocks < 2:
        state.fail(chk, "HOST_DEV_GUARDS_MISSING", "shells/web/library/host.cpp", f"expected >=2 #if NOVA_LIBRARY_DEVELOPMENT blocks, found {dev_blocks}")
    for token in DEV_INSPECT_TOKENS:
        if token in stripped_host:
            state.fail(chk, "HOST_UNGUARDED_DEV_SYMBOL", "shells/web/library/host.cpp", f"dev token {token!r} leaks outside #if NOVA_LIBRARY_DEVELOPMENT")
    if "NOVA_LIBRARY_DEVELOPMENT ? r::Profile::Development : r::Profile::Shipping" not in host_cpp:
        state.fail(chk, "HOST_PROFILE_SELECT_DRIFT", "shells/web/library/host.cpp", "missing NOVA_LIBRARY_DEVELOPMENT profile selection")

    # 2. CMakeLists.txt forces trace/tests OFF and validates shipping graphics SDK
    for flag in ("set(NOVA_WORLD_UPDATES OFF)", "set(NOVA_GRAPHICS_TESTS OFF)", "set(NOVA_GRAPHICS_TRACE OFF)"):
        if flag not in cmake:
            state.fail(chk, "CMAKE_DEV_FEATURE_NOT_DISABLED", "templates/library/web/CMakeLists.txt", f"missing {flag}")
    if "NovaGraphics_TESTS OR NovaGraphics_TRACE" not in cmake or "NovaGraphics_SHIPPING STREQUAL NOVA_SHIPPING" not in cmake:
        state.fail(chk, "CMAKE_SDK_SHIPPING_CHECK_MISSING", "templates/library/web/CMakeLists.txt", "missing NovaGraphics shipping/trace validation")

    # 3. NovaBrowser.csproj trims, strips debug symbols, remaps NetCoreRoot, and excludes trace
    xml_root = ET.fromstring(csproj)
    props = {el.tag: (el.text or "").strip() for el in xml_root.findall("./PropertyGroup/*")}
    required_props = {
        "TargetFramework": "net10.0",
        "RuntimeIdentifier": "browser-wasm",
        "PublishTrimmed": "true",
        "DeterministicSourcePaths": "true",
        "WasmNativeDebugSymbols": "false",
        "RunAOTCompilation": "false",
        "WasmBuildNative": "true",
    }
    for k, expected_v in required_props.items():
        if props.get(k) != expected_v:
            state.fail(chk, "CSPROJ_SHIPPING_PROP_DRIFT", "engine/modules/managed/web/NovaBrowser.csproj", f"{k}: expected {expected_v!r}, got {props.get(k)!r}")
    if "-ffile-prefix-map=$(NetCoreRoot)=/_sdk/" not in props.get("EmccExtraCFlags", ""):
        state.fail(chk, "CSPROJ_MISSING_PREFIX_MAP", "engine/modules/managed/web/NovaBrowser.csproj", "missing -ffile-prefix-map=$(NetCoreRoot)=/_sdk/")
    if "trace" in csproj.lower():
        state.fail(chk, "CSPROJ_TRACE_REFERENCE", "engine/modules/managed/web/NovaBrowser.csproj", "unexpected trace reference in NovaBrowser.csproj")

    # 4. Shared JS/HTML shell templates must not hardcode dev inspection/trace/source-map markers
    for rel in (
        "templates/library/web/main.js",
        "templates/library/web/native.js",
        "templates/library/web/index.html",
        "engine/modules/managed/web/bootstrap.js",
    ):
        text = files[rel]
        for forbidden in (*DEV_INSPECT_TOKENS, "NovaTrace", "sources.json"):
            if forbidden in text:
                state.fail(chk, "SHELL_TEMPLATE_DEV_LEAK", rel, f"forbidden dev marker {forbidden!r} in shared shell template")

    # 5. platform_web.py path scrubber & env isolation
    if "def _check_paths(" not in platform_web or "_check_paths(output, roots)" not in platform_web:
        state.fail(chk, "BUILDER_MISSING_PATH_SCRUBBER", "tools/project_builder/nova_builder/platform_web.py", "missing _check_paths() publication path scrubber")
    if 'f"-DNOVA_LIBRARY_DEVELOPMENT={int(development)}"' not in platform_web:
        state.fail(chk, "BUILDER_MISSING_DEV_DEFINE", "tools/project_builder/nova_builder/platform_web.py", "missing -DNOVA_LIBRARY_DEVELOPMENT propagation")

    state.record_check(chk, {"devPreprocessorBlocks": dev_blocks})


def _check_shell_state_and_input_parity(state: _AuditState, files: dict[str, str]) -> None:
    chk = "shell_state_and_input_parity"
    host_cpp = files["shells/web/library/host.cpp"]
    main_js = files["templates/library/web/main.js"]
    index_html = files["templates/library/web/index.html"]

    # 1. C++ vs JS state flag bitmasks
    for name, expected_bit in CANONICAL_STATE_FLAGS.items():
        if not re.search(rf"constexpr\s+int\s+k{name}\s*=\s*{expected_bit}\s*;", host_cpp):
            state.fail(chk, "HOST_STATE_FLAG_DRIFT", "shells/web/library/host.cpp", f"expected k{name} = {expected_bit}")
        js_name = name.lower()
        if not re.search(rf"\b{js_name}\s*=\s*{expected_bit}\b", main_js):
            state.fail(chk, "JS_STATE_FLAG_DRIFT", "templates/library/web/main.js", f"expected JS flag {js_name} = {expected_bit}")

    # 2. Input kind constants
    for name, expected_val in CANONICAL_INPUT_KINDS.items():
        if not re.search(rf"\b{name}\s*=\s*{expected_val}\b", main_js):
            state.fail(chk, "JS_INPUT_KIND_DRIFT", "templates/library/web/main.js", f"expected JS input kind {name} = {expected_val}")

    # 3. WebGL2 context loss, touch cancel, bfcache, and trusted-event invariants
    js_invariants = [
        ("JS_MISSING_TRUSTED_CHECK", "if (closing || !e.isTrusted) return;", "must ignore untrusted synthetic DOM events"),
        ("JS_MISSING_CTX_LOST_PREVENT", "e.preventDefault();", "webglcontextlost must call e.preventDefault()"),
        ("JS_MISSING_CTX_LOST_LISTENER", '"webglcontextlost"', "missing webglcontextlost handler"),
        ("JS_MISSING_CTX_RESTORED_LISTENER", '"webglcontextrestored"', "missing webglcontextrestored handler"),
        ("JS_MISSING_POINTER_CANCEL", '"pointercancel"', "missing pointercancel handler"),
        ("JS_MISSING_LOST_CAPTURE", '"lostpointercapture"', "missing lostpointercapture handler"),
        ("JS_MISSING_PAGEHIDE", '"pagehide"', "missing pagehide bfcache handler"),
        ("JS_MISSING_PAGESHOW", '"pageshow"', "missing pageshow bfcache handler"),
        ("JS_MISSING_VISIBILITY", '"visibilitychange"', "missing visibilitychange handler"),
        ("JS_MISSING_OWNED_BUFFER_CHECK", "gl.drawingBufferWidth !== width || gl.drawingBufferHeight !== height", "missing drawingBuffer size ownership check"),
    ]
    for rule_id, needle, detail in js_invariants:
        if needle not in main_js:
            state.fail(chk, rule_id, "templates/library/web/main.js", detail)

    if "touch-action: none;" not in index_html or 'id="canvas"' not in index_html:
        state.fail(chk, "HTML_CANVAS_TOUCH_ACTION_MISSING", "templates/library/web/index.html", "canvas must declare id='canvas' and touch-action: none")

    state.record_check(chk, {"stateFlags": CANONICAL_STATE_FLAGS, "inputKinds": CANONICAL_INPUT_KINDS})


def _check_memory_growth_and_stale_view_guards(state: _AuditState, files: dict[str, str], repo_root: Path) -> None:
    chk = "memory_growth_and_stale_view_guards"
    cmake = files["templates/library/web/CMakeLists.txt"]
    main_js = files["templates/library/web/main.js"]
    host_cpp = files["shells/web/library/host.cpp"]

    # 1. Native Emscripten allows memory growth
    if "-sALLOW_MEMORY_GROWTH=1" not in cmake:
        state.fail(chk, "CMAKE_MISSING_ALLOW_MEMORY_GROWTH", "templates/library/web/CMakeLists.txt", "missing -sALLOW_MEMORY_GROWTH=1")

    # 2. Shell JS wasm32 pixel extent overflow guard & zero stale HEAPU8 caching
    if "w * h > 0x3fffffff" not in main_js:
        state.fail(chk, "JS_MISSING_WASM32_EXTENT_GUARD", "templates/library/web/main.js", "missing wasm32 RGBA8 pixel extent guard (0x3fffffff)")
    for forbidden_view in ("HEAPU8", "HEAP32", "wasmMemory.buffer"):
        if forbidden_view in main_js:
            state.fail(chk, "JS_RAW_WASM_HEAP_VIEW", "templates/library/web/main.js", f"main.js must not cache raw WASM heap view {forbidden_view!r}")
    if "module.FS.writeFile(\"/\" + path, new Uint8Array(bytes))" not in main_js:
        state.fail(chk, "JS_FS_WRITE_VIEW_DRIFT", "templates/library/web/main.js", "missing fresh Uint8Array writeFile per asset")

    # 3. C++ host extent overflow guard & realloc/free cleanup
    if "SIZE_MAX / 4" not in host_cpp:
        state.fail(chk, "HOST_MISSING_EXTENT_OVERFLOW_GUARD", "shells/web/library/host.cpp", "missing SIZE_MAX / 4 extent overflow guard")
    if "realloc(browser.pixels, bytes)" not in host_cpp or "Status::Capacity" not in host_cpp:
        state.fail(chk, "HOST_MISSING_RESERVE_CAPACITY_CHECK", "shells/web/library/host.cpp", "missing realloc/Status::Capacity guard in Reserve()")
    if "free(browser.pixels);" not in host_cpp:
        state.fail(chk, "HOST_MISSING_PIXELS_FREE", "shells/web/library/host.cpp", "missing free(browser.pixels) in NovaWebStop()")

    # 4. LBPORT-02 / LBPORT-05 probe & receipt stale-view detachment guards (when present in repo)
    probe_checked = False
    probe_cs_rel = "probes/library_managed/web/Program.cs"
    probe_js_rel = "probes/library_managed/web/wwwroot/main.js"
    run_web_rel = "tests/library/managed/web/run_web.py"
    if (repo_root / probe_cs_rel).exists() or (repo_root / probe_js_rel).exists() or (repo_root / run_web_rel).exists():
        probe_checked = True
        probe_cs = _read_plain_text(repo_root, probe_cs_rel)
        probe_js = _read_plain_text(repo_root, probe_js_rel)
        run_web = _read_plain_text(repo_root, run_web_rel)

        if "*scratch = 0xa5;" not in probe_cs or "NativeMemory.Free(scratch);" not in probe_cs:
            state.fail(chk, "LBPORT02_PROBE_CANARY_MISSING", probe_cs_rel, "missing 0xa5 growth canary or NativeMemory.Free")
        if "localHeapViewU8()" not in probe_js or "old.byteLength === 0 && live.buffer !== old.buffer" not in probe_js:
            state.fail(chk, "LBPORT02_STALE_VIEW_CHECK_MISSING", probe_js_rel, "missing detached old-view assertion after WASM memory growth")
        if "live[address] = 0x5a;" not in probe_js:
            state.fail(chk, "LBPORT02_NEW_VIEW_WRITE_MISSING", probe_js_rel, "missing 0x5a write through fresh view")
        if "before % 65536 == after % 65536 == 0" not in run_web or 'report.get("detached") is True' not in run_web or 'report.get("readback") == 0x5A' not in run_web:
            state.fail(chk, "LBPORT02_VALIDATOR_GROWTH_GUARD_MISSING", run_web_rel, "missing 64KiB page-aligned growth/detached/0x5A validation")

    state.record_check(chk, {"lbportProbeGuardsChecked": probe_checked})


def _check_mono_dispatch_and_abi_parity(state: _AuditState, files: dict[str, str], repo_root: Path) -> None:
    chk = "mono_dispatch_and_abi_parity"
    platform_web = files["tools/project_builder/nova_builder/platform_web.py"]

    if "def _dispatch(" not in platform_web or '"bind": "IIIII"' not in platform_web:
        state.fail(chk, "BUILDER_DISPATCH_CHECK_MISSING", "tools/project_builder/nova_builder/platform_web.py", "missing _dispatch() with bind='IIIII'")
    if '{"void": "V", "u32": "I", "u64": "L", "f32": "F"}' not in platform_web:
        state.fail(chk, "BUILDER_DISPATCH_TYPE_MAP_DRIFT", "tools/project_builder/nova_builder/platform_web.py", "unexpected wasm32 ABI type code map in _dispatch()")

    abi_checked = False
    abi_rel = "sdk/csharp/abi.json"
    if (repo_root / abi_rel).exists():
        abi_checked = True
        abi_raw = _read_plain_text(repo_root, abi_rel).encode("utf-8")
        abi_doc = _load_json_strict(abi_raw, abi_rel)
        api_fns = abi_doc.get("functions", {}).get("Api", {})
        if not isinstance(api_fns, dict) or "haloSetOpacity" not in api_fns:
            state.fail(chk, "ABI_MISSING_HALO_SET_OPACITY", abi_rel, "sdk/csharp/abi.json missing functions.Api.haloSetOpacity")
        else:
            def code(field: str) -> str:
                if field.endswith("*"):
                    return "I"
                return {"void": "V", "u32": "I", "u64": "L", "f32": "F"}[field]
            shape = "".join(code(f) for f in api_fns["haloSetOpacity"])
            if shape != "IIIFI":
                state.fail(chk, "ABI_OPACITY_SHAPE_DRIFT", abi_rel, f"haloSetOpacity expected shape IIIFI, got {shape}")

    state.record_check(chk, {"abiJsonCrossChecked": abi_checked})


def _check_frozen_b3_crosscheck(
    state: _AuditState,
    frozen_dir: Path,
    matrix_pin: str,
) -> dict[str, object]:
    """Read-only parity cross-check against frozen LBSHIP-03 desktop-w2-b3 Web archives."""
    chk = "frozen_b3_crosscheck"
    _check_plain(frozen_dir)
    if not frozen_dir.is_dir():
        raise ParityInputError(f"frozen b3 directory is not a directory: {frozen_dir}")
    matrix_path = frozen_dir / "matrix.json"
    _check_plain(matrix_path)
    if not matrix_path.is_file():
        raise ParityInputError(f"missing matrix.json in {frozen_dir}")
    matrix_raw = matrix_path.read_bytes()
    actual_pin = _sha256_bytes(matrix_raw)
    if not _HEX64_RE.fullmatch(matrix_pin):
        raise ParityInputError(f"invalid matrix pin: {matrix_pin!r}")
    if actual_pin != matrix_pin:
        state.fail(chk, "FROZEN_B3_MATRIX_PIN_MISMATCH", str(matrix_path), f"expected {matrix_pin}, got {actual_pin}")
        state.record_check(chk, {"status": "FAILED", "matrixPin": actual_pin})
        return {"status": "FAILED", "matrixPin": actual_pin}

    matrix = _load_json_strict(matrix_raw, str(matrix_path))
    builds = matrix.get("builds", {})
    archives = matrix.get("archives", {})
    packages_dir = frozen_dir / "packages"
    _check_plain(packages_dir)

    variants_summary: dict[str, dict[str, object]] = {}
    for key in FROZEN_WEB_KEYS:
        build = builds.get(key)
        arch = archives.get(key)
        if not isinstance(build, dict) or not isinstance(arch, dict):
            state.fail(chk, "FROZEN_B3_MISSING_VARIANT", str(matrix_path), f"missing build/archive entry for {key}")
            continue
        _, profile, lang = key.split("/")
        zip_name = arch.get("file")
        if not isinstance(zip_name, str) or "/" in zip_name or "\\" in zip_name or ":" in zip_name:
            raise ParityInputError(f"unsafe archive filename in matrix.json for {key}: {zip_name!r}")
        zip_path = packages_dir / zip_name
        _check_plain(zip_path)
        zip_bytes = zip_path.read_bytes()
        if _sha256_bytes(zip_bytes) != arch.get("sha256"):
            state.fail(chk, "FROZEN_B3_ARCHIVE_PIN_MISMATCH", zip_name, f"archive SHA-256 mismatch for {key}")
            continue

        try:
            zf = zipfile.ZipFile(io.BytesIO(zip_bytes), "r")
        except zipfile.BadZipFile as exc:
            raise ParityInputError(f"corrupt frozen archive {zip_path}: {exc}") from exc

        with zf:
            names = set(zf.namelist())
            for member in names:
                if "\\" in member or member.startswith("/") or ".." in PurePosixPath(member).parts:
                    raise ParityInputError(f"unsafe member {member!r} in {zip_name}")

            # Verify bootstrap.js language/profile metadata matches
            boot_text = zf.read("app/bootstrap.js").decode("utf-8", errors="replace")
            expected_prof_tok = "dev" if profile == "development" else "ship"
            if f'language: "{lang}"' not in boot_text or f'profile: "{expected_prof_tok}"' not in boot_text:
                state.fail(chk, "FROZEN_B3_BOOTSTRAP_DRIFT", f"{zip_name}:app/bootstrap.js", f"expected language={lang}, profile={expected_prof_tok}")

            # Verify shipping excludes sources.json
            if profile == "shipping" and any(n.endswith("sources.json") for n in names):
                state.fail(chk, "FROZEN_B3_SHIPPING_SOURCES_JSON", zip_name, "shipping archive contains sources.json")

            # Parse main WASM payload for exports/imports and check dev-inspect stripping
            if lang == "native":
                wasm_member = "app/nova.wasm"
                js_member = "app/nova.js"
                if wasm_member not in names or js_member not in names:
                    state.fail(chk, "FROZEN_B3_NATIVE_MISSING_WASM", zip_name, "native archive missing nova.wasm/nova.js")
                    continue
                if any(n.startswith("app/_framework/") for n in names):
                    state.fail(chk, "FROZEN_B3_NATIVE_HAS_FRAMEWORK", zip_name, "native archive must not contain _framework/")
                imports, exports = _parse_wasm_imports_exports(zf.read(wasm_member), f"{zip_name}:{wasm_member}")
                missing_exports = [sym for sym in CANONICAL_WEB_EXPORTS if sym not in exports]
                if missing_exports:
                    state.fail(chk, "FROZEN_B3_MISSING_WASM_EXPORTS", f"{zip_name}:{wasm_member}", f"missing exports {missing_exports}")
                js_text = zf.read(js_member).decode("utf-8", errors="replace")
            else:
                native_wasms = sorted(
                    n for n in names if n.startswith("app/_framework/dotnet.native.") and n.endswith(".wasm")
                )
                native_jss = sorted(
                    n for n in names if n.startswith("app/_framework/dotnet.native.") and n.endswith(".js")
                )
                if len(native_wasms) != 1 or len(native_jss) != 1:
                    state.fail(chk, "FROZEN_B3_MANAGED_WASM_COUNT", zip_name, f"expected 1 dotnet.native wasm/js, got {native_wasms}/{native_jss}")
                    continue
                if "app/nova.wasm" in names:
                    state.fail(chk, "FROZEN_B3_MANAGED_HAS_NATIVE_WASM", zip_name, "managed archive must not contain nova.wasm")
                wasm_member, js_member = native_wasms[0], native_jss[0]
                imports, exports = _parse_wasm_imports_exports(zf.read(wasm_member), f"{zip_name}:{wasm_member}")
                js_text = zf.read(js_member).decode("utf-8", errors="replace")

            has_observe_import = any("NovaWebObserve" in imp or "NovaWebEndObservation" in imp for imp in imports)
            has_inspect_js = any(tok in js_text for tok in DEV_INSPECT_TOKENS)
            if profile == "shipping":
                if has_observe_import:
                    state.fail(chk, "FROZEN_B3_SHIPPING_WASM_DEV_IMPORT", f"{zip_name}:{wasm_member}", "shipping WASM imports dev observation hook")
                if has_inspect_js:
                    state.fail(chk, "FROZEN_B3_SHIPPING_JS_DEV_TOKEN", f"{zip_name}:{js_member}", "shipping JS contains dev inspection marker")
            else:
                if not has_observe_import:
                    state.fail(chk, "FROZEN_B3_DEV_MISSING_OBSERVE_IMPORT", f"{zip_name}:{wasm_member}", "development WASM expected NovaWebObserve import")

            variants_summary[key] = {
                "archive": zip_name,
                "wasm": wasm_member,
                "hasObserveImport": has_observe_import,
                "hasInspectJs": has_inspect_js,
                "nativeExportsMatched": lang == "native" and all(sym in exports for sym in CANONICAL_WEB_EXPORTS),
            }

    info = {
        "matrixPin": actual_pin,
        "variantsChecked": len(variants_summary),
        "variants": variants_summary,
    }
    state.record_check(chk, info)
    return info


def audit_web_sdk_parity(
    repo_root: Path,
    *,
    frozen_b3_dir: Path | None = None,
    frozen_b3_pin: str = FROZEN_B3_MATRIX_PIN,
    require_frozen_b3: bool = False,
) -> dict[str, object]:
    """Run all Web SDK & shell parity checks against repo_root (plus optional frozen b3 cross-check)."""
    _check_plain(repo_root)
    if not repo_root.is_dir():
        raise ParityInputError(f"repo_root is not a directory: {repo_root}")

    required_files = (
        "shells/web/library/host.cpp",
        "templates/library/web/CMakeLists.txt",
        "templates/library/web/index.html",
        "templates/library/web/main.js",
        "templates/library/web/native.js",
        "engine/modules/managed/web/Browser.cs",
        "engine/modules/managed/web/NovaBrowser.csproj",
        "engine/modules/managed/web/bootstrap.js",
        "engine/modules/managed/web/opacity.cpp",
        "tools/project_builder/nova_builder/platform_web.py",
    )
    files = {rel: _read_plain_text(repo_root, rel) for rel in required_files}

    state = _AuditState()
    _check_wasm_export_parity(state, files)
    _check_shipping_dev_stripping(state, files)
    _check_shell_state_and_input_parity(state, files)
    _check_memory_growth_and_stale_view_guards(state, files, repo_root)
    _check_mono_dispatch_and_abi_parity(state, files, repo_root)

    frozen_result: dict[str, object]
    if frozen_b3_dir is not None:
        if frozen_b3_dir.exists() or os.path.lexists(frozen_b3_dir):
            frozen_result = _check_frozen_b3_crosscheck(state, frozen_b3_dir, frozen_b3_pin)
        elif require_frozen_b3:
            raise ParityInputError(f"requested frozen b3 directory not found: {frozen_b3_dir}")
        else:
            frozen_result = {"status": "SKIPPED", "reason": f"not present: {frozen_b3_dir}"}
            state.checks["frozen_b3_crosscheck"] = frozen_result
    else:
        frozen_result = {"status": "SKIPPED", "reason": "disabled by caller"}
        state.checks["frozen_b3_crosscheck"] = frozen_result

    return {
        "schema": SCHEMA,
        "repoRoot": str(repo_root.resolve()),
        "status": "PASSED" if not state.findings else "FAILED",
        "findingCount": len(state.findings),
        "checkedFiles": list(required_files),
        "checks": state.checks,
        "frozenB3": frozen_result,
        "findings": [f.to_dict() for f in state.findings],
    }


def _write_exclusive_json(path: Path, payload: dict[str, object]) -> None:
    if os.path.lexists(path):
        raise ParityInputError(f"refusing to overwrite existing output: {path}")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    default_root = Path(__file__).resolve().parents[4]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=default_root, help="NovaEngine repository root")
    parser.add_argument(
        "--frozen-b3",
        type=Path,
        default=None,
        help=f"Optional path to frozen desktop-w2-b3 directory (auto-checks {DEFAULT_FROZEN_B3_DIR} if present unless --skip-frozen-b3)",
    )
    parser.add_argument("--frozen-b3-pin", default=FROZEN_B3_MATRIX_PIN, help="Expected SHA-256 pin of frozen matrix.json")
    parser.add_argument("--skip-frozen-b3", action="store_true", help="Skip optional frozen b3 cross-check")
    parser.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON report to stdout")
    parser.add_argument("--out", type=Path, help="Write deterministic JSON report to a new file (refuses overwrite)")
    args = parser.parse_args(argv)

    if args.skip_frozen_b3:
        frozen_dir = None
        require_frozen = False
    elif args.frozen_b3 is not None:
        frozen_dir = args.frozen_b3
        require_frozen = True
    else:
        frozen_dir = DEFAULT_FROZEN_B3_DIR
        require_frozen = False

    try:
        report = audit_web_sdk_parity(
            args.repo_root,
            frozen_b3_dir=frozen_dir,
            frozen_b3_pin=args.frozen_b3_pin,
            require_frozen_b3=require_frozen,
        )
        if args.out is not None:
            _write_exclusive_json(args.out, report)
    except ParityInputError as exc:
        print(f"web_sdk_parity error: {exc}", file=sys.stderr)
        return 2

    if args.as_json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        passed_checks = sum(1 for v in report["checks"].values() if v.get("status") == "PASSED")
        total_checks = len(report["checks"])
        frozen_status = report["checks"]["frozen_b3_crosscheck"]["status"]
        print(
            f"Web SDK & Shell Parity Audit: {report['status']} "
            f"({passed_checks}/{total_checks} checks passed, findings={report['findingCount']}, frozen_b3={frozen_status})"
        )
        for f in report["findings"]:
            print(f"  - [{f['ruleId']}] {f['location']}: {f['detail']}")

    return 0 if report["status"] == "PASSED" else 1


if __name__ == "__main__":
    raise SystemExit(main())
