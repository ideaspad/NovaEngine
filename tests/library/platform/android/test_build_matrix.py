"""Unit, negative/restore, mocked 8-cell execution, --compare-dir diff, and read-only NovaRuns tests for build_matrix.py."""
from __future__ import annotations

from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
_BUILDER_ROOT = _ROOT / "tools/project_builder"
for _path in (_HERE, _BUILDER_ROOT, _HERE.parents[1] / "audit"):
    _text = str(_path)
    if _text not in sys.path:
        sys.path.insert(0, _text)

from nova_builder import platform as builder
import build_matrix as bm
import check_android_matrix as cam
import test_android_matrix as tam
import test_assembly_store as tas
from historical_inputs import android_inputs

_REAL_RUN_ROOT, _REAL_TOOLCHAIN = android_inputs()
_PROJECT_DIR = _ROOT / "tests/library/platform/project"


def _sha(data: bytes) -> str:
    return sha256(data).hexdigest()


def _canonical_bytes(obj: dict) -> bytes:
    return builder._canonical(obj) + b"\n"


def _make_fake_toolchain(root: Path, *, include_dotnet: bool = True, include_vma: bool = True) -> dict[str, Path]:
    tc = root / "toolchain"
    ndk = tc / "android-sdk/ndk/28.2.13676358"
    android_sdk = tc / "android-sdk"
    java = tc / "jdk/jdk-21.0.13"
    host_tag = "windows-x86_64" if sys.platform == "win32" else "linux-x86_64"

    files = [
        ndk / "build/cmake/android.toolchain.cmake",
        ndk / "toolchains/llvm/prebuilt" / host_tag / "bin" / ("llvm-readelf.exe" if sys.platform == "win32" else "llvm-readelf"),
        ndk / "toolchains/llvm/prebuilt" / host_tag / "bin" / ("llvm-nm.exe" if sys.platform == "win32" else "llvm-nm"),
        android_sdk / "build-tools/36.0.0" / ("aapt2.exe" if sys.platform == "win32" else "aapt2"),
        android_sdk / "build-tools/36.0.0" / ("apksigner.bat" if sys.platform == "win32" else "apksigner"),
        android_sdk / "build-tools/36.0.0" / ("zipalign.exe" if sys.platform == "win32" else "zipalign"),
        android_sdk / "platforms/android-36/android.jar",
        java / "bin" / ("keytool.exe" if sys.platform == "win32" else "keytool"),
    ]
    for f in files:
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_bytes(f"stub:{f.name}\n".encode("ascii"))

    paths = {"toolchain_root": tc, "ndk": ndk, "android_sdk": android_sdk, "java": java}
    if include_dotnet:
        dotnet = tc / "dotnet" / ("dotnet.exe" if sys.platform == "win32" else "dotnet")
        dotnet.parent.mkdir(parents=True, exist_ok=True)
        dotnet.write_bytes(b"stub:dotnet\n")
        nuget = tc / "nugetcache"
        nuget.mkdir(parents=True, exist_ok=True)
        paths["dotnet"] = dotnet
        paths["nuget_cache"] = nuget

    if include_vma:
        vma = root / "vma"
        vma.mkdir(parents=True, exist_ok=True)
        (vma / "vk_mem_alloc.h").write_bytes(b"// stub vma\n")
        paths["vma"] = vma
    return paths


def _make_content_root(root: Path, *, dev_q_salt: bytes = b"q-v05", ship_q_salt: bytes = b"q-v05") -> tuple[Path, dict]:
    croot = root / "content-root"
    croot.mkdir(parents=True)
    dev_p, dev_p_pin, dev_q, dev_q_pin = tam._build_v05_content_pair(root / "raw_dev", "development", q_salt=dev_q_salt)
    ship_p, ship_p_pin, ship_q, ship_q_pin = tam._build_v05_content_pair(root / "raw_ship", "shipping", q_salt=ship_q_salt)

    mapping = {
        "dev-p": (dev_p, dev_p_pin),
        "dev-q": (dev_q, dev_q_pin),
        "ship-p": (ship_p, ship_p_pin),
        "ship-q": (ship_q, ship_q_pin),
    }
    pins = {}
    for slot, (src, pin) in mapping.items():
        slot_root = croot / slot
        rel = f"content-{pin[:12]}"
        dst = slot_root / rel
        dst.parent.mkdir(parents=True)
        dst.mkdir()
        for child in src.iterdir():
            (dst / child.name).write_bytes(child.read_bytes())
        cur = {
            "schema": "nova.library.content.v2",
            "directory": rel,
            "delivery": {"file": "delivery.json", "sha256": pin},
        }
        (slot_root / "current.json").write_bytes(_canonical_bytes(cur))
        pins[slot] = (dst, pin)
    return croot, pins


def _make_prebuilt_sdk(root: Path) -> tuple[Path, str]:
    sdk_root = root / "prebuilt-sdk"
    sdk_dir = sdk_root / "sdk"
    sdk_dir.mkdir(parents=True)
    kit_dir, _ = tam._build_android_kit(root / "tmp_kit_for_sdk")
    for p in sorted((kit_dir / "sdk").rglob("*")):
        if p.is_file():
            rel = p.relative_to(kit_dir / "sdk")
            dst = sdk_dir / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(p.read_bytes())
    manifest = builder._files(sdk_dir)
    manifest_bytes = _canonical_bytes(manifest)
    (sdk_root / "sdk.json").write_bytes(manifest_bytes)
    return sdk_dir, _sha(manifest_bytes)


def _make_synthetic_compare_package(
    parent: Path,
    name: str,
    *,
    backend: str,
    profile: str,
    language: str,
    include_diag_libs: bool = False,
    leak_sources_json_rodata: bool = False,
    extra_host_pad: int = 0,
    kit_pin: str | None = None,
) -> tuple[Path, str]:
    """Create a minimal real ZIP/ELF Android package accepted by both check_managed_footprint & check_shipping_isolation."""
    pkg = parent / name
    app = pkg / "app"
    (app / "p").mkdir(parents=True)
    (app / "q").mkdir(parents=True)

    delivery_p = _canonical_bytes({
        "schema": "nova.library.delivery.v1",
        "target": "android",
        "profile": profile,
        "abi": 1 if profile == "development" else 3,
    })
    delivery_q = _canonical_bytes({
        "schema": "nova.library.delivery.v1",
        "target": "android",
        "profile": profile,
        "abi": 1 if profile == "development" else 3,
        "slot": "q",
    })
    slots = {
        "p": {
            "delivery.json": delivery_p,
            "catalog.json": b'{"slot":"p"}',
            "startup.pack": b"NPK1p-s",
            "onDemand.pack": b"NPK1p-o",
        },
        "q": {
            "delivery.json": delivery_q,
            "catalog.json": b'{"slot":"q"}',
            "startup.pack": b"NPK1q-s",
            "onDemand.pack": b"NPK1q-o",
        },
    }
    files_map: dict[str, str] = {}
    for slot, items in slots.items():
        for fname, raw in items.items():
            (app / slot / fname).write_bytes(raw)
            files_map[f"{slot}/{fname}"] = _sha(raw)

    build_id = _sha(f"{name}-{backend}-{profile}-{language}-{include_diag_libs}-{leak_sources_json_rodata}-{extra_host_pad}".encode())
    markers = [
        build_id.encode("ascii"),
        files_map["p/delivery.json"].encode("ascii"),
        files_map["q/delivery.json"].encode("ascii"),
    ]
    if leak_sources_json_rodata:
        markers.append(b"sources.json")
    if extra_host_pad > 0:
        markers.append(b"P" * extra_host_pad)
    host_elf = tam._build_elf64_aarch64(tam._default_needed(backend), markers)

    apk_path = app / "NovaGame.apk"
    with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("AndroidManifest.xml", b"\x03\x00\x08\x00\x00\x00\x00\x00")
        zf.writestr("lib/arm64-v8a/libnova_android_host.so", host_elf)
        if language == "managed":
            zf.writestr("lib/arm64-v8a/libcoreclr.so", tam._build_elf64_aarch64(["libc.so"], [b"coreclr"] * 20))
            if include_diag_libs:
                zf.writestr("lib/arm64-v8a/libmscordaccore.so", tam._build_elf64_aarch64(["libc.so"], [b"dac" * 500]))
                zf.writestr("lib/arm64-v8a/libmscordbi.so", tam._build_elf64_aarch64(["libc.so"], [b"dbi" * 500]))
        for slot, items in slots.items():
            for fname, raw in items.items():
                zf.writestr(f"assets/{slot}/{fname}", raw)

    files_map["NovaGame.apk"] = _sha(apk_path.read_bytes())
    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "android",
        "backend": backend,
        "profile": profile,
        "language": language,
        "linked": True,
        "entry": "NovaGame.apk",
        "buildId": build_id,
        "sdkBuildId": _sha(b"sdk"),
        "languageBuildId": _sha(b"sdk"),
        "inputs": {"kit": kit_pin or _sha(b"kit")},
        "content": {
            "p": {"delivery": files_map["p/delivery.json"]},
            "q": {"delivery": files_map["q/delivery.json"]},
        },
        "files": files_map,
    }
    raw_receipt = _canonical_bytes(receipt)
    (pkg / "receipt.json").write_bytes(raw_receipt)
    return pkg, _sha(raw_receipt)


