"""Offline contract & negative tests for LBPORT-02 Web-managed runtime/WASM/GC/diagnostic boundary.

Audits the real repository managed-Web surface (`engine/modules/managed/web/`,
`shells/web/library/host.cpp`, `tests/library/language/web/`,
`tests/library/managed/web/`, `tests/library/managed/desktop/`, and SPEC-010
evidence tables) completely offline. LBPORT-02 requires an independent mobile
run of the desktop artifact. Desktop replay cannot certify the mobile run.
"""
from __future__ import annotations

import copy
import hashlib
import importlib.util
import json
from pathlib import Path, PureWindowsPath
import re
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

_HERE = Path(__file__).resolve().parent
_REPO_ROOT = _HERE.parents[3]
_MANAGED_WEB_DIR = _REPO_ROOT / "engine/modules/managed/web"
_PROBE_WEB_DIR = _REPO_ROOT / "probes/library_managed/web"
_WEB_HOST_CPP = _REPO_ROOT / "shells/web/library/host.cpp"
_ABI_JSON = _REPO_ROOT / "sdk/csharp/abi.json"
_CHECK_EVIDENCE_PY = _REPO_ROOT / "scripts/library/check_lib_evidence.py"


def _load_module(mod_name: str, path: Path):
    spec = importlib.util.spec_from_file_location(mod_name, path)
    if spec is None or spec.loader is None:
        raise ImportError(f"cannot load module {mod_name} from {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[mod_name] = module
    spec.loader.exec_module(module)
    return module


render_check = _load_module("_nova_lang_web_render_check", _HERE / "render/check.py")
signatures = _load_module("_nova_lang_web_signatures", _HERE / "signatures.py")
lang_web_verify = _load_module("_nova_lang_web_verify", _HERE / "verify.py")
managed_run_web = _load_module("_nova_managed_web_run_web", _REPO_ROOT / "tests/library/managed/web/run_web.py")
check_desktop = _load_module("_nova_managed_desktop_check", _REPO_ROOT / "tests/library/managed/desktop/check_desktop.py")
evidence = _load_module("_nova_lbport02_evidence", _CHECK_EVIDENCE_PY)


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: dict) -> str:
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return _sha256_bytes(raw)


def _sample_preflight_output(build_id: str, lines: tuple[int, int, int] = (42, 77, 118)) -> str:
    """Build a valid 9-mode tests/library/language/web/verify.py transcript."""
    scenarios = ((0, 0), (1, 4), (0, 0), (2, 12), (0, 0), (3, 14), (0, 0), (4, 14), (0, 0))
    out = [
        "BROWSER rejected=202 recovered=202",
        f"BROWSER abi=202 build={build_id}",
    ]
    gen = 0
    line_iter = iter(lines)
    for mode, status in scenarios:
        out.append("GAME runtime=10.0.14 arch=Wasm")
        if mode != 1:
            gen += 1
            entered = int(mode != 2)
            if mode == 0:
                out.append("GAME frame=1 vectors=22 utf8=9 opacity=0.25")
            else:
                phase = "start" if mode == 2 else "frame"
                reason = "vector-22" if mode == 4 else "injected"
                src_line = next(line_iter)
                out.append(
                    f"GAME exception={phase} type=InvalidOperationException context={reason} "
                    f"build={build_id} id=1 generation={gen} registration={gen} "
                    f"frameId={entered} line={src_line}"
                )
            out.append(f"GAME delivered={entered} settled=1 cancelled={1 - entered}")
            out.append("GAME stop=1")
            out.append(f"WEB slot=1 generation={gen} status={status} frames={entered} closed=1")
        out.append(f"RESULT mode={mode} code={status}")
    out.append("NovaWebPreflight OK")
    return "\n".join(out) + "\n"


