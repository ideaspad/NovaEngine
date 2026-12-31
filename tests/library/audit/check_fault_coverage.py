"""Pure-Python 3.11+ Status & Fault coverage auditor for NovaEngine SPEC-010 (LBAUDIT-01).

Audits every Status, FailurePoint, Mismatch, and Fault enum value across:
  1. C++ public headers:
     - engine/library/public/nova/runtime.hpp        (nova::Status, nova::FailurePoint)
     - engine/asset/library/public/nova/resources.hpp (nova::resources::Fault)
     - engine/reflection/public/nova/metadata.hpp    (nova::metadata::Status, nova::metadata::Mismatch)
  2. C++ bridge & implementation coverage:
     - engine/scripting/language/src/language.cpp    (FromRuntime, ToRuntime, HaloStatus)
     - engine/asset/library/src/*.cpp                (Fault::* emission/handling coverage)
     - engine/library/src/*.cpp                      (FailurePoint::* emission/handling coverage)
  3. C# bindings:
     - sdk/csharp/abi.json                           (statusCodes 0..N-1)
     - sdk/csharp/Nova.Language.cs                   (NovaLangStatus.* references)
     - engine/modules/managed/ios/AppDelegate.cs     (StatusOk/StatusPending/StatusCancelled constants)
     - engine/modules/managed/android/MainActivity.cs (NovaAndroidStart/NovaAndroidStop status checks)
  4. Python tools:
     - sdk/csharp/generate.py                        (Halo statusCodes/mismatchCodes + status count guard)
     - tools/binding_generator/library_metadata.py   (STATUS, MISMATCH tables)

Zero third-party dependencies; read-only static inspection via json, re, and ast.
"""
from __future__ import annotations

import argparse
import ast
from dataclasses import dataclass
import json
from pathlib import Path
import re
import sys
from typing import Any

_AUDIT_DIR = Path(__file__).resolve().parent
if str(_AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(_AUDIT_DIR))

from check_abi_parity import (  # noqa: E402
    CppEnum,
    Finding,
    ParityParseError,
    _check_cpp_enum_basics,
    _extract_balanced,
    _extract_cpp_function_body,
    _strip_c_style_comments_and_strings,
    default_repo_root,
    parse_abi_json,
    parse_cpp_header,
    parse_csharp_language,
)


REQUIRED_FILES: dict[str, str] = {
    "runtime_hpp": "engine/library/public/nova/runtime.hpp",
    "resources_hpp": "engine/asset/library/public/nova/resources.hpp",
    "metadata_hpp": "engine/reflection/public/nova/metadata.hpp",
    "language_cpp": "engine/scripting/language/src/language.cpp",
    "abi_json": "sdk/csharp/abi.json",
    "csharp_wrapper": "sdk/csharp/Nova.Language.cs",
    "ios_app_delegate_cs": "engine/modules/managed/ios/AppDelegate.cs",
    "android_main_activity_cs": "engine/modules/managed/android/MainActivity.cs",
    "csharp_generate_py": "sdk/csharp/generate.py",
    "library_metadata_py": "tools/binding_generator/library_metadata.py",
}

REQUIRED_DIRS: dict[str, str] = {
    "resources_src_dir": "engine/asset/library/src",
    "runtime_src_dir": "engine/library/src",
}


@dataclass(frozen=True)
class FaultCoverageReport:
    repo_root: str
    ok: bool
    checked_files: tuple[str, ...]
    checks_passed: int
    checks_total: int
    summary: dict[str, Any]
    findings: tuple[Finding, ...]

    def to_dict(self) -> dict[str, Any]:
        return {
            "repo_root": self.repo_root,
            "ok": self.ok,
            "checked_files": list(self.checked_files),
            "checks_passed": self.checks_passed,
            "checks_total": self.checks_total,
            "summary": self.summary,
            "findings": [f.to_dict() for f in self.findings],
        }


def status_macro_name(name: str) -> str:
    """Convert PascalCase status name to NOVA_LANG_<UPPER_SNAKE> macro name (matches sdk/csharp/generate.py)."""
    return "NOVA_LANG_" + re.sub(r"(?<!^)([A-Z])", r"_\1", name).upper()