class BuildMatrixUnitTests(unittest.TestCase):
    def test_parse_cells_valid_and_negative(self):
        self.assertEqual(bm.parse_cells(None), bm.ALL_CELLS)
        self.assertEqual(bm.parse_cells("all"), bm.ALL_CELLS)
        self.assertEqual(len(bm.parse_cells("all")), 8)

        subset = bm.parse_cells("android/vulkan/shipping/managed,gles3/development/native")
        self.assertEqual(
            subset,
            (("gles3", "development", "native"), ("vulkan", "shipping", "managed")),
        )

        for bad in (
            "",
            "   ",
            "all,gles3/development/native",
            "gles3/development/native,gles3/development/native",
            "metal/shipping/native",
            "vulkan/debug/native",
            "vulkan/shipping/rust",
            "only/two",
            "web/gles3/shipping/native",
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(bm.MatrixBuildError):
                    bm.parse_cells(bad)

    def test_pinned_sources_are_opt_in_and_per_shipping_apk(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tc = _make_fake_toolchain(root)
            croot, _ = _make_content_root(root)
            path = root / "sources.json"
            path.write_bytes(_canonical_bytes({
                "schema": "nova.platform.android.runtime_sources.v1", "dotnetSdk": "10.0.405",
                "manifestBand": "10.0.100", "androidVersion": "36.1.2", "runtimeVersion": "10.0.16",
                "androidCommit": "1" * 40, "dotnetCommit": "2" * 40, "manifestSha256": "3" * 64,
                "packages": {k: "4" * 64 for k in bm.provenance.MEMBERS}, "readyToRunSha256": "5" * 64,
            }))
            pin = _sha(path.read_bytes())
            options = dict(out=root / "out", project=_PROJECT_DIR, toolchain_root=tc["toolchain_root"],
                           vma=tc["vma"], content_root=croot, nuget_cache=tc["nuget_cache"])
            with self.assertRaises(bm.MatrixBuildError):
                bm.prepare_config(**options, runtime_sources=(path, "0" * 64))
            with self.assertRaises(bm.MatrixBuildError):
                bm.prepare_config(**options, runtime_sources=(path, pin), cells_spec="gles3/shipping/native")
            plan = bm.build_plan(bm.prepare_config(**options, runtime_sources=(path, pin)))
            stages = [s for s in plan["steps"] if s["stage"] == "verify_runtime"]
            self.assertEqual({s["cell"] for s in stages}, {"gles3/shipping/managed", "vulkan/shipping/managed"})
            self.assertEqual(len({s["expectedOutputs"][0] for s in stages}), 2)
            for stage in stages:
                cell = stage["cell"]
                self.assertIn(pin, stage["argv"])
                consumers = [s for s in plan["steps"] if s["cell"] == cell
                             and "--runtime-provenance" in s["argv"]]
                self.assertEqual([s["stage"] for s in consumers], ["check_shipping_isolation", "check_assembly_store"])
                for s in consumers:
                    self.assertEqual(s["argv"][-2:], [stage["expectedOutputs"][0], f"<RUNTIME_PIN:{cell}>"])
            self.assertFalse(options["out"].exists())

    def test_runtime_summary_binds_sources_receipt_and_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest, report = Path(tmp) / "manifest.json", Path(tmp) / "report.json"
            identity = {"receiptPin": "1" * 64, "buildId": "2" * 64}
            result = {**identity, "apkVerify": {"apkSha256": "3" * 64}}
            doc = {**identity, "schema": "nova.platform.android.runtime_provenance.v1",
                   "status": "MATCHED", "deviceExecution": "not_run", "backend": "vulkan",
                   "profile": "shipping", "language": "managed", "sourcesPin": "4" * 64,
                   "apkSha256": "3" * 64,
                   "packages": {bm.provenance.HOST: {"version": "36.1.2", "apkMemberSha256": "5" * 64},
                                bm.provenance.CLR: {"version": "10.0.16"}},
                   "assemblyStore": {"member": bm.cas.STORE, "sha256": "6" * 64, "findings": [],
                                     "assembly": bm.provenance.DLL, "expanded": {"sha256": "7" * 64}}}
            original = _canonical_bytes(bm.provenance.build_isolation_provenance_manifest(doc))
            manifest.write_bytes(original)
            doc["isolationManifest"] = {"path": str(manifest), "sha256": _sha(original)}
            args = ([str(manifest), str(report)], "vulkan/shipping/managed", result, doc["sourcesPin"])
            for field in doc:
                with self.subTest(field=field), self.assertRaises(bm.MatrixBuildError):
                    bm._runtime_summary({**doc, field: None}, *args)
            manifest.write_bytes(b"{}\n")
            with self.assertRaises(bm.MatrixBuildError):
                bm._runtime_summary(doc, *args)
            changed = {**doc, "isolationManifest": {"path": str(manifest), "sha256": _sha(manifest.read_bytes())}}
            with self.assertRaisesRegex(bm.MatrixBuildError, "disagrees"):
                bm._runtime_summary(changed, *args)
            self.assertFalse(report.exists())
            manifest.write_bytes(original)
            self.assertEqual(bm._runtime_summary(doc, *args)["reportSha256"], _sha(report.read_bytes()))

    def test_dry_run_all_three_sdk_modes_and_cli_determinism(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tc = _make_fake_toolchain(root)
            croot, _ = _make_content_root(root)
            sdk_dir, sdk_pin = _make_prebuilt_sdk(root)
            kit_dir, kit_pin = tam._build_android_kit(root, tag="prebuilt-kit")

            # Fresh SDK, kit, 8 builds, 8 verifications, 8 footprints, 4 raw audits, 2 stores, 1 matrix.
            out_a = root / "out_full"
            cfg_a = bm.prepare_config(
                out=out_a, project=_PROJECT_DIR,
                toolchain_root=tc["toolchain_root"], vma=tc["vma"],
                content_root=croot, archive=True, require_dev_diagnostics=True,
            )
            plan_a = bm.build_plan(cfg_a)
            self.assertEqual(plan_a["schema"], bm.SCHEMA)
            self.assertEqual(plan_a["status"], "DRY_RUN_READY")
            self.assertEqual(plan_a["deviceExecution"], "not_run")
            self.assertEqual(plan_a["sdkMode"], "build_sdk")
            self.assertTrue(plan_a["fullMatrix"])
            self.assertEqual(len(plan_a["cells"]), 8)
            self.assertEqual(len(plan_a["steps"]), 33)
            raw = [s for s in plan_a["steps"] if s["stage"] == "check_shipping_isolation"]
            stores = [s for s in plan_a["steps"] if s["stage"] == "check_assembly_store"]
            self.assertEqual(len(raw), 4)
            self.assertEqual([s["cell"] for s in stores], ["gles3/shipping/managed", "vulkan/shipping/managed"])
            for s in stores:
                slug = bm.cell_slug(tuple(s["cell"].split("/")))
                self.assertEqual(s["argv"][1:], [
                    "-B", str(_HERE / "check_assembly_store.py"), "--package", str(out_a / "apps" / slug),
                    "--pin", f"<RECEIPT_PIN:{s['cell']}>",
                ])
                self.assertEqual(s["expectedOutputs"], [str(out_a / "reports" / f"assembly-store-{slug}.json")])
            self.assertEqual([s["stage"] for s in plan_a["steps"][:2]], ["build_sdk", "export_kit"])
            fp_steps = [s for s in plan_a["steps"] if s["stage"] == "check_managed_footprint"]
            self.assertEqual(len(fp_steps), 8)
            for s in fp_steps:
                if "/development/managed" in s["cell"]:
                    self.assertIn("--require-dev-diagnostics", s["argv"])
                else:
                    self.assertNotIn("--require-dev-diagnostics", s["argv"])
            self.assertEqual(plan_a["steps"][-1]["stage"], "check_android_matrix")
            self.assertIn("--archive", plan_a["steps"][-1]["argv"])
            self.assertFalse(out_a.exists())

            # Mode B: reuse_sdk (32 steps, no VMA needed)
            out_b = root / "out_reuse_sdk"
            cfg_b = bm.prepare_config(
                out=out_b, project=_PROJECT_DIR,
                toolchain_root=tc["toolchain_root"],
                sdk_dir=sdk_dir, sdk_pin=sdk_pin,
                content_root=croot,
            )
            plan_b = bm.build_plan(cfg_b)
            self.assertEqual(plan_b["sdkMode"], "reuse_sdk")
            self.assertEqual(len(plan_b["steps"]), 32)
            self.assertEqual(plan_b["steps"][0]["stage"], "export_kit")
            self.assertFalse(out_b.exists())

            # Mode C: reuse_kit (31 steps, no VMA needed)
            out_c = root / "out_reuse_kit"
            cfg_c = bm.prepare_config(
                out=out_c, project=_PROJECT_DIR,
                toolchain_root=tc["toolchain_root"],
                kit_dir=kit_dir, kit_pin=kit_pin,
                content_root=croot,
            )
            plan_c = bm.build_plan(cfg_c)
            self.assertEqual(plan_c["sdkMode"], "reuse_kit")
            self.assertEqual(len(plan_c["steps"]), 31)
            self.assertEqual(plan_c["steps"][0]["stage"], "build_app")
            self.assertFalse(out_c.exists())

            # Partial --cells (native-only works without dotnet, skips check_android_matrix)
            tc_no_dotnet = _make_fake_toolchain(root / "no_dotnet", include_dotnet=False, include_vma=False)
            out_p = root / "out_partial"
            cfg_p = bm.prepare_config(
                out=out_p, project=_PROJECT_DIR,
                cells_spec="vulkan/shipping/native,gles3/development/native",
                toolchain_root=tc_no_dotnet["toolchain_root"],
                kit_dir=kit_dir, kit_pin=kit_pin,
                content_root=croot,
            )
            plan_p = bm.build_plan(cfg_p)
            self.assertEqual(plan_p["status"], "DRY_RUN_PARTIAL")
            self.assertFalse(plan_p["fullMatrix"])
            # 2 build_app + 2 verify_apk + 2 check_managed_footprint + 1 check_shipping_isolation = 7 steps
            self.assertEqual(len(plan_p["steps"]), 7)
            self.assertFalse(any(s["stage"] == "check_assembly_store" for s in plan_p["steps"]))
            self.assertFalse(any(s["stage"] == "check_android_matrix" for s in plan_p["steps"]))

            # CLI --dry-run determinism & --plan-out
            script = _HERE / "build_matrix.py"
            plan_file = root / "saved_plan.json"
            cmd = [
                sys.executable, "-B", str(script),
                "--out", str(root / "cli_out"),
                "--project", str(_PROJECT_DIR),
                "--toolchain-root", str(tc["toolchain_root"]),
                "--kit", str(kit_dir), "--kit-pin", kit_pin,
                "--content-root", str(croot),
                "--dry-run",
            ]
            p1 = subprocess.run(cmd + ["--plan-out", str(plan_file)], capture_output=True, text=True, check=False)
            self.assertEqual(p1.returncode, 0, p1.stderr)
            p2 = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(p2.returncode, 0, p2.stderr)
            self.assertEqual(p1.stdout, p2.stdout)
            self.assertEqual(plan_file.read_text(encoding="utf-8"), p1.stdout)
            self.assertFalse((root / "cli_out").exists())

    def test_negative_pins_paths_content_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tc = _make_fake_toolchain(root)
            croot, pins = _make_content_root(root)
            sdk_dir, sdk_pin = _make_prebuilt_sdk(root)
            kit_dir, kit_pin = tam._build_android_kit(root, tag="kit-neg")
            out_dir = root / "fresh_out"

            with self.assertRaises(ValueError):
                bm.prepare_config(
                    out=out_dir, project=_PROJECT_DIR,
                    toolchain_root=tc["toolchain_root"],
                    kit_dir=kit_dir, kit_pin="0" * 64,
                    content_root=croot,
                )

            with self.assertRaises(bm.MatrixBuildError):
                bm.prepare_config(
                    out=out_dir, project=_PROJECT_DIR,
                    toolchain_root=tc["toolchain_root"],
                    kit_dir=kit_dir, kit_pin=None,
                    content_root=croot,
                )

            with self.assertRaises(bm.MatrixBuildError):
                bm.prepare_config(
                    out=out_dir, project=_PROJECT_DIR,
                    toolchain_root=tc["toolchain_root"],
                    sdk_dir=sdk_dir, sdk_pin="f" * 64,
                    content_root=croot,
                )

            with self.assertRaisesRegex(bm.MatrixBuildError, "at most one"):
                bm.prepare_config(
                    out=out_dir, project=_PROJECT_DIR,
                    toolchain_root=tc["toolchain_root"],
                    sdk_dir=sdk_dir, sdk_pin=sdk_pin,
                    kit_dir=kit_dir, kit_pin=kit_pin,
                    content_root=croot,
                )

            with self.assertRaisesRegex(bm.MatrixBuildError, "missing --vma"):
                bm.prepare_config(
                    out=out_dir, project=_PROJECT_DIR,
                    toolchain_root=tc["toolchain_root"],
                    content_root=croot,
                )

            tc_no_dotnet = _make_fake_toolchain(root / "no_dn", include_dotnet=False)
            with self.assertRaisesRegex(bm.MatrixBuildError, "missing --dotnet"):
                bm.prepare_config(
                    out=out_dir, project=_PROJECT_DIR,
                    toolchain_root=tc_no_dotnet["toolchain_root"],
                    kit_dir=kit_dir, kit_pin=kit_pin,
                    content_root=croot,
                )

            bad_croot, _ = _make_content_root(root / "bad_v05", dev_q_salt=b"q-v05-a", ship_q_salt=b"q-v05-b")
            with self.assertRaisesRegex(bm.MatrixBuildError, "do not share identical V05"):
                bm.prepare_config(
                    out=out_dir, project=_PROJECT_DIR,
                    toolchain_root=tc["toolchain_root"],
                    kit_dir=kit_dir, kit_pin=kit_pin,
                    content_root=bad_croot,
                )

            with self.assertRaisesRegex(bm.MatrixBuildError, "pin mismatch"):
                bm.prepare_config(
                    out=out_dir, project=_PROJECT_DIR,
                    toolchain_root=tc["toolchain_root"],
                    kit_dir=kit_dir, kit_pin=kit_pin,
                    content_root=croot,
                    ship_alt_pin="a" * 64,
                )

            existing = root / "already_exists"
            existing.mkdir()
            for bad_out in (existing, _ROOT / "illegal_out_in_repo", croot / "inside_content", Path("C:relative_out")):
                with self.subTest(bad_out=str(bad_out)):
                    with self.assertRaises(bm.MatrixBuildError):
                        bm.prepare_config(
                            out=bad_out, project=_PROJECT_DIR,
                            toolchain_root=tc["toolchain_root"],
                            kit_dir=kit_dir, kit_pin=kit_pin,
                            content_root=croot,
                        )

            cfg_ok = bm.prepare_config(
                out=out_dir, project=_PROJECT_DIR,
                toolchain_root=tc["toolchain_root"],
                kit_dir=kit_dir, kit_pin=kit_pin,
                dev_base=pins["dev-p"][0], dev_base_pin=pins["dev-p"][1],
                dev_alt=pins["dev-q"][0], dev_alt_pin=pins["dev-q"][1],
                ship_base=pins["ship-p"][0], ship_base_pin=pins["ship-p"][1],
                ship_alt=pins["ship-q"][0], ship_alt_pin=pins["ship-q"][1],
            )
            self.assertEqual(bm.build_plan(cfg_ok)["status"], "DRY_RUN_READY")


class BuildMatrixExecutionTests(unittest.TestCase):
    def _make_mock_runner(self, *, fail_stage: str | None = None,
                          corrupt_receipt_pin: bool = False,
                          corrupt_footprint_pin: bool = False,
                          footprint_finding: bool = False,
                          isolation_finding: bool = False,
                          store_payload: bytes | None = None,
                          raw_extra: str | None = None,
                          corrupt_matrix_sha: bool = False):
        invocations: list[list[str]] = []

        def runner(argv: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
            invocations.append(argv)
            script = Path(argv[2]).name

            def arg_after(flag: str) -> str:
                return argv[argv.index(flag) + 1]

            if script == "build_sdk.py":
                if fail_stage == "build_sdk":
                    return subprocess.CompletedProcess(argv, 1, "", "simulated build_sdk error")
                out_dir = Path(arg_after("--out"))
                sdk_dir, sdk_pin = _make_prebuilt_sdk(out_dir.parent / "_tmp_sdk_gen")
                (out_dir / "sdk").parent.mkdir(parents=True, exist_ok=True)
                shutil.copytree(sdk_dir, out_dir / "sdk")
                shutil.copyfile(sdk_dir.parent / "sdk.json", out_dir / "sdk.json")
                return subprocess.CompletedProcess(argv, 0, json.dumps({
                    "sdk": str(out_dir / "sdk"),
                    "sdkJson": str(out_dir / "sdk.json"),
                    "sdkPin": sdk_pin,
                    "files": 10,
                }), "")

            if script == "nova_platform.py" and argv[3] == "export":
                if fail_stage == "export_kit":
                    return subprocess.CompletedProcess(argv, 1, "", "simulated export error")
                out_dir = Path(arg_after("--out"))
                _, kit_pin = tam._build_android_kit(out_dir.parent, tag=out_dir.name)
                return subprocess.CompletedProcess(argv, 0, json.dumps({
                    "target": "android", "kit": kit_pin, "files": 25,
                }), "")

            if script == "nova_platform.py" and argv[3] == "build":
                if fail_stage == "build_app":
                    return subprocess.CompletedProcess(argv, 1, "", "simulated build error")
                pkg_dir = Path(arg_after("--out"))
                backend = arg_after("--backend")
                profile = arg_after("--profile")
                language = arg_after("--language")
                pkg_dir.mkdir(parents=True)
                if (profile, language) == ("shipping", "managed"):
                    # Use an actual Android assembly store so both CLI scanners
                    # see the same APK, including XALZ-only CodeView findings.
                    tas.package(pkg_dir, store_payload or tas.store(), extra=raw_extra)
                    receipt = json.loads((pkg_dir / "receipt.json").read_bytes())
                    receipt["backend"] = backend
                    receipt_bytes = _canonical_bytes(receipt)
                    (pkg_dir / "receipt.json").write_bytes(receipt_bytes)
                    return subprocess.CompletedProcess(argv, 0, json.dumps({
                        "receipt": _sha(receipt_bytes), "buildId": receipt["buildId"], "entry": "NovaGame.apk",
                    }), "")
                (pkg_dir / "app").mkdir()
                (pkg_dir / "app/NovaGame.apk").write_bytes(b"PK\x05\x06" + b"\x00" * 18)
                build_id = _sha(f"{backend}-{profile}-{language}".encode())
                receipt_bytes = _canonical_bytes({
                    "schema": "nova.platform.app.v1",
                    "target": "android",
                    "backend": backend,
                    "profile": profile,
                    "language": language,
                    "buildId": build_id,
                    "entry": "NovaGame.apk",
                })
                (pkg_dir / "receipt.json").write_bytes(receipt_bytes)
                reported_pin = ("0" * 64) if corrupt_receipt_pin else _sha(receipt_bytes)
                return subprocess.CompletedProcess(argv, 0, json.dumps({
                    "receipt": reported_pin, "buildId": build_id, "files": 9, "entry": "NovaGame.apk",
                }), "")

            if script == "verify_apk.py":
                if fail_stage == "verify_apk":
                    return subprocess.CompletedProcess(argv, 1, "", "simulated verify_apk error")
                pin = arg_after("--pin")
                return subprocess.CompletedProcess(argv, 0, json.dumps({
                    "schema": "nova.platform.android.offline_verify.v1",
                    "status": "PASSED_OFFLINE_ONLY",
                    "deviceExecution": "not_run",
                    "receiptPin": pin,
                    "apk": {"apkSha256": _sha((Path(arg_after("--package")) / "app/NovaGame.apk").read_bytes())},
                }), "")

            if script == "check_managed_footprint.py":
                if fail_stage == "check_managed_footprint":
                    return subprocess.CompletedProcess(argv, 1, "", "simulated footprint error")
                pin = arg_after("--pin")
                pkg_name = Path(arg_after("--package")).name
                is_dev_managed = "-development-managed" in pkg_name
                diag_bytes = 4_588_400 if is_dev_managed else 0
                findings = [{
                    "code": "shipping_coreclr_diag_bloat",
                    "severity": "error",
                    "bytes": 4_588_400,
                    "detail": "simulated bloat finding",
                }] if footprint_finding else []
                doc = {
                    "schema": "nova.platform.android.managed_footprint.v1",
                    "status": "PASSED_OFFLINE_ONLY",
                    "deviceExecution": "not_run",
                    "receiptPin": ("e" * 64) if corrupt_footprint_pin else pin,
                    "apkSha256": _sha((Path(arg_after("--package")) / "app/NovaGame.apk").read_bytes()),
                    "totals": {
                        "apkFileBytes": 1_200_000 + diag_bytes,
                        "uncompressedBytes": 2_000_000 + diag_bytes,
                        "compressedBytes": 1_100_000 + (diag_bytes // 2),
                        "entryCount": 20,
                        "nativeLibCount": 10 if "managed" in pkg_name else 1,
                    },
                    "categories": {
                        "hostLibrary": {"count": 1, "uncompressedBytes": 950_000, "compressedBytes": 400_000},
                        "coreClrRuntime": {"count": 7 if "managed" in pkg_name else 0, "uncompressedBytes": 1_000_000 if "managed" in pkg_name else 0, "compressedBytes": 500_000 if "managed" in pkg_name else 0},
                        "coreClrDiagnostics": {"count": 2 if is_dev_managed else 0, "uncompressedBytes": diag_bytes, "compressedBytes": diag_bytes // 2},
                        "assets": {"count": 8, "uncompressedBytes": 10_000, "compressedBytes": 5_000},
                        "other": {"count": 4, "uncompressedBytes": 40_000, "compressedBytes": 20_000},
                    },
                    "coreClrDiagnostics": {
                        "files": [],
                        "uncompressedBytes": diag_bytes,
                        "compressedBytes": diag_bytes // 2,
                        "developmentDiagnosticsPresent": is_dev_managed,
                    },
                    "hostElfDebugSections": [],
                    "findings": findings,
                }
                return subprocess.CompletedProcess(argv, 0, json.dumps(doc), "")

            if script == "check_shipping_isolation.py":
                iso_out = Path(arg_after("--out"))
                iso_out.parent.mkdir(parents=True, exist_ok=True)
                if fail_stage == "check_shipping_isolation":
                    return subprocess.CompletedProcess(argv, 1, "", "simulated isolation error")
                apk = Path(arg_after("--input"))
                if apk.parent.parent.name.endswith("-managed") and not isolation_finding:
                    return bm._default_runner(argv, cwd)
                doc = {
                    "schema": "nova.library.shipping_isolation.v1",
                    "target": "android", "sha256": _sha(apk.read_bytes()),
                    "status": "FAILED" if isolation_finding else "PASSED",
                    "findingCount": int(isolation_finding),
                    "summaryByCategory": {"path": 1} if isolation_finding else {},
                    "findings": [{"ruleId": "LOCAL_WORKSPACE_PATH", "category": "path"}] if isolation_finding else [],
                }
                iso_out.write_bytes(_canonical_bytes(doc))
                return subprocess.CompletedProcess(argv, 0, "", "")

            if script == "check_assembly_store.py":
                if fail_stage == "check_assembly_store":
                    return subprocess.CompletedProcess(argv, 2, "", "simulated store input error")
                return bm._default_runner(argv, cwd)

            if script == "check_android_matrix.py":
                if fail_stage == "check_android_matrix":
                    return subprocess.CompletedProcess(argv, 1, "", "simulated matrix audit error")
                out_path = Path(arg_after("--out"))
                out_path.parent.mkdir(parents=True, exist_ok=True)
                report_bytes = _canonical_bytes({
                    "schema": cam.MATRIX_SCHEMA,
                    "status": "PASSED_OFFLINE_ONLY",
                    "deviceExecution": "not_run",
                    "builds": {},
                })
                out_path.write_bytes(report_bytes)
                reported_sha = ("f" * 64) if corrupt_matrix_sha else _sha(report_bytes)
                return subprocess.CompletedProcess(argv, 0, json.dumps({
                    "sha256": reported_sha,
                    "builds": 8,
                    "status": "PASSED_OFFLINE_ONLY",
                    "deviceExecution": "not_run",
                }), "")

            raise AssertionError(f"unexpected invocation: {argv}")

        return runner, invocations

    def test_mocked_full_8_cell_build_sdk_execution_with_footprint_and_pin_chaining(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tc = _make_fake_toolchain(root)
            croot, _ = _make_content_root(root)
            out_dir = root / "run_full_exec"
            cfg = bm.prepare_config(
                out=out_dir, project=_PROJECT_DIR,
                toolchain_root=tc["toolchain_root"], vma=tc["vma"],
                content_root=croot,
            )
            runner, calls = self._make_mock_runner()
            result = bm.execute_matrix_build(cfg, runner=runner)

            self.assertEqual(result["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(result["deviceExecution"], "not_run")
            self.assertTrue(result["fullMatrix"])
            self.assertEqual(result["stepsExecuted"], 33)
            self.assertEqual(len(calls), 33)
            self.assertEqual(len(result["results"]), 8)
            self.assertEqual(result["matrixAudit"]["builds"], 8)
            self.assertEqual(result["matrixAudit"]["deviceExecution"], "not_run")

            for argv in calls:
                for tok in argv:
                    self.assertFalse(tok.startswith("<") and tok.endswith(">"), f"unresolved token {tok} in {argv}")

            for ckey, info in result["results"].items():
                self.assertEqual(info["apkVerify"]["status"], "PASSED_OFFLINE_ONLY")
                fp = info["managedFootprint"]
                self.assertIsNotNone(fp)
                self.assertEqual(fp["status"], "PASSED_OFFLINE_ONLY")
                self.assertEqual(fp["findingCount"], 0)
                fp_file = Path(fp["reportPath"])
                self.assertTrue(fp_file.is_file())
                self.assertEqual(_sha(fp_file.read_bytes()), fp["reportSha256"])
                if ckey.endswith("/shipping/managed"):
                    store = info["assemblyStore"]
                    self.assertEqual(store["status"], "PASSED")
                    self.assertEqual(store["findingCount"], 0)
                    report = Path(store["reportPath"]).read_bytes()
                    self.assertEqual(_sha(report), store["reportSha256"])
                    self.assertEqual(json.loads(report)["receiptPin"], info["receiptPin"])
                else:
                    self.assertIsNone(info["assemblyStore"])
                if "/shipping/" in ckey:
                    self.assertEqual(fp["coreClrDiagnosticsBytes"], 0)
                    self.assertEqual(info["shippingIsolation"]["status"], "PASSED")
                else:
                    self.assertIsNone(info["shippingIsolation"])
                    if ckey.endswith("/managed"):
                        self.assertEqual(fp["coreClrDiagnosticsBytes"], 4_588_400)

            summary_path = Path(result["summaryPath"])
            self.assertTrue(summary_path.is_file())
            self.assertEqual(_sha(summary_path.read_bytes()), result["summarySha256"])

    def test_blocking_raw_and_expanded_findings_keep_both_reports_and_matrix(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tc = _make_fake_toolchain(root)
            croot, _ = _make_content_root(root)
            kit_dir, kit_pin = tam._build_android_kit(root, tag="kit-checks")
            for label, kwargs, counts in (
                ("hidden", {"store_payload": tas.hidden_path()}, (0, 1)),
                ("overlap", {"store_payload": tas.store(tas.pe(b"/Users/ci/work/example.pdb"))}, (1, 1)),
                ("raw", {"raw_extra": "private.hpp"}, (1, 0)),
            ):
                with self.subTest(case=label):
                    cfg = bm.prepare_config(
                        out=root / label, project=_PROJECT_DIR,
                        toolchain_root=tc["toolchain_root"], content_root=croot,
                        kit_dir=kit_dir, kit_pin=kit_pin,
                    )
                    runner, calls = self._make_mock_runner(**kwargs)
                    with self.assertRaises(bm.ShippingFindingsError) as failed:
                        bm.execute_matrix_build(cfg, runner=runner)
                    summary = failed.exception.summary
                    self.assertEqual(summary["status"], "FAILED")
                    self.assertEqual(summary["deviceExecution"], "not_run")
                    self.assertEqual(len(calls), 31)
                    self.assertEqual(summary["matrixAudit"]["status"], "PASSED_OFFLINE_ONLY")
                    self.assertEqual(_sha(Path(summary["summaryPath"]).read_bytes()), summary["summarySha256"])
                    self.assertEqual([Path(args[2]).name for args in calls].count("check_assembly_store.py"), 2)
                    self.assertEqual([Path(args[2]).name for args in calls].count("check_shipping_isolation.py"), 4)
                    self.assertEqual([Path(args[2]).name for args in calls].count("check_managed_footprint.py"), 8)
                    for backend in ("gles3", "vulkan"):
                        cell = summary["results"][f"{backend}/shipping/managed"]
                        raw = cell["shippingIsolation"]
                        expanded = cell["assemblyStore"]
                        self.assertEqual((raw["findings"], expanded["findingCount"]), counts)
                        self.assertNotIn("findingCount", cell)
                        for item in (raw, expanded, cell["managedFootprint"]):
                            self.assertEqual(_sha(Path(item["reportPath"]).read_bytes()), item["reportSha256"])
                        doc = json.loads(Path(expanded["reportPath"]).read_bytes())
                        self.assertEqual(doc["status"], "FAILED")
                        self.assertEqual(doc["backend"], backend)
                        if label == "hidden":
                            self.assertEqual(doc["assemblyStore"]["findings"][0]["encoding"], "pe-codeview")

    def test_store_protocol_rejects_inconsistent_or_missing_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pin = tas.package(root, tas.store())
            clean = tas.check.audit_package(root, pin)
            result = {
                "receiptPin": pin, "apkVerify": {"apkSha256": clean["apkSha256"]},
                "shippingIsolation": {"status": "PASSED", "findings": 0, "summaryByCategory": {}},
            }
            path = root / "store.json"
            cell = "gles3/shipping/managed"
            for key, value in (
                ("schema", "invalid"), ("status", "FAILED"), ("deviceExecution", "passed"),
                ("backend", "vulkan"), ("profile", "development"), ("language", "native"),
                ("receiptPin", "1" * 64), ("apkSha256", "2" * 64),
                ("shippingIsolation", None), ("shippingIsolation.status", "FAILED"),
                ("shippingIsolation.findingCount", 1), ("shippingIsolation.summaryByCategory", {"path": 1}),
                ("assemblyStore", None), ("assemblyStore.status", "FAILED"),
                ("assemblyStore.findingCount", 1), ("assemblyStore.findingCount", False),
                ("assemblyStore.findings", [{}]), ("assemblyStore.assemblies", {}),
                ("assemblyStore.sha256", None), ("assemblyStore.member", "wrong"),
                ("assemblyStore.version", 123), ("assemblyStore.expandedBytes", 0),
            ):
                with self.subTest(field=key, value=value):
                    doc = deepcopy(clean)
                    parent, sep, field = key.rpartition(".")
                    (doc[parent] if sep else doc)[field] = value
                    with self.assertRaises(bm.MatrixBuildError):
                        bm._assembly_summary(doc, path, cell, result, 0)
                    self.assertFalse(path.exists())
            with self.assertRaises(bm.MatrixBuildError):
                bm._assembly_summary(clean, path, cell, result, 1)
            for text in ("", "invalid", "[]", '{"ok":true,"ok":false}', '{"count":NaN}'):
                with self.subTest(stdout=text), self.assertRaises(bm.MatrixBuildError):
                    bm._parse_stdout_json(subprocess.CompletedProcess([], 1, text, ""), "store")
            self.assertFalse(path.exists())
            self.assertEqual(bm._assembly_summary(clean, path, cell, result, 0)["status"], "PASSED")

            raw_path = root / "isolation.json"
            raw = bm.csi.audit_android_apk(root / "app/NovaGame.apk")
            for key, value in (
                ("target", "windows"), ("schema", "invalid"), ("sha256", "0" * 64),
                ("findingCount", True), ("findings", None), ("summaryByCategory", {"path": 1}),
            ):
                with self.subTest(raw=key):
                    raw_path.write_bytes(_canonical_bytes({**raw, key: value}))
                    with self.assertRaises(bm.MatrixBuildError):
                        bm._isolation_summary(raw_path, cell, clean["apkSha256"], 0)
            raw_path.write_bytes(_canonical_bytes(raw))
            with self.assertRaises(bm.MatrixBuildError):
                bm._isolation_summary(raw_path, cell, clean["apkSha256"], 1)
            self.assertEqual(bm._isolation_summary(raw_path, cell, clean["apkSha256"], 0)["status"], "PASSED")
            runtime = {"manifestSha256": "a" * 64}
            raw["runtimeProvenance"] = runtime
            raw_path.write_bytes(_canonical_bytes(raw))
            for wrong in (None, "b" * 64):
                with self.assertRaises(bm.MatrixBuildError):
                    bm._isolation_summary(raw_path, cell, clean["apkSha256"], 0, wrong)
            result["shippingIsolation"] = bm._isolation_summary(raw_path, cell, clean["apkSha256"], 0, "a" * 64)
            clean["shippingIsolation"]["runtimeProvenance"] = runtime
            clean["assemblyStore"]["runtimeProvenance"] = {"manifestSha256": "b" * 64}
            with self.assertRaises(bm.MatrixBuildError):
                bm._assembly_summary(clean, root / "mismatch.json", cell, result, 0)
            clean["assemblyStore"]["runtimeProvenance"] = runtime
            bm._assembly_summary(clean, root / "matched.json", cell, result, 0)

    def test_mocked_partial_cells_execution(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tc = _make_fake_toolchain(root)
            croot, _ = _make_content_root(root)
            kit_dir, kit_pin = tam._build_android_kit(root, tag="kit-partial")
            out_dir = root / "run_partial_exec"
            cfg = bm.prepare_config(
                out=out_dir, project=_PROJECT_DIR,
                cells_spec="vulkan/shipping/native,gles3/development/native",
                toolchain_root=tc["toolchain_root"],
                kit_dir=kit_dir, kit_pin=kit_pin,
                content_root=croot,
            )
            runner, calls = self._make_mock_runner()
            result = bm.execute_matrix_build(cfg, runner=runner)

            self.assertEqual(result["status"], "PASSED_PARTIAL_OFFLINE_ONLY")
            self.assertEqual(result["deviceExecution"], "not_run")
            self.assertFalse(result["fullMatrix"])
            self.assertEqual(result["matrixAudit"]["status"], "SKIPPED_PARTIAL_MATRIX")
            self.assertEqual(len(calls), 7)

    def test_mocked_execution_fail_closed_negatives_and_restore(self):
        cases = [
            ("fail_build_app", {"fail_stage": "build_app"}),
            ("fail_verify_apk", {"fail_stage": "verify_apk"}),
            ("fail_footprint_exit", {"fail_stage": "check_managed_footprint"}),
            ("fail_footprint_finding", {"footprint_finding": True}),
            ("corrupt_footprint_pin", {"corrupt_footprint_pin": True}),
            ("fail_isolation_exit", {"fail_stage": "check_shipping_isolation"}),
            ("fail_isolation_findings", {"isolation_finding": True}),
            ("fail_store_input", {"fail_stage": "check_assembly_store"}),
            ("corrupt_receipt_pin", {"corrupt_receipt_pin": True}),
            ("corrupt_matrix_sha", {"corrupt_matrix_sha": True}),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tc = _make_fake_toolchain(root)
            croot, _ = _make_content_root(root)
            kit_dir, kit_pin = tam._build_android_kit(root, tag="kit-fail")

            for label, kwargs in cases:
                with self.subTest(case=label):
                    cfg = bm.prepare_config(
                        out=root / f"out_{label}", project=_PROJECT_DIR,
                        toolchain_root=tc["toolchain_root"],
                        kit_dir=kit_dir, kit_pin=kit_pin,
                        content_root=croot,
                    )
                    runner, _ = self._make_mock_runner(**kwargs)
                    with self.assertRaises(bm.MatrixBuildError):
                        bm.execute_matrix_build(cfg, runner=runner)

            cfg_ok = bm.prepare_config(
                out=root / "out_restore", project=_PROJECT_DIR,
                toolchain_root=tc["toolchain_root"],
                kit_dir=kit_dir, kit_pin=kit_pin,
                content_root=croot,
            )
            runner_ok, _ = self._make_mock_runner()
            res = bm.execute_matrix_build(cfg_ok, runner=runner_ok)
            self.assertEqual(res["status"], "PASSED_OFFLINE_ONLY")


class BuildMatrixCompareDirTests(unittest.TestCase):
    def test_compare_dir_sdk3_vs_sdk4_improvement_regression_and_cli_determinism(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            sdk3_apps = root / "run-sdk-3" / "apps"
            sdk4_apps = root / "run-sdk-4" / "apps"
            sdk3_apps.mkdir(parents=True)
            sdk4_apps.mkdir(parents=True)

            # Baseline (sdk-3): shipping managed has CoreCLR diag bloat + sources.json leak;
            # shipping native has sources.json leak; dev managed preserves diag libs cleanly.
            _make_synthetic_compare_package(
                sdk3_apps, "apk-vulkan-shipping-managed",
                backend="vulkan", profile="shipping", language="managed",
                include_diag_libs=True, leak_sources_json_rodata=True,
            )
            _make_synthetic_compare_package(
                sdk3_apps, "apk-vulkan-shipping-native",
                backend="vulkan", profile="shipping", language="native",
                include_diag_libs=False, leak_sources_json_rodata=True, extra_host_pad=256,
            )
            _make_synthetic_compare_package(
                sdk3_apps, "apk-gles3-development-managed",
                backend="gles3", profile="development", language="managed",
                include_diag_libs=True, leak_sources_json_rodata=False,
            )

            # Candidate (sdk-4): strips CoreCLR diag libs in shipping + strips sources.json rodata;
            # adds gles3/shipping/native.
            _make_synthetic_compare_package(
                sdk4_apps, "apk-vulkan-shipping-managed",
                backend="vulkan", profile="shipping", language="managed",
                include_diag_libs=False, leak_sources_json_rodata=False,
            )
            _make_synthetic_compare_package(
                sdk4_apps, "apk-vulkan-shipping-native",
                backend="vulkan", profile="shipping", language="native",
                include_diag_libs=False, leak_sources_json_rodata=False, extra_host_pad=0,
            )
            _make_synthetic_compare_package(
                sdk4_apps, "apk-gles3-development-managed",
                backend="gles3", profile="development", language="managed",
                include_diag_libs=True, leak_sources_json_rodata=False,
            )
            _make_synthetic_compare_package(
                sdk4_apps, "apk-gles3-shipping-native",
                backend="gles3", profile="shipping", language="native",
                include_diag_libs=False, leak_sources_json_rodata=False,
            )

            diff = bm.compare_matrix_dirs(root / "run-sdk-3", root / "run-sdk-4")
            self.assertEqual(diff["schema"], bm.DIFF_SCHEMA)
            self.assertEqual(diff["deviceExecution"], "not_run")
            self.assertEqual(diff["verdict"], "IMPROVED")
            self.assertEqual(diff["summary"]["comparedCells"], 3)
            self.assertEqual(diff["summary"]["addedCells"], ["gles3/shipping/native"])
            self.assertEqual(diff["summary"]["removedCells"], [])
            self.assertEqual(diff["summary"]["regressedCells"], [])
            self.assertEqual(
                diff["summary"]["improvedCells"],
                ["vulkan/shipping/managed", "vulkan/shipping/native"],
            )
            self.assertLess(diff["summary"]["totalApkFileBytesDelta"], 0)
            self.assertLess(diff["summary"]["totalCoreClrDiagnosticsBytesDelta"], 0)
            self.assertEqual(diff["summary"]["totalFootprintFindingsBaseline"], 1)
            self.assertEqual(diff["summary"]["totalFootprintFindingsCandidate"], 0)
            self.assertEqual(diff["summary"]["totalIsolationFindingsBaseline"], 2)
            self.assertEqual(diff["summary"]["totalIsolationFindingsCandidate"], 0)

            vm_delta = diff["cells"]["vulkan/shipping/managed"]["delta"]
            self.assertEqual(vm_delta["footprintFindingsResolved"], ["shipping_coreclr_diag_bloat"])
            self.assertEqual(vm_delta["footprintFindingsAdded"], [])
            self.assertEqual(vm_delta["isolationFindingsDelta"], -1)
            self.assertTrue(vm_delta["improved"])
            self.assertFalse(vm_delta["regressed"])

            # Reversed comparison (sdk-4 -> sdk-3) MUST detect REGRESSION
            reg = bm.compare_matrix_dirs(root / "run-sdk-4", root / "run-sdk-3")
            self.assertEqual(reg["verdict"], "REGRESSION")
            self.assertEqual(reg["summary"]["removedCells"], ["gles3/shipping/native"])
            self.assertEqual(
                reg["summary"]["regressedCells"],
                ["vulkan/shipping/managed", "vulkan/shipping/native"],
            )
            self.assertEqual(
                reg["cells"]["vulkan/shipping/managed"]["delta"]["footprintFindingsAdded"],
                ["shipping_coreclr_diag_bloat"],
            )

            # Identical comparison is UNCHANGED
            same = bm.compare_matrix_dirs(root / "run-sdk-4", root / "run-sdk-4")
            self.assertEqual(same["verdict"], "UNCHANGED")
            self.assertEqual(same["summary"]["totalApkFileBytesDelta"], 0)

            # CLI determinism + --out + --fail-on-regression exit codes
            script = _HERE / "build_matrix.py"
            diff_out = root / "diff.json"
            p1 = subprocess.run(
                [sys.executable, "-B", str(script),
                 "--compare-dir", str(root / "run-sdk-3"), str(root / "run-sdk-4"),
                 "--out", str(diff_out), "--fail-on-regression"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p1.returncode, 0, p1.stderr)
            p2 = subprocess.run(
                [sys.executable, "-B", str(script),
                 "--compare-dir", str(root / "run-sdk-3"), str(root / "run-sdk-4")],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p2.returncode, 0, p2.stderr)
            self.assertEqual(p1.stdout, p2.stdout)
            self.assertEqual(diff_out.read_text(encoding="utf-8"), p1.stdout)

            p_reg = subprocess.run(
                [sys.executable, "-B", str(script),
                 "--compare-dir", str(root / "run-sdk-4"), str(root / "run-sdk-3"),
                 "--fail-on-regression"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p_reg.returncode, 1)
            self.assertEqual(json.loads(p_reg.stdout)["verdict"], "REGRESSION")

            # Duplicate cell in a flat dir must fail closed unless narrowed by glob
            dup_dir = root / "dup_flat"
            dup_dir.mkdir()
            _make_synthetic_compare_package(dup_dir, "a1", backend="gles3", profile="shipping", language="native")
            _make_synthetic_compare_package(dup_dir, "a2", backend="gles3", profile="shipping", language="native")
            with self.assertRaisesRegex(bm.MatrixBuildError, "duplicate packages for cell"):
                bm.compare_matrix_dirs(dup_dir, root / "run-sdk-4")
            narrowed = bm.compare_matrix_dirs(dup_dir, root / "run-sdk-4", baseline_glob="a1")
            self.assertEqual(narrowed["summary"]["comparedCells"], 1)


class BuildMatrixLiveReadOnlyDryRunTests(unittest.TestCase):
    def test_optional_readonly_dry_run_and_compare_dir_against_real_novaruns(self):
        required = (
            _REAL_TOOLCHAIN / "android-sdk",
            _REAL_TOOLCHAIN / "jdk",
            _REAL_TOOLCHAIN / "dotnet",
            _REAL_RUN_ROOT / "kit-4/kit.json",
            _REAL_RUN_ROOT / "sdk-3/sdk.json",
            _REAL_RUN_ROOT / "content-1/dev-p/current.json",
            _REAL_RUN_ROOT / "content-1/ship-q/current.json",
            _REAL_RUN_ROOT / "apk4-gles3-dm/src/project",
            _REAL_RUN_ROOT / "apk3-gles3-sn/receipt.json",
            _REAL_RUN_ROOT / "apk4-vulkan-sm/receipt.json",
        )
        if not all(p.exists() for p in required):
            self.skipTest("real F:/NovaRuns LBPORT-04-toolchain / LBSHIP04-android artifacts not present")

        # Snapshot top-level entries before tests to prove strictly read-only behavior
        tc_before = sorted(p.name for p in _REAL_TOOLCHAIN.iterdir())
        run_before = sorted(p.name for p in _REAL_RUN_ROOT.iterdir())

        kit4_dir = _REAL_RUN_ROOT / "kit-4"
        kit4_pin = _sha((kit4_dir / "kit.json").read_bytes())
        sdk3_dir = _REAL_RUN_ROOT / "sdk-3/sdk"
        sdk3_pin = _sha((_REAL_RUN_ROOT / "sdk-3/sdk.json").read_bytes())
        content_root = _REAL_RUN_ROOT / "content-1"
        lf_project = _REAL_RUN_ROOT / "apk4-gles3-dm/src/project"
        script = _HERE / "build_matrix.py"

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)

            # 1) Read-only dry-run reusing pinned kit-4 across all 8 cells (31 steps)
            out_kit4 = tmp_root / "dryrun_kit4"
            p_kit4 = subprocess.run([
                sys.executable, "-B", str(script),
                "--out", str(out_kit4),
                "--project", str(lf_project),
                "--toolchain-root", str(_REAL_TOOLCHAIN),
                "--kit", str(kit4_dir), "--kit-pin", kit4_pin,
                "--content-root", str(content_root),
                "--skip-template-check",
                "--dry-run",
            ], capture_output=True, text=True, check=False)
            self.assertEqual(p_kit4.returncode, 0, p_kit4.stderr)
            plan_kit4 = json.loads(p_kit4.stdout)
            self.assertEqual(plan_kit4["status"], "DRY_RUN_READY")
            self.assertEqual(plan_kit4["deviceExecution"], "not_run")
            self.assertEqual(plan_kit4["sdkMode"], "reuse_kit")
            self.assertEqual(len(plan_kit4["cells"]), 8)
            self.assertEqual(len(plan_kit4["steps"]), 31)
            self.assertEqual(plan_kit4["pins"]["kitPin"], kit4_pin)
            self.assertFalse(out_kit4.exists())

            # 2) Read-only dry-run reusing pinned sdk-3 across all 8 cells (32 steps)
            out_sdk3 = tmp_root / "dryrun_sdk3"
            p_sdk3 = subprocess.run([
                sys.executable, "-B", str(script),
                "--out", str(out_sdk3),
                "--project", str(_PROJECT_DIR),
                "--toolchain-root", str(_REAL_TOOLCHAIN),
                "--sdk", str(sdk3_dir), "--sdk-pin", sdk3_pin,
                "--content-root", str(content_root),
                "--dry-run",
            ], capture_output=True, text=True, check=False)
            self.assertEqual(p_sdk3.returncode, 0, p_sdk3.stderr)
            plan_sdk3 = json.loads(p_sdk3.stdout)
            self.assertEqual(plan_sdk3["status"], "DRY_RUN_READY")
            self.assertEqual(plan_sdk3["sdkMode"], "reuse_sdk")
            self.assertEqual(len(plan_sdk3["steps"]), 32)
            self.assertEqual(plan_sdk3["pins"]["sdkPin"], sdk3_pin)
            self.assertFalse(out_sdk3.exists())

            # 3) Negative: wrong --kit-pin against real kit-4 must fail closed
            p_bad = subprocess.run([
                sys.executable, "-B", str(script),
                "--out", str(tmp_root / "dryrun_bad_pin"),
                "--project", str(lf_project),
                "--toolchain-root", str(_REAL_TOOLCHAIN),
                "--kit", str(kit4_dir), "--kit-pin", "0" * 64,
                "--content-root", str(content_root),
                "--skip-template-check",
                "--dry-run",
            ], capture_output=True, text=True, check=False)
            self.assertEqual(p_bad.returncode, 1)

            # 4) Read-only --compare-dir on real LBSHIP04-android APKs (apk3-* vs apk4-*)
            diff_file = tmp_root / "real_diff.json"
            p_cmp = subprocess.run([
                sys.executable, "-B", str(script),
                "--compare-dir", str(_REAL_RUN_ROOT), str(_REAL_RUN_ROOT),
                "--baseline-glob", "apk3-*",
                "--candidate-glob", "apk4-*",
                "--out", str(diff_file),
            ], capture_output=True, text=True, check=False)
            self.assertEqual(p_cmp.returncode, 0, p_cmp.stderr)
            real_diff = json.loads(p_cmp.stdout)
            self.assertEqual(real_diff["schema"], bm.DIFF_SCHEMA)
            self.assertEqual(real_diff["deviceExecution"], "not_run")
            self.assertEqual(real_diff["baseline"]["cellCount"], 2)
            self.assertEqual(real_diff["candidate"]["cellCount"], 2)
            # Historical apk4-vulkan-sm surfaces the #39 shipping_coreclr_diag_bloat (4,588,400 B)
            sm_cell = real_diff["cells"]["vulkan/shipping/managed"]["candidate"]
            self.assertEqual(sm_cell["footprint"]["findingCodes"], ["shipping_coreclr_diag_bloat"])
            self.assertEqual(sm_cell["footprint"]["coreClrDiagnosticsBytes"], 4_588_400)
            # Historical apk3-gles3-sn / apk3-vulkan-sn surface 0 footprint findings & 1 DEV_SOURCE_MAP_REF finding
            sn_cell = real_diff["cells"]["gles3/shipping/native"]["baseline"]
            self.assertEqual(sn_cell["footprint"]["findingCount"], 0)
            self.assertEqual(sn_cell["shippingIsolation"]["ruleCounts"], {"DEV_SOURCE_MAP_REF": 1})

            # 5) Read-only --compare-dir comparing apk-gles3-sn-2 vs apk3-gles3-sn (same cell!)
            if (_REAL_RUN_ROOT / "apk-gles3-sn-2/receipt.json").is_file():
                p_same_cell = subprocess.run([
                    sys.executable, "-B", str(script),
                    "--compare-dir", str(_REAL_RUN_ROOT), str(_REAL_RUN_ROOT),
                    "--baseline-glob", "apk-gles3-sn-2",
                    "--candidate-glob", "apk3-gles3-sn",
                ], capture_output=True, text=True, check=False)
                self.assertEqual(p_same_cell.returncode, 0, p_same_cell.stderr)
                same_diff = json.loads(p_same_cell.stdout)
                self.assertEqual(same_diff["summary"]["comparedCells"], 1)
                self.assertEqual(same_diff["cells"]["gles3/shipping/native"]["status"], "COMPARED")

        # Prove F:/NovaRuns was not modified
        self.assertEqual(sorted(p.name for p in _REAL_TOOLCHAIN.iterdir()), tc_before)
        self.assertEqual(sorted(p.name for p in _REAL_RUN_ROOT.iterdir()), run_before)


if __name__ == "__main__":
    unittest.main()