def _sample_render_lines(build_id: str, delivery: dict, *, managed: bool = True, hardware: bool = True, changed: bool = False) -> list[str]:
    """Build a valid tests/library/language/web/render/check.py transcript."""
    def hex_pixels(alpha: int) -> str:
        red = bytes([alpha, 0, 0, 255])
        black = bytes([0, 0, 0, 255])
        return ((red * 16 + black * 48) * 16 + black * (64 * 16)).hex()

    lines: list[str] = []
    if managed:
        lines.append(f"GAME runtime=10.0.14 arch=Wasm build={build_id}")
    lines.append(f"HOST managed={int(managed)} graphics={int(hardware)} build={build_id}")
    serial = 10
    fence = 100
    for gen in range(2):
        slot = 1
        epoch = gen + 1
        reg = gen + 1
        lines.append(f"START id={slot} generation={epoch} registration={reg} retired={gen}")
        lines.append("FRAME id=1 closed=1 submitted=0")
        for source in (1, 2):
            frame = source + 1
            alpha = 255 if source == 2 else (128 if changed else 64)
            bits = "3f800000" if source == 2 else ("3f000000" if changed else "3e800000")
            serial += 1
            lines.append(f"VALUE source={source} frame={frame} serial={serial} bits={bits} alpha={alpha}")
            if hardware:
                fence += 1
                lines.append(
                    f"GPU device=1 frame={frame} first=2 epoch=1 fence={fence} "
                    f"presented={source} pixels={hex_pixels(alpha)}"
                )
            else:
                lines.append(f"CPU frame={frame} records=1 rgba=ffffff{alpha:02x} texel=ff0000ff")
            lines.append(
                f"DRAW id={slot} generation={epoch} frame={frame} source={source} submission={source} "
                f"mount=1 device=0 alpha={alpha} revision={delivery['contentRevision']} "
                f"contentBuild={delivery['buildId']}"
            )
            lines.append(f"FRAME id={frame} closed=1 submitted=1")
        lines.append("STOP released=1 sources=0")
    lines.append("FINAL released=2 status=0")
    lines.append("EXIT status=0 ticks=24")
    lines.append("NovaHaloRender OK")
    return lines


def _sample_lbport_response(*, android: bool = False) -> dict:
    prefix = "V04 OK vectors=22 staleCallbacks=0 callbacks=1 pointerBits=32 batch=40 result=12 instance="
    ua = (
        "Mozilla/5.0 (Linux; Android 14; 22041216C) AppleWebKit/537.36 (KHTML, like Gecko) "
        "Chrome/151.0.7922.71 Mobile Safari/537.36"
        if android
        else "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
        "HeadlessChrome/159.0.8154.113 Safari/537.36"
    )
    return {
        "browser": ua,
        "frames": [101.5, 118.2],
        "results": [prefix + "1/1->1/2\n", prefix + "1/3->1/4\n"],
        "diagnostics": [],
        "ok": True,
        "startupMs": 74.2,
        "before": 33554432,
        "after": 57344000,
        "detached": True,
        "readback": 90,
    }