def _parse_switch_return_map(body: str, case_re: re.Pattern[str], ret_re: re.Pattern[str]) -> tuple[dict[str, str], str | None]:
    """Parse a C++ switch block mapping one or more `case X:` labels (including fallthrough) to `return Y;`."""
    switch_idx = body.find("switch")
    if switch_idx == -1:
        raise ParityParseError("switch statement not found")
    brace_idx = body.find("{", switch_idx)
    if brace_idx == -1:
        raise ParityParseError("switch opening brace not found")
    switch_body, _ = _extract_balanced(body, brace_idx, "{", "}")

    mapping: dict[str, str] = {}
    default_ret: str | None = None
    pending_cases: list[str] = []
    pending_default = False

    token_re = re.compile(
        r"(?:\bcase\s+[A-Za-z_][A-Za-z0-9_]*(?:::[A-Za-z_][A-Za-z0-9_]*)*\s*:|\bdefault\s*:|\breturn\s+[^;]+;)"
    )
    for m in token_re.finditer(switch_body):
        tok = m.group(0).strip()
        if tok.startswith("case"):
            cm = case_re.search(tok)
            if not cm:
                raise ParityParseError(f"unrecognized case label: {tok!r}")
            pending_cases.append(cm.group(1))
        elif tok.startswith("default"):
            pending_default = True
        elif tok.startswith("return"):
            rm = ret_re.search(tok)
            if not rm:
                raise ParityParseError(f"unrecognized return expression: {tok!r}")
            ret_val = rm.group(1)
            for label in pending_cases:
                if label in mapping:
                    raise ParityParseError(f"duplicate switch case {label!r}")
                mapping[label] = ret_val
            if pending_default:
                default_ret = ret_val
            pending_cases.clear()
            pending_default = False

    return mapping, default_ret


def parse_language_cpp_switches(path: Path) -> dict[str, Any]:
    """Extract FromRuntime, ToRuntime, and HaloStatus switch tables from language.cpp."""
    raw = path.read_text(encoding="utf-8")
    code = _strip_c_style_comments_and_strings(raw, strip_strings=False)

    from_body = _extract_cpp_function_body(code, "FromRuntime")
    to_body = _extract_cpp_function_body(code, "ToRuntime")
    halo_body = _extract_cpp_function_body(code, "HaloStatus")
    if from_body is None or to_body is None or halo_body is None:
        raise ParityParseError(f"FromRuntime, ToRuntime, or HaloStatus not found in {path.name}")

    from_map, _ = _parse_switch_return_map(
        from_body,
        re.compile(r"\bStatus::([A-Za-z_][A-Za-z0-9_]*)\b"),
        re.compile(r"\breturn\s+(NOVA_LANG_[A-Z0-9_]+)\s*;"),
    )
    to_map, to_default = _parse_switch_return_map(
        to_body,
        re.compile(r"\b(NOVA_LANG_[A-Z0-9_]+)\b"),
        re.compile(r"\breturn\s+Status::([A-Za-z_][A-Za-z0-9_]*)\s*;"),
    )
    halo_map, _ = _parse_switch_return_map(
        halo_body,
        re.compile(r"\bhalo::Status::([A-Za-z_][A-Za-z0-9_]*)\b"),
        re.compile(r"\breturn\s+(NOVA_LANG_[A-Z0-9_]+)\s*;"),
    )
    return {
        "from_runtime": from_map,
        "to_runtime": to_map,
        "to_runtime_default": to_default,
        "halo_status": halo_map,
    }


def parse_csharp_generate_py(path: Path) -> dict[str, Any]:
    """Parse Halo status names, mismatchCodes dict, and status count guard from sdk/csharp/generate.py."""
    try:
        tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    except SyntaxError as exc:
        raise ParityParseError(f"Python syntax error in {path.name}: {exc}") from exc

    halo_statuses: list[str] | None = None
    mismatch_codes: dict[str, int] | None = None
    status_range_count: int | None = None

    for stmt in tree.body:
        if isinstance(stmt, ast.FunctionDef) and stmt.name == "check_halo":
            for node in ast.walk(stmt):
                if (
                    isinstance(node, ast.Assign)
                    and len(node.targets) == 1
                    and isinstance(node.targets[0], ast.Name)
                    and node.targets[0].id == "names"
                    and isinstance(node.value, ast.Constant)
                    and isinstance(node.value.value, str)
                ):
                    halo_statuses = node.value.value.split()
                if isinstance(node, ast.Compare) and len(node.ops) == 1 and isinstance(node.ops[0], ast.Eq):
                    left, right = node.left, node.comparators[0]
                    if (
                        isinstance(left, ast.Subscript)
                        and isinstance(left.slice, ast.Constant)
                        and left.slice.value == "mismatchCodes"
                        and isinstance(right, ast.Dict)
                    ):
                        parsed_mm: dict[str, int] = {}
                        for k_node, v_node in zip(right.keys, right.values):
                            if k_node is None:
                                raise ParityParseError("dict unpacking in mismatchCodes")
                            k = ast.literal_eval(k_node)
                            v = ast.literal_eval(v_node)
                            if k in parsed_mm:
                                raise ParityParseError(f"duplicate mismatchCodes key {k!r}")
                            parsed_mm[k] = v
                        mismatch_codes = parsed_mm

        if isinstance(stmt, ast.FunctionDef) and stmt.name == "generate":
            for node in ast.walk(stmt):
                if (
                    isinstance(node, ast.Call)
                    and isinstance(node.func, ast.Name)
                    and node.func.id == "range"
                    and len(node.args) == 1
                    and isinstance(node.args[0], ast.Constant)
                    and type(node.args[0].value) is int
                ):
                    status_range_count = node.args[0].value

    if halo_statuses is None or mismatch_codes is None or status_range_count is None:
        raise ParityParseError(
            f"could not extract halo_statuses/mismatchCodes/status_range_count from {path.name}"
        )
    return {
        "halo_statuses": halo_statuses,
        "mismatch_codes": mismatch_codes,
        "status_range_count": status_range_count,
    }


