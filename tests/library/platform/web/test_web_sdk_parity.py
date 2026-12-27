"""Unit, negative-mutation, path-safety, and live-repo tests for check_web_sdk_parity.py."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

_HERE = Path(__file__).resolve().parent
_REPO_ROOT = _HERE.parents[3]
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_web_sdk_parity as parity

_CLONED_FILES = (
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
    "probes/library_managed/web/Program.cs",
    "probes/library_managed/web/wwwroot/main.js",
    "tests/library/managed/web/run_web.py",
    "sdk/csharp/abi.json",
)


def _clone_audited_tree(dest: Path) -> Path:
    for rel in _CLONED_FILES:
        src = _REPO_ROOT / rel
        if src.is_file():
            target = dest / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, target)
    return dest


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


def _wasm_section(sec_id: int, body: bytes) -> bytes:
    return bytes([sec_id]) + _uleb128(len(body)) + body


def _make_wasm(*, imports: list[tuple[str, str]] = (), exports: list[str] = ()) -> bytes:
    out = bytearray(b"\x00asm\x01\x00\x00\x00")
    if imports:
        body = bytearray(_uleb128(len(imports)))
        for mod, field in imports:
            body.extend(_wasm_str(mod))
            body.extend(_wasm_str(field))
            body.append(0x00)
            body.extend(_uleb128(0))
        out.extend(_wasm_section(2, bytes(body)))
    if exports:
        body = bytearray(_uleb128(len(exports)))
        for idx, name in enumerate(exports):
            body.extend(_wasm_str(name))
            body.append(0x00)
            body.extend(_uleb128(idx))
        out.extend(_wasm_section(7, bytes(body)))
    return bytes(out)


def _make_synthetic_frozen_b3(root: Path, *, shipping_leak: bool = False) -> tuple[Path, str]:
    """Create a synthetic desktop-w2-b3 frozen Web matrix + 4 zip archives."""
    pkg_dir = root / "packages"
    pkg_dir.mkdir(parents=True)
    builds: dict[str, dict] = {}
    archives: dict[str, dict] = {}

    for key in parity.FROZEN_WEB_KEYS:
        _, profile, lang = key.split("/")
        prof_tok = "dev" if profile == "development" else "ship"
        zname = key.replace("/", "-") + ".zip"
        zpath = pkg_dir / zname
        members: dict[str, bytes] = {
            "app/bootstrap.js": f'export async function load() {{ return {{ language: "{lang}", profile: "{prof_tok}" }}; }}\n'.encode("utf-8"),
            "app/index.html": b"<!doctype html><html></html>\n",
            "app/main.js": b"export {};\n",
        }
        want_observe = profile == "development" or shipping_leak
        imports = [("env", "NovaWebObserve"), ("env", "NovaWebEndObservation")] if want_observe else [("env", "NovaGlSync")]
        if lang == "native":
            members["app/nova.wasm"] = _make_wasm(imports=imports, exports=list(parity.CANONICAL_WEB_EXPORTS))
            members["app/nova.js"] = (
                b"globalThis.novaInspect = () => null;\n" if want_observe else b"export default function() {}\n"
            )
        else:
            members["app/_framework/dotnet.native.abc123.wasm"] = _make_wasm(imports=imports, exports=[])
            members["app/_framework/dotnet.native.abc123.js"] = (
                b"globalThis.novaInspect = () => null;\n" if want_observe else b"export default function() {}\n"
            )
            members["app/_framework/dotnet.js"] = b"export const dotnet = {};\n"

        with zipfile.ZipFile(zpath, "w") as zf:
            for mname, data in sorted(members.items()):
                zf.writestr(mname, data)

        zbytes = zpath.read_bytes()
        builds[key] = {
            "target": "web",
            "profile": profile,
            "language": lang,
            "files": {k[4:]: hashlib.sha256(v).hexdigest() for k, v in members.items()},
        }
        archives[key] = {
            "file": zname,
            "size": len(zbytes),
            "sha256": hashlib.sha256(zbytes).hexdigest(),
        }

    matrix_bytes = (json.dumps({"builds": builds, "archives": archives}, sort_keys=True) + "\n").encode("utf-8")
    (root / "matrix.json").write_bytes(matrix_bytes)
    return root, hashlib.sha256(matrix_bytes).hexdigest()


class LiveRepoWebSdkParityTests(unittest.TestCase):
    def test_live_repo_passes_with_zero_findings(self):
        frozen = parity.DEFAULT_FROZEN_B3_DIR if parity.DEFAULT_FROZEN_B3_DIR.is_dir() else None
        report = parity.audit_web_sdk_parity(_REPO_ROOT, frozen_b3_dir=frozen)
        self.assertEqual(report["schema"], parity.SCHEMA)
        self.assertEqual(report["status"], "PASSED", report["findings"])
        self.assertEqual(report["findingCount"], 0)
        self.assertEqual(report["findings"], [])
        if frozen is not None:
            self.assertEqual(report["checks"]["frozen_b3_crosscheck"]["status"], "PASSED")
            self.assertEqual(report["frozenB3"]["variantsChecked"], 4)
        else:
            self.assertEqual(report["checks"]["frozen_b3_crosscheck"]["status"], "SKIPPED")

    def test_cli_live_scan_json_and_exclusive_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            out_file = Path(tmp) / "parity.json"
            rc = parity.main(["--repo-root", str(_REPO_ROOT), "--json", "--out", str(out_file)])
            self.assertEqual(rc, 0)
            doc = json.loads(out_file.read_text(encoding="utf-8"))
            self.assertEqual(doc["status"], "PASSED")
            self.assertEqual(doc["findingCount"], 0)
            # Refuses to overwrite existing --out
            rc_dup = parity.main(["--repo-root", str(_REPO_ROOT), "--out", str(out_file)])
            self.assertEqual(rc_dup, 2)


class NegativeMutationWebSdkParityTests(unittest.TestCase):
    def _mutate_and_expect_rule(self, rel: str, old: str, new: str, expected_rule: str) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            clone = _clone_audited_tree(Path(tmp))
            # Baseline clone passes cleanly
            base_rep = parity.audit_web_sdk_parity(clone, frozen_b3_dir=None)
            self.assertEqual(base_rep["status"], "PASSED", base_rep["findings"])

            target = clone / rel
            orig_text = target.read_text(encoding="utf-8")
            self.assertIn(old, orig_text, f"test setup error: {old!r} not in {rel}")
            target.write_text(orig_text.replace(old, new, 1), encoding="utf-8")

            bad_rep = parity.audit_web_sdk_parity(clone, frozen_b3_dir=None)
            self.assertEqual(bad_rep["status"], "FAILED", f"expected {expected_rule} for {rel}")
            rules = {f["ruleId"] for f in bad_rep["findings"]}
            self.assertIn(expected_rule, rules, f"expected {expected_rule}, got {rules}")

            # Restore -> passes again
            target.write_text(orig_text, encoding="utf-8")
            self.assertEqual(parity.audit_web_sdk_parity(clone, frozen_b3_dir=None)["status"], "PASSED")

    def test_wasm_export_and_archive_parity_mutations_caught(self):
        self._mutate_and_expect_rule(
            "templates/library/web/CMakeLists.txt",
            "_NovaWebStart,_NovaWebState,_NovaWebInput,_NovaWebTick,_NovaWebStop",
            "_NovaWebStart,_NovaWebState,_NovaWebInput,_NovaWebTick",
            "CMAKE_EXPORTED_FUNCTIONS_DRIFT",
        )
        self._mutate_and_expect_rule(
            "engine/modules/managed/web/Browser.cs",
            "[DynamicDependency(nameof(NovaWebOpacity))]",
            "// removed opacity retention",
            "BROWSER_CS_MISSING_OPACITY_RETENTION",
        )
        self._mutate_and_expect_rule(
            "engine/modules/managed/web/opacity.cpp",
            "return NOVA_LANG_INCOMPATIBLE;",
            "std::abort(); return NOVA_LANG_INCOMPATIBLE;",
            "OPACITY_CPP_STL_LEAK",
        )
        self._mutate_and_expect_rule(
            "engine/modules/managed/web/NovaBrowser.csproj",
            "sdk/libnova_runtime.a",
            "sdk/libnova_trace.a",
            "CSPROJ_ARCHIVE_PARITY_DRIFT",
        )
        self._mutate_and_expect_rule(
            "templates/library/web/native.js",
            "app._NovaWebStart(0, width, height)",
            "app._NovaWebStart(1, width, height)",
            "NATIVE_JS_START_NULL_ENTRY",
        )
        self._mutate_and_expect_rule(
            "tools/project_builder/nova_builder/platform_web.py",
            'name.startswith("mono_wasm_")',
            'name.startswith("something_else_")',
            "BUILDER_LINK_MISSING_MONO_GUARD",
        )

    def test_shipping_dev_stripping_mutations_caught(self):
        self._mutate_and_expect_rule(
            "shells/web/library/host.cpp",
            'extern "C" int NovaWebStop() noexcept {',
            'extern "C" int NovaWebStop() noexcept { /* novaInspect leaked */',
            "HOST_UNGUARDED_DEV_SYMBOL",
        )
        self._mutate_and_expect_rule(
            "templates/library/web/CMakeLists.txt",
            "set(NOVA_GRAPHICS_TRACE OFF)",
            "set(NOVA_GRAPHICS_TRACE ON)",
            "CMAKE_DEV_FEATURE_NOT_DISABLED",
        )
        self._mutate_and_expect_rule(
            "engine/modules/managed/web/NovaBrowser.csproj",
            "<WasmNativeDebugSymbols>false</WasmNativeDebugSymbols>",
            "<WasmNativeDebugSymbols>true</WasmNativeDebugSymbols>",
            "CSPROJ_SHIPPING_PROP_DRIFT",
        )
        self._mutate_and_expect_rule(
            "engine/modules/managed/web/bootstrap.js",
            'language: "managed",',
            'language: "managed", // novaInspect',
            "SHELL_TEMPLATE_DEV_LEAK",
        )

    def test_state_flags_and_memory_growth_guard_mutations_caught(self):
        self._mutate_and_expect_rule(
            "templates/library/web/main.js",
            "const focus = 1, visible = 2, lost = 4, sized = 8, cancel = 16;",
            "const focus = 1, visible = 2, lost = 4, sized = 8, cancel = 32;",
            "JS_STATE_FLAG_DRIFT",
        )
        self._mutate_and_expect_rule(
            "templates/library/web/CMakeLists.txt",
            "-sALLOW_MEMORY_GROWTH=1",
            "-sALLOW_MEMORY_GROWTH=0",
            "CMAKE_MISSING_ALLOW_MEMORY_GROWTH",
        )
        self._mutate_and_expect_rule(
            "templates/library/web/main.js",
            "if (closing) return;",
            "if (closing) return; const stale = Module.HEAPU8;",
            "JS_RAW_WASM_HEAP_VIEW",
        )
        self._mutate_and_expect_rule(
            "probes/library_managed/web/wwwroot/main.js",
            "old.byteLength === 0 && live.buffer !== old.buffer",
            "live.byteLength > 0",
            "LBPORT02_STALE_VIEW_CHECK_MISSING",
        )
        self._mutate_and_expect_rule(
            "tests/library/managed/web/run_web.py",
            "before % 65536 == after % 65536 == 0",
            "before >= 0",
            "LBPORT02_VALIDATOR_GROWTH_GUARD_MISSING",
        )

    def test_synthetic_frozen_b3_positive_negative_and_symlink_safety(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            clone = _clone_audited_tree(root / "repo")

            # Clean synthetic frozen b3 passes
            b3_ok, pin_ok = _make_synthetic_frozen_b3(root / "b3_ok", shipping_leak=False)
            rep_ok = parity.audit_web_sdk_parity(clone, frozen_b3_dir=b3_ok, frozen_b3_pin=pin_ok, require_frozen_b3=True)
            self.assertEqual(rep_ok["status"], "PASSED", rep_ok["findings"])
            self.assertEqual(rep_ok["frozenB3"]["variantsChecked"], 4)

            # Wrong pin rejected
            rep_bad_pin = parity.audit_web_sdk_parity(clone, frozen_b3_dir=b3_ok, frozen_b3_pin="0" * 64, require_frozen_b3=True)
            self.assertEqual(rep_bad_pin["status"], "FAILED")
            self.assertIn("FROZEN_B3_MATRIX_PIN_MISMATCH", {f["ruleId"] for f in rep_bad_pin["findings"]})

            # Shipping archive leaking NovaWebObserve / novaInspect rejected
            b3_leak, pin_leak = _make_synthetic_frozen_b3(root / "b3_leak", shipping_leak=True)
            rep_leak = parity.audit_web_sdk_parity(clone, frozen_b3_dir=b3_leak, frozen_b3_pin=pin_leak, require_frozen_b3=True)
            self.assertEqual(rep_leak["status"], "FAILED")
            rules = {f["ruleId"] for f in rep_leak["findings"]}
            self.assertIn("FROZEN_B3_SHIPPING_WASM_DEV_IMPORT", rules)
            self.assertIn("FROZEN_B3_SHIPPING_JS_DEV_TOKEN", rules)

            # Duplicate JSON key in abi.json rejected fail-closed
            (clone / "sdk/csharp/abi.json").write_text('{"abiVersion":1,"abiVersion":1}\n', encoding="utf-8")
            with self.assertRaises(parity.ParityInputError):
                parity.audit_web_sdk_parity(clone, frozen_b3_dir=None)

            # Pre-.resolve() symlink rejection in CLI
            orig_lstat = Path.lstat

            def fake_symlink(self: Path):
                if self.name == "sym_repo":
                    return os.stat_result((stat.S_IFLNK | 0o777, 0, 0, 1, 0, 0, 0, 0, 0, 0))
                return orig_lstat(self)

            with mock.patch.object(Path, "lstat", fake_symlink):
                rc = parity.main(["--repo-root", str(root / "sym_repo"), "--skip-frozen-b3"])
                self.assertEqual(rc, 2)

            # Real Windows NTFS junction rejected before resolve
            if os.name == "nt":
                junction = root / "junc_repo"
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction), str(_REPO_ROOT)],
                    capture_output=True, text=True, check=False,
                )
                if mk.returncode == 0:
                    try:
                        self.assertEqual(parity.main(["--repo-root", str(junction), "--skip-frozen-b3"]), 2)
                    finally:
                        subprocess.run(["cmd", "/c", "rmdir", str(junction)], capture_output=True, text=True, check=False)


if __name__ == "__main__":
    unittest.main()