class ManagedWebSourceSurfaceTests(unittest.TestCase):
    """Verify engine/modules/managed/web/ and shells/web/library/host.cpp interop contracts."""

    def test_managed_web_browser_cs_bootstrap_and_opacity_bridge_parity(self):
        browser_cs = (_MANAGED_WEB_DIR / "Browser.cs").read_text(encoding="utf-8")
        csproj_text = (_MANAGED_WEB_DIR / "NovaBrowser.csproj").read_text(encoding="utf-8")
        bootstrap_js = (_MANAGED_WEB_DIR / "bootstrap.js").read_text(encoding="utf-8")
        opacity_cpp = (_MANAGED_WEB_DIR / "opacity.cpp").read_text(encoding="utf-8")
        host_cpp = _WEB_HOST_CPP.read_text(encoding="utf-8")

        # 1. Browser.cs WASM32 + P/Invoke + JSExport + Mono float calli retention invariants
        self.assertIn('[assembly: SupportedOSPlatform("browser")]', browser_cs)
        self.assertIn('private const string Bridge = "nova_web_bridge";', browser_cs)
        self.assertIn("IntPtr.Size == 4 && OperatingSystem.IsBrowser()", browser_cs)
        self.assertIn("[DynamicDependency(nameof(NovaWebOpacity))]", browser_cs)
        self.assertIn("delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;", browser_cs)
        self.assertIn("return NovaWebStart((nint)entry, width, height);", browser_cs)

        for native_fn in ("NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop", "NovaWebOpacity"):
            self.assertRegex(
                browser_cs,
                rf"\[DllImport\(Bridge,\s*CallingConvention\s*=\s*CallingConvention\.Cdecl\)\]\s*"
                rf"private\s+static\s+extern\s+(?:unsafe\s+)?(?:int|uint)\s+{native_fn}\s*\(",
                f"Browser.cs missing Cdecl DllImport for {native_fn}",
            )

        for js_export in ("Start", "State", "Input", "Tick", "Stop"):
            self.assertRegex(
                browser_cs,
                rf"\[JSExport\]\s*public\s+static\s+(?:unsafe\s+)?int\s+{js_export}\s*\(",
                f"Browser.cs missing [JSExport] {js_export}",
            )
            self.assertIn(f"{js_export}: api.{js_export}", bootstrap_js)

        # 2. bootstrap.js clean managed surface (no dev inspection hooks hardcoded)
        self.assertIn('import {dotnet} from "./_framework/dotnet.js";', bootstrap_js)
        self.assertIn('language: "managed"', bootstrap_js)
        self.assertIn('profile: "@NOVA_PROFILE@"', bootstrap_js)
        self.assertNotIn("novaInspect", bootstrap_js)
        self.assertNotIn("NovaWebObserve", bootstrap_js)

        # 3. opacity.cpp zero-STL C bridge matching NovaWebOpacity float calli signature
        self.assertIn("#include <nova/language.h>", opacity_cpp)
        self.assertIn('extern "C" uint32_t NOVA_LANG_CALL NovaWebOpacity(', opacity_cpp)
        self.assertIn("float value", opacity_cpp)
        self.assertIn("NovaLangBind(", opacity_cpp)
        self.assertNotIn("std::", opacity_cpp)

        # 4. shells/web/library/host.cpp exports all 5 C entry points, enforces 32-bit WASM, and gates novaInspect
        self.assertIn("static_assert(sizeof(void*) == 4);", host_cpp)
        for c_fn in ("NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop"):
            self.assertIn(f'extern "C" int {c_fn}(', host_cpp)
        # Verify NovaWebObserve / novaInspect only appear inside #if NOVA_LIBRARY_DEVELOPMENT guards
        dev_blocks = re.findall(r"#if\s+NOVA_LIBRARY_DEVELOPMENT(.*?)#endif", host_cpp, flags=re.S)
        self.assertGreaterEqual(len(dev_blocks), 2)
        stripped_host = re.sub(r"#if\s+NOVA_LIBRARY_DEVELOPMENT.*?#endif", "", host_cpp, flags=re.S)
        self.assertNotIn("novaInspect", stripped_host)
        self.assertNotIn("NovaWebObserve", stripped_host)
        self.assertNotIn("NovaWebEndObservation", stripped_host)

        # 5. NovaBrowser.csproj deterministic & trimmed browser-wasm configuration with zero trace libs
        xml_root = ET.fromstring(csproj_text)
        props = {el.tag: (el.text or "").strip() for el in xml_root.findall("./PropertyGroup/*")}
        self.assertEqual(props.get("TargetFramework"), "net10.0")
        self.assertEqual(props.get("RuntimeIdentifier"), "browser-wasm")
        self.assertEqual(props.get("PublishTrimmed"), "true")
        self.assertEqual(props.get("DeterministicSourcePaths"), "true")
        self.assertEqual(props.get("WasmNativeDebugSymbols"), "false")
        self.assertEqual(props.get("RunAOTCompilation"), "false")
        self.assertEqual(props.get("WasmBuildNative"), "true")
        self.assertIn("-ffile-prefix-map=$(NetCoreRoot)=/_sdk/", props.get("EmccExtraCFlags", ""))

        native_refs = [
            part.strip()
            for el in xml_root.findall("./ItemGroup/NativeFileReference")
            for part in el.attrib.get("Include", "").split(";")
            if part.strip()
        ]
        expected_archives = {
            "sdk/nova_web_bridge.a",
            "sdk/libnova_graphics.a",
            "sdk/libnova_language.a",
            "sdk/libnova_halo.a",
            "sdk/libnova_world_resources.a",
            "sdk/libnova_world.a",
            "sdk/libnova_resources.a",
            "sdk/libnova_runtime.a",
        }
        self.assertEqual(set(native_refs), expected_archives)
        self.assertFalse(any("trace" in ref.lower() for ref in native_refs))

        # 6. LBPORT-02 probe (probes/library_managed/web) WASM32 heap-growth canary & view-detachment contract
        probe_cs = (_PROBE_WEB_DIR / "Program.cs").read_text(encoding="utf-8")
        probe_js = (_PROBE_WEB_DIR / "wwwroot/main.js").read_text(encoding="utf-8")
        self.assertIn("OperatingSystem.IsBrowser() && IntPtr.Size == 4", probe_cs)
        self.assertIn("*scratch = 0xa5;", probe_cs)
        self.assertIn("NativeMemory.Alloc", probe_cs)
        self.assertIn("NativeMemory.Free(scratch);", probe_cs)
        self.assertIn("localHeapViewU8()", probe_js)
        self.assertIn("old.byteLength === 0 && live.buffer !== old.buffer", probe_js)
        self.assertIn("live[address] = 0x5a;", probe_js)