def parse_library_metadata_py(path: Path) -> dict[str, list[str]]:
    """Extract STATUS and MISMATCH lists from tools/binding_generator/library_metadata.py."""
    try:
        tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    except SyntaxError as exc:
        raise ParityParseError(f"Python syntax error in {path.name}: {exc}") from exc

    found: dict[str, list[str]] = {}
    for stmt in tree.body:
        if isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name):
            name = stmt.targets[0].id
            if name in ("STATUS", "MISMATCH"):
                val = ast.literal_eval(stmt.value)
                if not isinstance(val, (list, tuple)) or not all(isinstance(x, str) for x in val):
                    raise ParityParseError(f"{name} in {path.name} must be a list/tuple of strings")
                found[name] = list(val)
    missing = [k for k in ("STATUS", "MISMATCH") if k not in found]
    if missing:
        raise ParityParseError(f"missing {', '.join(missing)} in {path.name}")
    return found


def parse_ios_app_delegate_statuses(path: Path) -> dict[str, int]:
    """Extract `const int Status<Name> = <N>;` declarations from AppDelegate.cs."""
    code = _strip_c_style_comments_and_strings(path.read_text(encoding="utf-8"), strip_strings=True)
    consts: dict[str, int] = {}
    for m in re.finditer(r"\bconst\s+(?:int|uint)\s+Status([A-Z][A-Za-z0-9_]*)\s*=\s*(-?\d+)\s*;", code):
        name, val = m.group(1), int(m.group(2))
        if name in consts:
            raise ParityParseError(f"duplicate Status{name} constant in {path.name}")
        consts[name] = val
    return consts


def parse_android_activity_statuses(path: Path) -> dict[str, int | None]:
    """Follow Start's early failure return and the Stop pump's Pending branch."""
    code = _strip_c_style_comments_and_strings(path.read_text(encoding="utf-8"), strip_strings=True)
    pending = re.search(r"\bconst\s+int\s+Pending\s*=\s*(-?\d+)\s*;", code)
    stop_match = re.search(
        r"\bint\s+(\w+)\s*=\s*NovaAndroidStop\s*\(\s*\)\s*;\s*"
        r"_stopPending\s*=\s*\1\s*==\s*Pending\s*;\s*_stopPosted\s*=\s*false\s*;\s*"
        r"if\s*\(\s*_stopPending\s*\)\s*\{[^;]*_stopPosted\s*=\s*true\s*;\s*"
        r"\w+\.PostFrameCallback\s*\(\s*StopFrame\s*\)",
        code,
    )
    start_match = re.search(
        r"\bint\s+(\w+)\s*=\s*NovaAndroidStart\s*\([^;]*;\s*if\s*\(\s*\1\s*!=\s*(-?\d+)\s*\)"
        r"\s*\{\s*Fail\s*\([^;]*;\s*return\s*;\s*\}\s*_started\s*=\s*true\s*;",
        code,
        re.DOTALL,
    )
    return {
        "stop_pending_code": int(pending.group(1)) if stop_match and pending else None,
        "start_ok_code": int(start_match.group(2)) if start_match else None,
    }


def scan_cpp_dir_enum_refs(directory: Path, enum_name: str) -> tuple[list[str], set[str]]:
    """Scan all *.cpp files under directory (comments stripped) for `<enum_name>::<Ident>` refs."""
    scanned: list[str] = []
    refs: set[str] = set()
    pattern = re.compile(rf"\b{re.escape(enum_name)}::([A-Za-z_][A-Za-z0-9_]*)\b")
    for cpp in sorted(directory.rglob("*.cpp")):
        scanned.append(cpp.as_posix())
        cleaned = _strip_c_style_comments_and_strings(cpp.read_text(encoding="utf-8"), strip_strings=True)
        refs.update(pattern.findall(cleaned))
    return scanned, refs