class MonoWasmDispatchSignatureTests(unittest.TestCase):
    """Verify Mono interpreter calli dispatch table contract against real sdk/csharp/abi.json."""

    def test_dispatch_table_requires_all_api_shapes_including_float_opacity(self):
        abi = json.loads(_ABI_JSON.read_text(encoding="utf-8"))
        # Build web manifest from real sdk/csharp/abi.json functions.Api
        web_manifest = {
            "platform": "web",
            "abiVersion": abi["abiVersion"],
            "callConvention": abi["callConvention"],
            "buildId": "a" * 64,
            "functions": {"Api": abi["functions"]["Api"]},
        }
        required_shapes = {"IIIII"}
        for fields in abi["functions"]["Api"].values():
            required_shapes.add("".join(signatures.code(f) for f in fields))
        # Confirm haloSetOpacity requires float signature 'IIIFI' (reason NovaWebOpacity exists)
        self.assertEqual(
            "".join(signatures.code(f) for f in abi["functions"]["Api"]["haloSetOpacity"]),
            "IIIFI",
        )

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest_path = root / "manifest.json"
            header_path = root / "wasm_m2n_invoke.g.h"
            manifest_path.write_text(json.dumps(web_manifest), encoding="utf-8")

            def write_header(shapes: list[str]) -> None:
                body = "".join(f'{{"{s}", wasm_invoke_{s.lower()}}},\n' for s in shapes)
                header_path.write_text(body, encoding="utf-8")

            # Complete sorted dispatch table passes with zero missing entries
            sorted_shapes = sorted(required_shapes)
            write_header(sorted_shapes)
            res = signatures.check(manifest_path, header_path)
            self.assertEqual(res["missing"], {})
            self.assertEqual(res["signatures"], sorted_shapes)

            # Dropping float signature IIIFI flags haloSetOpacity as missing
            write_header([s for s in sorted_shapes if s != "IIIFI"])
            res_missing = signatures.check(manifest_path, header_path)
            self.assertEqual(res_missing["missing"], {"haloSetOpacity": "IIIFI"})

            # Unsorted or duplicate dispatch table rejected
            write_header(list(reversed(sorted_shapes)))
            with self.assertRaises(ValueError):
                signatures.check(manifest_path, header_path)
            write_header(sorted_shapes + [sorted_shapes[-1]])
            with self.assertRaises(ValueError):
                signatures.check(manifest_path, header_path)

            # Non-web platform / wrong ABI / unsupported type rejected
            for bad_field, bad_val in (("platform", "windows"), ("abiVersion", 2), ("callConvention", "stdcall")):
                bad_spec = dict(web_manifest)
                bad_spec[bad_field] = bad_val
                manifest_path.write_text(json.dumps(bad_spec), encoding="utf-8")
                write_header(sorted_shapes)
                with self.assertRaises(ValueError):
                    signatures.check(manifest_path, header_path)

            with self.assertRaises(ValueError):
                signatures.code("f64")


class DiagnosticAndRenderBoundaryTests(unittest.TestCase):
    """Verify offline diagnostic line-identity, callback cleanup, and WebGL2 readback contracts."""

    def test_preflight_diagnostic_boundary_positive_negative_and_restore(self):
        build_id = "b" * 64
        expected_lines = [42, 77, 118]
        good = _sample_preflight_output(build_id, tuple(expected_lines))

        parsed = lang_web_verify.validate(good, build_id, expected_lines)
        self.assertEqual(parsed["modes"], 9)
        self.assertEqual(parsed["success"], 5)
        self.assertEqual(parsed["failure"], 4)
        self.assertEqual(parsed["generations"], 8)
        self.assertEqual(parsed["rejectedWords"], 202)
        self.assertEqual(parsed["diagnosticLines"], expected_lines)

        # Negative mutations: ABI count, wrong line, leaked callback, unclosed instance, trailing garbage, wrong arch
        mutations = [
            ("abi_word_count", good.replace("rejected=202 recovered=202", "rejected=201 recovered=202")),
            ("wrong_arch", good.replace("arch=Wasm", "arch=X64", 1)),
            ("wrong_source_line", good.replace("line=118", "line=119")),
            ("leaked_callback", good.replace("GAME delivered=1 settled=1 cancelled=0", "GAME delivered=1 settled=0 cancelled=0", 1)),
            ("unclosed_instance", good.replace("closed=1", "closed=0", 1)),
            ("wrong_exception_context", good.replace("context=vector-22", "context=injected")),
            ("trailing_output", good + "EXTRA LINE\n"),
        ]
        for label, bad_text in mutations:
            with self.subTest(mutation=label):
                with self.assertRaises(RuntimeError):
                    lang_web_verify.validate(bad_text, build_id, expected_lines)
        # Restored passes
        self.assertEqual(lang_web_verify.validate(good, build_id, expected_lines)["generations"], 8)

    def test_render_check_schema_invariants_and_strict_json(self):
        build_id = "c" * 64
        delivery = {"buildId": "d" * 64, "contentRevision": "e" * 64}
        good_lines = _sample_render_lines(build_id, delivery, managed=True, hardware=True)
        res = render_check.validate(good_lines, managed=True, changed=False, hardware=True,
                                    build_id=build_id, delivery=delivery)
        self.assertEqual(res["frames"], 6)
        self.assertEqual(res["releases"], 2)
        self.assertEqual(len(res["images"]), 4)

        # Damaged manifest rejection transcript passes under damaged=True
        damaged_lines = [
            f"GAME runtime=10.0.14 arch=Wasm build={build_id}",
            f"HOST managed=1 graphics=1 build={build_id}",
            "REJECT mount=4",
            "STOP released=1 sources=0",
            "FINAL released=1 status=11",
            "EXIT status=11 ticks=3",
        ]
        dmg = render_check.validate(damaged_lines, managed=True, changed=False, hardware=True,
                                    build_id=build_id, delivery=delivery, damaged=True)
        self.assertEqual(dmg, {"rejected": 4, "releases": 1})

        # Negative: single tampered pixel nibble rejected
        tampered_px = list(good_lines)
        gpu_idx = next(i for i, line in enumerate(tampered_px) if line.startswith("GPU "))
        tampered_px[gpu_idx] = tampered_px[gpu_idx][:-1] + ("0" if tampered_px[gpu_idx][-1] != "0" else "1")
        with self.assertRaises(RuntimeError):
            render_check.validate(tampered_px, managed=True, changed=False, hardware=True,
                                  build_id=build_id, delivery=delivery)

        # Strict JSON invariants: bool != int, duplicate key rejected, NaN/Infinity rejected
        self.assertFalse(render_check.same_json(1, True))
        self.assertFalse(render_check.same_json(0, False))
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "bad.json"
            p.write_text('{"a": 1, "a": 2}\n', encoding="utf-8")
            with self.assertRaises(RuntimeError):
                render_check.read(p)
            p.write_text('{"a": NaN}\n', encoding="utf-8")
            with self.assertRaises(RuntimeError):
                render_check.read(p)