def _check_runtime_status_abi_coverage(
    runtime_enums: dict[str, CppEnum],
    abi: dict[str, Any],
    gen_info: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (
        REQUIRED_FILES["runtime_hpp"],
        REQUIRED_FILES["abi_json"],
        REQUIRED_FILES["csharp_generate_py"],
    )
    rt_status = runtime_enums.get("Status")
    _check_cpp_enum_basics(
        rt_status,
        "Status",
        "runtime_status_abi_coverage",
        REQUIRED_FILES["runtime_hpp"],
        findings,
        require_first_zero_name="Ok",
    )
    abi_statuses = abi.get("statusCodes")
    if not isinstance(abi_statuses, dict) or not abi_statuses:
        findings.append(Finding("abi_status_codes_missing", "runtime_status_abi_coverage", files, "abi.json statusCodes missing"))
        return False

    if gen_info["status_range_count"] != len(abi_statuses):
        findings.append(
            Finding(
                "generate_status_count_drift",
                "runtime_status_abi_coverage",
                (REQUIRED_FILES["abi_json"], REQUIRED_FILES["csharp_generate_py"]),
                f"generate.py enforces range({gen_info['status_range_count']}), abi.json has {len(abi_statuses)} statusCodes",
            )
        )

    if rt_status is not None:
        missing = sorted(set(rt_status.names) - set(abi_statuses.keys()))
        if missing:
            findings.append(
                Finding(
                    "runtime_status_missing_in_abi",
                    "runtime_status_abi_coverage",
                    files,
                    f"runtime.hpp Status entries missing from abi.json: {missing}",
                )
            )
        if rt_status.as_dict().get("Ok") != abi_statuses.get("Ok"):
            findings.append(
                Finding(
                    "status_ok_value_drift",
                    "runtime_status_abi_coverage",
                    files,
                    f"runtime.hpp Status::Ok != abi.json statusCodes.Ok",
                )
            )
    return len(findings) == before


def _check_language_bridge_status_roundtrip(
    runtime_enums: dict[str, CppEnum],
    abi: dict[str, Any],
    switches: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (
        REQUIRED_FILES["runtime_hpp"],
        REQUIRED_FILES["language_cpp"],
        REQUIRED_FILES["abi_json"],
    )
    rt_status = runtime_enums.get("Status")
    abi_statuses = abi.get("statusCodes") if isinstance(abi.get("statusCodes"), dict) else {}
    if rt_status is None or not abi_statuses:
        return False

    valid_macros = {status_macro_name(name): name for name in abi_statuses}
    from_map: dict[str, str] = switches["from_runtime"]
    to_map: dict[str, str] = switches["to_runtime"]
    to_default: str | None = switches["to_runtime_default"]

    # Every runtime Status must be explicitly mapped in FromRuntime to its matching NOVA_LANG_* macro.
    for name in rt_status.names:
        expected_macro = status_macro_name(name)
        actual_macro = from_map.get(name)
        if actual_macro is None:
            findings.append(
                Finding(
                    "from_runtime_missing_case",
                    "language_bridge_status_roundtrip",
                    files,
                    f"language.cpp FromRuntime() missing case Status::{name}",
                )
            )
        elif actual_macro != expected_macro:
            findings.append(
                Finding(
                    "from_runtime_wrong_mapping",
                    "language_bridge_status_roundtrip",
                    files,
                    f"FromRuntime(Status::{name}) returns {actual_macro}, expected {expected_macro}",
                )
            )

    # Reject unknown status cases or unknown return macros in FromRuntime.
    extra_from = sorted(set(from_map.keys()) - set(rt_status.names))
    if extra_from:
        findings.append(
            Finding(
                "from_runtime_unknown_status",
                "language_bridge_status_roundtrip",
                files,
                f"FromRuntime() references unknown Status cases: {extra_from}",
            )
        )
    unknown_from_macros = sorted(set(from_map.values()) - set(valid_macros.keys()))
    if unknown_from_macros:
        findings.append(
            Finding(
                "from_runtime_unknown_macro",
                "language_bridge_status_roundtrip",
                files,
                f"FromRuntime() returns undefined NOVA_LANG_* macros: {unknown_from_macros}",
            )
        )

    # Check ToRuntime roundtrip and macro validity.
    unknown_to_macros = sorted(set(to_map.keys()) - set(valid_macros.keys()))
    if unknown_to_macros:
        findings.append(
            Finding(
                "to_runtime_unknown_macro",
                "language_bridge_status_roundtrip",
                files,
                f"ToRuntime() handles undefined NOVA_LANG_* macros: {unknown_to_macros}",
            )
        )
    unknown_to_statuses = sorted(set(to_map.values()) - set(rt_status.names))
    if unknown_to_statuses:
        findings.append(
            Finding(
                "to_runtime_unknown_status",
                "language_bridge_status_roundtrip",
                files,
                f"ToRuntime() returns undefined Status values: {unknown_to_statuses}",
            )
        )
    if to_default != "Failed":
        findings.append(
            Finding(
                "to_runtime_bad_default",
                "language_bridge_status_roundtrip",
                files,
                f"ToRuntime() default fallback must be Status::Failed, got {to_default!r}",
            )
        )

    for name in rt_status.names:
        macro = from_map.get(name)
        if macro is None:
            continue
        roundtripped = to_map.get(macro, to_default)
        if roundtripped != name:
            findings.append(
                Finding(
                    "status_roundtrip_mismatch",
                    "language_bridge_status_roundtrip",
                    files,
                    f"ToRuntime(FromRuntime(Status::{name})) == Status::{roundtripped} (expected Status::{name})",
                )
            )
    return len(findings) == before


def _check_metadata_halo_status_parity(
    metadata_enums: dict[str, CppEnum],
    switches: dict[str, Any],
    meta_py: dict[str, list[str]],
    gen_info: dict[str, Any],
    abi: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (
        REQUIRED_FILES["metadata_hpp"],
        REQUIRED_FILES["language_cpp"],
        REQUIRED_FILES["library_metadata_py"],
        REQUIRED_FILES["csharp_generate_py"],
        REQUIRED_FILES["abi_json"],
    )
    meta_status = metadata_enums.get("Status")
    _check_cpp_enum_basics(
        meta_status,
        "Status",
        "metadata_halo_status_parity",
        REQUIRED_FILES["metadata_hpp"],
        findings,
        require_first_zero_name="Ok",
    )
    if meta_status is None:
        return False

    cpp_names = list(meta_status.names)
    if meta_py["STATUS"] != cpp_names:
        findings.append(
            Finding(
                "metadata_py_status_drift",
                "metadata_halo_status_parity",
                (REQUIRED_FILES["metadata_hpp"], REQUIRED_FILES["library_metadata_py"]),
                f"library_metadata.py STATUS {meta_py['STATUS']} != metadata.hpp Status {cpp_names}",
            )
        )
    if gen_info["halo_statuses"] != cpp_names:
        findings.append(
            Finding(
                "generate_py_halo_status_drift",
                "metadata_halo_status_parity",
                (REQUIRED_FILES["metadata_hpp"], REQUIRED_FILES["csharp_generate_py"]),
                f"sdk/csharp/generate.py check_halo names {gen_info['halo_statuses']} != metadata.hpp Status {cpp_names}",
            )
        )

    abi_statuses = abi.get("statusCodes") if isinstance(abi.get("statusCodes"), dict) else {}
    missing_in_abi = sorted(set(cpp_names) - set(abi_statuses.keys()))
    if missing_in_abi:
        findings.append(
            Finding(
                "metadata_status_missing_in_abi",
                "metadata_halo_status_parity",
                (REQUIRED_FILES["metadata_hpp"], REQUIRED_FILES["abi_json"]),
                f"metadata.hpp Status entries missing from abi.json statusCodes: {missing_in_abi}",
            )
        )

    halo_map: dict[str, str] = switches["halo_status"]
    for name in cpp_names:
        expected_macro = status_macro_name(name)
        actual_macro = halo_map.get(name)
        if actual_macro is None:
            findings.append(
                Finding(
                    "halo_status_missing_case",
                    "metadata_halo_status_parity",
                    (REQUIRED_FILES["metadata_hpp"], REQUIRED_FILES["language_cpp"]),
                    f"language.cpp HaloStatus() missing case halo::Status::{name}",
                )
            )
        elif actual_macro != expected_macro:
            findings.append(
                Finding(
                    "halo_status_wrong_mapping",
                    "metadata_halo_status_parity",
                    (REQUIRED_FILES["metadata_hpp"], REQUIRED_FILES["language_cpp"]),
                    f"HaloStatus(halo::Status::{name}) returns {actual_macro}, expected {expected_macro}",
                )
            )

    extra_halo = sorted(set(halo_map.keys()) - set(cpp_names))
    if extra_halo:
        findings.append(
            Finding(
                "halo_status_unknown_case",
                "metadata_halo_status_parity",
                (REQUIRED_FILES["metadata_hpp"], REQUIRED_FILES["language_cpp"]),
                f"HaloStatus() handles unknown halo::Status cases: {extra_halo}",
            )
        )

    return len(findings) == before


def _check_metadata_mismatch_parity(
    metadata_enums: dict[str, CppEnum],
    meta_py: dict[str, list[str]],
    gen_info: dict[str, Any],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    mm_enum = metadata_enums.get("Mismatch")
    _check_cpp_enum_basics(
        mm_enum,
        "Mismatch",
        "metadata_mismatch_parity",
        REQUIRED_FILES["metadata_hpp"],
        findings,
        require_first_zero_name="None",
    )
    if mm_enum is None:
        return False

    cpp_map = mm_enum.as_dict()
    py_meta_map = {name: idx for idx, name in enumerate(meta_py["MISMATCH"])}
    if py_meta_map != cpp_map:
        findings.append(
            Finding(
                "metadata_py_mismatch_drift",
                "metadata_mismatch_parity",
                (REQUIRED_FILES["metadata_hpp"], REQUIRED_FILES["library_metadata_py"]),
                f"library_metadata.py MISMATCH {py_meta_map} != metadata.hpp Mismatch {cpp_map}",
            )
        )
    if gen_info["mismatch_codes"] != cpp_map:
        findings.append(
            Finding(
                "generate_py_mismatch_drift",
                "metadata_mismatch_parity",
                (REQUIRED_FILES["metadata_hpp"], REQUIRED_FILES["csharp_generate_py"]),
                f"sdk/csharp/generate.py mismatchCodes {gen_info['mismatch_codes']} != metadata.hpp Mismatch {cpp_map}",
            )
        )
    return len(findings) == before


def _check_csharp_status_binding_parity(
    runtime_enums: dict[str, CppEnum],
    abi: dict[str, Any],
    cs_info: dict[str, Any],
    ios_consts: dict[str, int],
    android_checks: dict[str, int | None],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    abi_statuses = abi.get("statusCodes") if isinstance(abi.get("statusCodes"), dict) else {}
    unknown_cs = sorted(set(cs_info["status_refs"]) - set(abi_statuses.keys()))
    if unknown_cs:
        findings.append(
            Finding(
                "csharp_unknown_lang_status",
                "csharp_status_binding_parity",
                (REQUIRED_FILES["csharp_wrapper"], REQUIRED_FILES["abi_json"]),
                f"Nova.Language.cs references undefined NovaLangStatus values: {unknown_cs}",
            )
        )

    rt_status = runtime_enums.get("Status")
    if rt_status is None:
        return False
    rt_map = rt_status.as_dict()

    if not ios_consts:
        findings.append(
            Finding(
                "ios_status_constants_missing",
                "csharp_status_binding_parity",
                (REQUIRED_FILES["ios_app_delegate_cs"], REQUIRED_FILES["runtime_hpp"]),
                "no Status* numeric constants found in AppDelegate.cs",
            )
        )
    for name, val in sorted(ios_consts.items()):
        if name not in rt_map:
            findings.append(
                Finding(
                    "ios_unknown_runtime_status",
                    "csharp_status_binding_parity",
                    (REQUIRED_FILES["ios_app_delegate_cs"], REQUIRED_FILES["runtime_hpp"]),
                    f"AppDelegate.cs defines Status{name}={val}, which does not exist in runtime.hpp Status",
                )
            )
        elif rt_map[name] != val:
            findings.append(
                Finding(
                    "ios_status_numeric_drift",
                    "csharp_status_binding_parity",
                    (REQUIRED_FILES["ios_app_delegate_cs"], REQUIRED_FILES["runtime_hpp"]),
                    f"AppDelegate.cs Status{name}={val} != runtime.hpp Status::{name} ({rt_map[name]})",
                )
            )

    if android_checks["start_ok_code"] is None:
        findings.append(
            Finding(
                "android_start_status_check_missing",
                "csharp_status_binding_parity",
                (REQUIRED_FILES["android_main_activity_cs"], REQUIRED_FILES["runtime_hpp"]),
                "MainActivity.cs missing NovaAndroidStart failure guard before marking started",
            )
        )
    elif android_checks["start_ok_code"] != rt_map.get("Ok"):
        findings.append(
            Finding(
                "android_start_ok_drift",
                "csharp_status_binding_parity",
                (REQUIRED_FILES["android_main_activity_cs"], REQUIRED_FILES["runtime_hpp"]),
                f"MainActivity.cs uses NovaAndroidStart success code {android_checks['start_ok_code']}, expected Status::Ok ({rt_map.get('Ok')})",
            )
        )

    if android_checks["stop_pending_code"] is None:
        findings.append(
            Finding(
                "android_stop_pending_check_missing",
                "csharp_status_binding_parity",
                (REQUIRED_FILES["android_main_activity_cs"], REQUIRED_FILES["runtime_hpp"]),
                "MainActivity.cs missing Pending check or frame retry for NovaAndroidStop",
            )
        )
    elif android_checks["stop_pending_code"] != rt_map.get("Pending"):
        findings.append(
            Finding(
                "android_stop_pending_drift",
                "csharp_status_binding_parity",
                (REQUIRED_FILES["android_main_activity_cs"], REQUIRED_FILES["runtime_hpp"]),
                f"MainActivity.cs checks NovaAndroidStop()=={android_checks['stop_pending_code']}, expected Status::Pending ({rt_map.get('Pending')})",
            )
        )
    return len(findings) == before


def _check_resources_fault_integrity(
    res_enums: dict[str, CppEnum],
    findings: list[Finding],
) -> bool:
    return _check_cpp_enum_basics(
        res_enums.get("Fault"),
        "Fault",
        "resources_fault_integrity",
        REQUIRED_FILES["resources_hpp"],
        findings,
        require_first_zero_name="None",
    )


def _check_resources_fault_source_coverage(
    res_enums: dict[str, CppEnum],
    fault_refs: set[str],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (REQUIRED_FILES["resources_hpp"], REQUIRED_DIRS["resources_src_dir"])
    fault_enum = res_enums.get("Fault")
    if fault_enum is None:
        return False

    declared = set(fault_enum.names)
    unknown = sorted(fault_refs - declared)
    if unknown:
        findings.append(
            Finding(
                "fault_undefined_reference",
                "resources_fault_source_coverage",
                files,
                f"engine/asset/library/src references undefined Fault enumerators: {unknown}",
            )
        )
    uncovered = sorted(declared - fault_refs)
    if uncovered:
        findings.append(
            Finding(
                "fault_unreferenced_enumerator",
                "resources_fault_source_coverage",
                files,
                f"resources.hpp Fault enumerators never referenced in engine/asset/library/src: {uncovered}",
            )
        )
    return len(findings) == before


def _check_runtime_failure_point_coverage(
    runtime_enums: dict[str, CppEnum],
    fp_refs: set[str],
    findings: list[Finding],
) -> bool:
    before = len(findings)
    files = (REQUIRED_FILES["runtime_hpp"], REQUIRED_DIRS["runtime_src_dir"])
    fp_enum = runtime_enums.get("FailurePoint")
    _check_cpp_enum_basics(
        fp_enum,
        "FailurePoint",
        "runtime_failure_point_coverage",
        REQUIRED_FILES["runtime_hpp"],
        findings,
        require_first_zero_name="None",
    )
    if fp_enum is None:
        return False

    declared = set(fp_enum.names)
    unknown = sorted(fp_refs - declared)
    if unknown:
        findings.append(
            Finding(
                "failure_point_undefined_reference",
                "runtime_failure_point_coverage",
                files,
                f"engine/library/src references undefined FailurePoint enumerators: {unknown}",
            )
        )
    uncovered = sorted(declared - fp_refs)
    if uncovered:
        findings.append(
            Finding(
                "failure_point_unreferenced_enumerator",
                "runtime_failure_point_coverage",
                files,
                f"runtime.hpp FailurePoint enumerators never referenced in engine/library/src: {uncovered}",
            )
        )
    return len(findings) == before


def verify_fault_coverage(repo_root: Path) -> FaultCoverageReport:
    """Run all Status & Fault coverage and mapping parity checks against repo_root."""
    root = Path(repo_root).resolve()
    checked_files = tuple(REQUIRED_FILES.values()) + tuple(REQUIRED_DIRS.values())
    findings: list[Finding] = []
    total_checks = 8

    for rel in REQUIRED_FILES.values():
        if not (root / rel).is_file():
            findings.append(Finding("missing_file", "inputs", (rel,), f"required file not found: {rel}"))
    for rel in REQUIRED_DIRS.values():
        if not (root / rel).is_dir():
            findings.append(Finding("missing_dir", "inputs", (rel,), f"required directory not found: {rel}"))
    if findings:
        return FaultCoverageReport(
            repo_root=root.as_posix(),
            ok=False,
            checked_files=checked_files,
            checks_passed=0,
            checks_total=total_checks,
            summary={},
            findings=tuple(findings),
        )

    parsed: dict[str, Any] = {}
    loaders = (
        ("runtime", REQUIRED_FILES["runtime_hpp"], parse_cpp_header),
        ("resources", REQUIRED_FILES["resources_hpp"], parse_cpp_header),
        ("metadata", REQUIRED_FILES["metadata_hpp"], parse_cpp_header),
        ("switches", REQUIRED_FILES["language_cpp"], parse_language_cpp_switches),
        ("abi", REQUIRED_FILES["abi_json"], parse_abi_json),
        ("cs_info", REQUIRED_FILES["csharp_wrapper"], parse_csharp_language),
        ("ios_consts", REQUIRED_FILES["ios_app_delegate_cs"], parse_ios_app_delegate_statuses),
        ("android_checks", REQUIRED_FILES["android_main_activity_cs"], parse_android_activity_statuses),
        ("gen_info", REQUIRED_FILES["csharp_generate_py"], parse_csharp_generate_py),
        ("meta_py", REQUIRED_FILES["library_metadata_py"], parse_library_metadata_py),
    )
    for key, rel, fn in loaders:
        try:
            parsed[key] = fn(root / rel)
        except (OSError, ParityParseError) as exc:
            findings.append(Finding("parse_error", "inputs", (rel,), str(exc)))

    if findings:
        return FaultCoverageReport(
            repo_root=root.as_posix(),
            ok=False,
            checked_files=checked_files,
            checks_passed=0,
            checks_total=total_checks,
            summary={},
            findings=tuple(findings),
        )

    runtime_enums, _ = parsed["runtime"]
    resources_enums, _ = parsed["resources"]
    metadata_enums, _ = parsed["metadata"]
    switches = parsed["switches"]
    abi = parsed["abi"]
    cs_info = parsed["cs_info"]
    ios_consts = parsed["ios_consts"]
    android_checks = parsed["android_checks"]
    gen_info = parsed["gen_info"]
    meta_py = parsed["meta_py"]

    res_cpp_files, fault_refs = scan_cpp_dir_enum_refs(root / REQUIRED_DIRS["resources_src_dir"], "Fault")
    rt_cpp_files, fp_refs = scan_cpp_dir_enum_refs(root / REQUIRED_DIRS["runtime_src_dir"], "FailurePoint")

    results = [
        _check_runtime_status_abi_coverage(runtime_enums, abi, gen_info, findings),
        _check_language_bridge_status_roundtrip(runtime_enums, abi, switches, findings),
        _check_metadata_halo_status_parity(metadata_enums, switches, meta_py, gen_info, abi, findings),
        _check_metadata_mismatch_parity(metadata_enums, meta_py, gen_info, findings),
        _check_csharp_status_binding_parity(runtime_enums, abi, cs_info, ios_consts, android_checks, findings),
        _check_resources_fault_integrity(resources_enums, findings),
        _check_resources_fault_source_coverage(resources_enums, fault_refs, findings),
        _check_runtime_failure_point_coverage(runtime_enums, fp_refs, findings),
    ]

    rt_status = runtime_enums.get("Status")
    meta_status = metadata_enums.get("Status")
    mm_enum = metadata_enums.get("Mismatch")
    fault_enum = resources_enums.get("Fault")
    fp_enum = runtime_enums.get("FailurePoint")

    summary: dict[str, Any] = {
        "runtimeStatuses": rt_status.as_dict() if rt_status else {},
        "abiStatuses": abi.get("statusCodes", {}),
        "metadataStatuses": meta_status.as_dict() if meta_status else {},
        "metadataMismatches": mm_enum.as_dict() if mm_enum else {},
        "iosStatusConstants": ios_consts,
        "androidStatusChecks": android_checks,
        "faultDeclaredCount": len(fault_enum.entries) if fault_enum else 0,
        "faultCoveredCount": len(fault_refs & set(fault_enum.names)) if fault_enum else 0,
        "resourcesCppFilesScanned": len(res_cpp_files),
        "failurePointDeclaredCount": len(fp_enum.entries) if fp_enum else 0,
        "failurePointCoveredCount": len(fp_refs & set(fp_enum.names)) if fp_enum else 0,
        "runtimeCppFilesScanned": len(rt_cpp_files),
    }

    checks_passed = sum(1 for ok in results if ok)
    return FaultCoverageReport(
        repo_root=root.as_posix(),
        ok=(len(findings) == 0),
        checked_files=checked_files,
        checks_passed=checks_passed,
        checks_total=total_checks,
        summary=summary,
        findings=tuple(findings),
    )


def _format_human(report: FaultCoverageReport) -> str:
    lines = [
        f"Status & Fault Coverage Audit: {'PASS' if report.ok else 'FAIL'} "
        f"({report.checks_passed}/{report.checks_total} checks passed)",
        f"Repo root: {report.repo_root}",
    ]
    if report.summary:
        s = report.summary
        lines.append(
            f"Summary: runtimeStatus={len(s.get('runtimeStatuses', {}))}, "
            f"abiStatus={len(s.get('abiStatuses', {}))}, "
            f"metadataStatus={len(s.get('metadataStatuses', {}))}, "
            f"mismatch={len(s.get('metadataMismatches', {}))}, "
            f"faultCoverage={s.get('faultCoveredCount')}/{s.get('faultDeclaredCount')} "
            f"({s.get('resourcesCppFilesScanned')} files), "
            f"failurePointCoverage={s.get('failurePointCoveredCount')}/{s.get('failurePointDeclaredCount')} "
            f"({s.get('runtimeCppFilesScanned')} files)"
        )
    if report.findings:
        lines.append(f"Findings ({len(report.findings)}):")
        for f in report.findings:
            files = ", ".join(f.files)
            lines.append(f"  - [{f.check}:{f.code}] ({files}) {f.message}")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Audit Status, FailurePoint, Mismatch, and Fault enum parity/coverage across C++, C#, and Python tools."
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Path to NovaEngine repository root (default: auto-detected).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Emit deterministic JSON report.",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress output on success (exit code still indicates pass/fail).",
    )
    args = parser.parse_args(argv)
    report = verify_fault_coverage(args.repo_root)
    if args.json:
        print(json.dumps(report.to_dict(), indent=2, sort_keys=True))
    elif not (args.quiet and report.ok):
        print(_format_human(report))
    return 0 if report.ok else 1


if __name__ == "__main__":
    sys.exit(main())