class Lbport02HeapGrowthAndHonestStatusTests(unittest.TestCase):
    """Verify LBPORT-02 WASM heap growth/GC/receipt boundary and honest Blocked evidence status."""

    def test_lbport02_wasm_heap_growth_and_desktop_replay_boundary(self):
        # 1. Valid Android Chrome and Desktop Chrome receipts pass their matching platform check only
        android_ok = _sample_lbport_response(android=True)
        desktop_ok = _sample_lbport_response(android=False)
        managed_run_web.validate(android_ok, android=True)
        managed_run_web.validate(desktop_ok, android=False)

        # Cross-platform spoofing rejected (desktop cannot impersonate Android and vice versa)
        with self.assertRaises(RuntimeError):
            managed_run_web.validate(desktop_ok, android=True)
        with self.assertRaises(RuntimeError):
            managed_run_web.validate(android_ok, android=False)

        # Heap growth / view detachment / stale callback / 32-bit pointer negatives
        for label, patch in (
            ("not_detached", {"detached": False}),
            ("no_growth", {"after": 33554432}),
            ("unaligned_page", {"after": 57344001}),
            ("overflow_4gib", {"after": 2**32 + 65536}),
            ("wrong_canary_readback", {"readback": 0xA5}),
            ("bool_readback", {"readback": True}),
            ("non_monotonic_frames", {"frames": [120.0, 120.0]}),
        ):
            with self.subTest(case=label):
                with self.assertRaises(RuntimeError):
                    managed_run_web.validate({**android_ok, **patch}, android=True)

        # 2. Offline desktop replay enforces independent pins, rejects mobile UA / diagnostics / unsafe ints
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dep = root / "dep"
            wwwroot = dep / "publish/wwwroot"
            (wwwroot / "_framework").mkdir(parents=True)
            (wwwroot / "index.html").write_text("<html></html>\n", encoding="utf-8")
            (wwwroot / "main.js").write_text("export {};\n", encoding="utf-8")
            (wwwroot / "_framework/dotnet.js").write_text("export {};\n", encoding="utf-8")
            (wwwroot / "_framework/dotnet.native.wasm").write_bytes(b"\x00asm\x01\x00\x00\x00")
            files_map = managed_run_web.manifest(wwwroot)
            man_pin = _write_json(dep / "manifest.json", files_map)

            run_dir = root / "run"
            run_dir.mkdir()
            resp = _sample_lbport_response(android=False)
            _write_json(run_dir / "response.json", resp)
            receipt_obj = dict(resp, target="desktop", manifest=man_pin)
            rec_pin = _write_json(run_dir / "receipt.json", receipt_obj)

            replay_res = check_desktop.replay(dep, man_pin, run_dir / "receipt.json", rec_pin)
            self.assertTrue(replay_res["desktop"])
            self.assertEqual(replay_res["capacity"], [33554432, 57344000])

            # Reject mobile UA in desktop replay
            mob_resp = _sample_lbport_response(android=True)
            _write_json(run_dir / "response.json", mob_resp)
            mob_pin = _write_json(run_dir / "receipt.json", dict(mob_resp, target="desktop", manifest=man_pin))
            with self.assertRaises((ValueError, RuntimeError)):
                check_desktop.replay(dep, man_pin, run_dir / "receipt.json", mob_pin)

            # Reject non-empty diagnostics
            diag_resp = copy.deepcopy(resp)
            diag_resp["diagnostics"] = ["Mono fatal warning"]
            _write_json(run_dir / "response.json", diag_resp)
            diag_pin = _write_json(run_dir / "receipt.json", dict(diag_resp, target="desktop", manifest=man_pin))
            with self.assertRaises(ValueError):
                check_desktop.replay(dep, man_pin, run_dir / "receipt.json", diag_pin)

            # Reject unsafe JS integer (>= 2^53) in receipt
            big_resp = copy.deepcopy(resp)
            big_resp["before"] = 1 << 53
            _write_json(run_dir / "response.json", big_resp)
            big_pin = _write_json(run_dir / "receipt.json", dict(big_resp, target="desktop", manifest=man_pin))
            with self.assertRaises(ValueError):
                check_desktop.replay(dep, man_pin, run_dir / "receipt.json", big_pin)

            # Restore clean receipt -> passes
            _write_json(run_dir / "response.json", resp)
            rec_pin_restored = _write_json(run_dir / "receipt.json", receipt_obj)
            self.assertEqual(check_desktop.replay(dep, man_pin, run_dir / "receipt.json", rec_pin_restored)["desktop"], True)

    def _check_web_ledger(self, root: Path):
        report = evidence.audit_lib_evidence(root)
        self.assertTrue(report.ok, report.findings)
        units = {u.id: u for u in report.units}
        rows = report.reviews["evidence/TASK-010-07.md"]
        mobile, desktop = rows["LBPORT-02"], rows["LBPORT-05"]
        self.assertEqual(units["LBPORT-05"].status, "Done")
        self.assertEqual(desktop.verdict, "通过")
        self.assertEqual(units["LBPORT-02"].environment, "Web-managed")
        self.assertEqual(mobile.test_id, "TEST-010-07")
        self.assertIn(units["LBPORT-02"].status, {"Blocked", "Active", "Review", "Done"})
        done = units["LBPORT-02"].status == "Done"
        self.assertEqual("LBPORT-02" in report.checked_done_items, done)
        self.assertEqual("LBPORT-02" in {u.id for u in report.physical_device_units}, not done)
        self.assertEqual(mobile.verdict, "通过" if done else "待复核")
        if done:
            self.assertNotEqual(PureWindowsPath(mobile.run_id), PureWindowsPath(desktop.run_id),
                                "desktop run reused on mobile")

            # The ledger stores abbreviated SHA-256 values. Compare their common prefix.
            def manifest(row):
                match = re.search(r"\b[0-9a-fA-F]{8,64}\b", row.artifact)
                self.assertIsNotNone(match, "missing Web manifest digest")
                return match[0].lower()

            mobile_pin, desktop_pin = manifest(mobile), manifest(desktop)
            self.assertTrue(mobile_pin.startswith(desktop_pin) or desktop_pin.startswith(mobile_pin),
                            "different Web manifests")
        parent_done = "TASK-010-07" in report.checked_done_items
        self.assertEqual(rows["TASK-010-07"].verdict, "通过" if parent_done else "待复核")

    def test_lbport02_mobile_and_desktop_ledger(self):
        self._check_web_ledger(_REPO_ROOT)

    def test_desktop_signoff_cannot_substitute_for_mobile(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            spec = root / "specs/010-library"
            (spec / "evidence").mkdir(parents=True)
            (spec / "tasks.md").write_text(
                "| 任务 | 需求 | 直接前置 | 责任角色 | 候选写入范围 | 状态 | 负责人 | 证据 |\n"
                "|---|---|---|---|---|---|---|---|\n"
                "| TASK-010-07 | FR-010-07 | - | 托管 | tests/ | Active | lead | - |\n",
                encoding="utf-8",
            )

            def check(status, fields):
                link = "[本包证据](evidence/TASK-010-07.md)"
                (spec / "work.md").write_text(
                    "| 子项 | 交付 | 附加前置 | 正常用例 | 反例 | 规模 | 环境 | 状态 | 负责人 | 证据 |\n"
                    "|---|---|---|---|---|---|---|---|---|---|\n"
                    f"| LBPORT-02 | Web 移动 | - | ok | err | 3 | Web-managed | {status} | lib26-web | {link} |\n"
                    f"| LBPORT-05 | Web 桌面 | - | ok | err | 2 | Web-desktop-managed | Done | lead | {link} |\n",
                    encoding="utf-8",
                )
                (spec / "evidence/TASK-010-07.md").write_text(
                    "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                    "|---|---|---|---|---|---|---|\n"
                    f"| LBPORT-02 | TEST-010-07 | {fields} |\n"
                    "| LBPORT-05 | TEST-010-07 | fixture | Web 0123456789abcdef | desktop/run-1 | peer | 通过 |\n"
                    "| TASK-010-07 | TEST-010-07 | - | - | - | - | 待复核 |\n",
                    encoding="utf-8",
                )
                self._check_web_ledger(root)

            pending = "- | - | - | - | 待复核"
            signed = "fixture | Web 0123456789abcdef | mobile/run-2 | peer | 通过"
            check("Blocked", pending)
            check("Active", pending)
            check("Review", pending)
            check("Done", signed)
            check("Done", signed.replace("0123456789abcdef", "0123456789ABCDEF" * 4))
            with self.assertRaisesRegex(AssertionError, "premature_passing_verdict"):
                check("Blocked", signed)
            with self.assertRaisesRegex(AssertionError, "missing_reviewer"):
                check("Done", pending)
            for field, invalid, reason in (
                ("mobile/run-2", "-", "missing_run_id"),
                ("mobile/run-2", "desktop/run-1", "desktop run reused"),
                ("mobile/run-2", r"Desktop\run-1", "desktop run reused"),
                ("peer", "lib26-web", "self_review"),
                ("0123456789abcdef", "unknown", "missing Web manifest digest"),
                ("0123456789abcdef", "0123456789abcdee", "different Web manifests"),
            ):
                with self.subTest(field=field, invalid=invalid), self.assertRaisesRegex(AssertionError, reason):
                    check("Done", signed.replace(field, invalid))


if __name__ == "__main__":
    unittest.main()
