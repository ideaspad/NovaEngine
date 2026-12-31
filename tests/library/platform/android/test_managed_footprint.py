"""Offline unit, negative, policy, and read-only live tests for Android managed footprint & Wave 2 builder fixes."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
_BUILDER = _ROOT / "tools/project_builder"
_REAL_CSPROJ = _ROOT / "engine/modules/managed/android/NovaAndroid.csproj"
_REAL_MANIFEST = _ROOT / "templates/library/android/AndroidManifest.xml"

for p in (_HERE, _BUILDER, _HERE.parents[1] / "audit"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import check_managed_footprint as cmf
from nova_builder import platform_android
from historical_inputs import android_inputs

_REAL_LBSHIP04 = android_inputs()[0]


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _make_arm64_elf(markers: list[bytes], *, sections: list[str] | None = None) -> bytes:
    """Build a valid 64-bit little-endian AArch64 ELF, optionally with a real section header table."""
    payload = b"\x00" + b"\x00".join(markers) + b"\x00"
    if not sections:
        hdr = bytearray(64)
        hdr[0:4] = b"\x7fELF"
        hdr[4] = 2  # ELFCLASS64
        hdr[5] = 1  # ELFDATA2LSB
        hdr[18:20] = b"\xb7\x00"  # EM_AARCH64
        return bytes(hdr) + payload

    shstr = bytearray(b"\x00")
    offsets: list[int] = [0]
    all_names = list(sections) + [".shstrtab"]
    for name in all_names:
        offsets.append(len(shstr))
        shstr.extend(name.encode("utf-8") + b"\x00")

    shstr_offset = 64 + len(payload)
    shoff = shstr_offset + len(shstr)
    # 1 null section + len(all_names) sections; shstrtab is the last one
    shnum = 1 + len(all_names)
    shstrndx = shnum - 1

    hdr = bytearray(64)
    hdr[0:4] = b"\x7fELF"
    hdr[4] = 2
    hdr[5] = 1
    hdr[18:20] = b"\xb7\x00"
    struct.pack_into("<Q", hdr, 40, shoff)
    struct.pack_into("<HHH", hdr, 58, 64, shnum, shstrndx)

    table = bytearray(64 * shnum)
    for idx, name_off in enumerate(offsets[1:], 1):
        struct.pack_into("<I", table, idx * 64, name_off)
        if idx == shstrndx:
            struct.pack_into("<QQ", table, idx * 64 + 24, shstr_offset, len(shstr))

    return bytes(hdr) + payload + bytes(shstr) + bytes(table)


def _make_package(
    root: Path,
    name: str,
    *,
    backend: str = "vulkan",
    profile: str = "shipping",
    language: str = "managed",
    include_diag_libs: bool = False,
    diag_libs: tuple[str, ...] = ("libmscordaccore.so", "libmscordbi.so"),
    host_sections: list[str] | None = None,
    extra_entries: dict[str, bytes] | None = None,
    omit_coreclr: bool = False,
) -> tuple[Path, str]:
    pkg = root / name
    app = pkg / "app"
    (app / "p").mkdir(parents=True)
    (app / "q").mkdir(parents=True)

    files_map: dict[str, str] = {}
    slots = {
        "p": {
            "delivery.json": b'{"slot":"p","target":"android"}',
            "catalog.json": b'{"catalog":"p"}',
            "startup.pack": b"NPK1p-s",
            "onDemand.pack": b"NPK1p-o",
        },
        "q": {
            "delivery.json": b'{"slot":"q","target":"android"}',
            "catalog.json": b'{"catalog":"q"}',
            "startup.pack": b"NPK1q-s",
            "onDemand.pack": b"NPK1q-o",
        },
    }
    for slot, items in slots.items():
        for fname, raw in items.items():
            (app / slot / fname).write_bytes(raw)
            files_map[f"{slot}/{fname}"] = _sha(raw)

    build_id = _sha(f"{name}-{backend}-{profile}-{language}".encode("ascii"))
    host_elf = _make_arm64_elf(
        [build_id.encode("ascii"), files_map["p/delivery.json"].encode("ascii"), files_map["q/delivery.json"].encode("ascii")],
        sections=host_sections,
    )

    apk_path = app / "NovaGame.apk"
    with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("lib/arm64-v8a/libnova_android_host.so", host_elf)
        if language == "managed" and not omit_coreclr:
            zf.writestr("lib/arm64-v8a/libcoreclr.so", _make_arm64_elf([b"coreclr"] * 50))
            zf.writestr("lib/arm64-v8a/libclrjit.so", _make_arm64_elf([b"clrjit"] * 40))
            zf.writestr("lib/arm64-v8a/libassemblies.arm64-v8a.blob.so", _make_arm64_elf([b"asm"] * 30))
        if include_diag_libs:
            for lib in diag_libs:
                zf.writestr(f"lib/arm64-v8a/{lib}", _make_arm64_elf([lib.encode("ascii")] * 100))
        for slot, items in slots.items():
            for fname, raw in items.items():
                zf.writestr(f"assets/{slot}/{fname}", raw)
        if extra_entries:
            for k, v in extra_entries.items():
                zf.writestr(k, v)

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
        "content": {
            "p": {"delivery": files_map["p/delivery.json"]},
            "q": {"delivery": files_map["q/delivery.json"]},
        },
        "files": files_map,
    }
    raw_receipt = (json.dumps(receipt, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    (pkg / "receipt.json").write_bytes(raw_receipt)
    return pkg, _sha(raw_receipt)


def _make_fake_android_tools(root: Path) -> dict[str, Path]:
    sdk = root / "android-sdk"
    bt = sdk / "build-tools/36.0.0"
    bt.mkdir(parents=True)
    for name in ("aapt2.exe", "aapt2", "zipalign.exe", "zipalign", "apksigner.bat", "apksigner"):
        (bt / name).write_bytes(b"stub")
    jar = sdk / "platforms/android-36/android.jar"
    jar.parent.mkdir(parents=True)
    jar.write_bytes(b"jar")
    java = root / "jdk"
    (java / "bin").mkdir(parents=True)
    for name in ("keytool.exe", "keytool"):
        (java / "bin" / name).write_bytes(b"stub")
    dotnet_dir = root / "dotnet"
    dotnet_dir.mkdir(parents=True)
    dotnet = dotnet_dir / ("dotnet.exe" if sys.platform == "win32" else "dotnet")
    dotnet.write_bytes(b"stub")
    return {"android_sdk": sdk, "java": java, "dotnet": dotnet}


class PlatformAndroidWave2BugfixTests(unittest.TestCase):
    def test_native_apk_asserts_uses_feature_replacement_matched(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools = _make_fake_android_tools(root)
            source = root / "src"
            (source / "android").mkdir(parents=True)
            # Broken manifest lacking the expected GLES3 uses-feature line
            (source / "android/AndroidManifest.xml").write_text(
                '<manifest package="org.novaengine.library"><application /></manifest>\n',
                encoding="utf-8",
            )
            work = root / "work"
            output = root / "out"
            work.mkdir()
            for slot in ("p", "q"):
                (output / slot).mkdir(parents=True)
                for fn in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                    (output / slot / fn).write_bytes(b"x")
            so_path = work / "libnova_android_host.so"
            so_path.write_bytes(b"\x7fELF")

            for backend in ("vulkan", "gles3"):
                with self.subTest(backend=backend), self.assertRaisesRegex(ValueError, "GLES3 <uses-feature>"):
                    platform_android._package_native_apk(
                        source, work, output, so_path, backend, tools["android_sdk"], tools["java"], {},
                    )

            # Duplicate uses-feature also fails closed
            real = _REAL_MANIFEST.read_text(encoding="utf-8")
            dup = real.replace(
                platform_android._GLES3_USES_FEATURE,
                platform_android._GLES3_USES_FEATURE + "\n  " + platform_android._GLES3_USES_FEATURE,
                1,
            )
            (source / "android/AndroidManifest.xml").write_text(dup, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "GLES3 <uses-feature>"):
                platform_android._package_native_apk(
                    source, work, output, so_path, "vulkan", tools["android_sdk"], tools["java"], {},
                )

    def test_managed_apk_injects_backend_feature_development_flag_and_uses_managed_env_for_apksigner(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools = _make_fake_android_tools(root)
            lang_sdk = root / "nova-sdk"
            (lang_sdk / "language/share/NovaLanguage").mkdir(parents=True)
            for cs in ("Nova.Language.cs", "Nova.Language.g.cs"):
                (lang_sdk / "language/share/NovaLanguage" / cs).write_text("// cs\n", encoding="utf-8")

            source = root / "src"
            (source / "managed").mkdir(parents=True)
            (source / "project").mkdir(parents=True)
            shutil.copyfile(_REAL_CSPROJ, source / "managed/NovaAndroid.csproj")
            (source / "managed/MainActivity.cs").write_text("// MainActivity\n", encoding="utf-8")
            (source / "project/Game.cs").write_text("// Game\n", encoding="utf-8")

            for backend, development in (("vulkan", False), ("gles3", True)):
                case = root / ("中文 工作区" if development else "case") / f"{backend}_{development}"
                work = case / "work"
                output = case / "out"
                work.mkdir(parents=True)
                for slot in ("p", "q"):
                    (output / slot).mkdir(parents=True)
                    for fn in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                        (output / slot / fn).write_bytes(b"data")
                so_path = work / "libnova_android_host.so"
                so_path.write_bytes(b"\x7fELF")

                invoked: list[tuple[str, list[str], dict]] = []

                def fake_invoke(_w, env, label, cmd, cwd=None):
                    invoked.append((label, list(cmd), dict(env)))
                    if label == "dotnet-publish":
                        self.assertEqual(cwd / "NovaAndroid.csproj", Path(cmd[2]))
                        self.assertTrue((cwd / "AndroidManifest.xml").is_file())
                        (cwd / "obj").mkdir()
                        (cwd / "obj/project.assets.json").write_bytes(backend.encode())
                        (work / "managed-publish/org.novaengine.library-Signed.apk").write_bytes(b"apk-" + backend.encode())
                    return "ok"

                base_env = {"PATH": "/usr/bin"}
                with self.subTest(backend=backend, development=development), \
                        patch.object(platform_android, "_invoke", side_effect=fake_invoke):
                    apk = platform_android._package_managed_apk(
                        source, lang_sdk, work, output, so_path,
                        dict(tools, backend=backend), base_env,
                        backend=backend, development=development,
                    )

                self.assertEqual(apk.read_bytes(), b"apk-" + backend.encode())
                self.assertEqual((work / "managed-app/obj/project.assets.json").read_bytes(), backend.encode())
                self.assertEqual([x[0] for x in invoked], ["dotnet-publish", "apksigner-verify"])
                dotnet_cmd, dotnet_env = invoked[0][1], invoked[0][2]
                verify_env = invoked[1][2]

                # apksigner-verify MUST receive managed_env (with JAVA_HOME/bin on PATH and DOTNET_ROOT)
                self.assertEqual(verify_env, dotnet_env)
                self.assertIn(str(tools["java"] / "bin"), verify_env["PATH"])
                self.assertEqual(verify_env["DOTNET_ROOT"], str(tools["dotnet"].parent))

                # dotnet command passes backend, development profile, and AndroidManifest.xml
                self.assertIn(f"-p:NovaBackend={backend}", dotnet_cmd)
                self.assertIn(f"-p:NovaDevelopment={'true' if development else 'false'}", dotnet_cmd)
                self.assertIn("-p:AndroidManifest=AndroidManifest.xml", dotnet_cmd)

                # Generated managed AndroidManifest.xml contains exact backend <uses-feature>
                manifest_xml = (work / "managed-app/AndroidManifest.xml").read_text(encoding="utf-8")
                if backend == "vulkan":
                    self.assertIn('android:name="android.hardware.vulkan.version"', manifest_xml)
                    self.assertIn('android:version="0x401000"', manifest_xml)
                    self.assertNotIn("glEsVersion", manifest_xml)
                else:
                    self.assertIn('android:glEsVersion="0x00030000"', manifest_xml)
                    self.assertNotIn("android.hardware.vulkan.version", manifest_xml)

    def test_real_nova_android_csproj_shipping_strip_policy(self):
        policy = cmf.inspect_csproj_policy(_REAL_CSPROJ)
        self.assertEqual(policy["excludedStems"], ["libmscordaccore", "libmscordbi"])
        self.assertEqual(policy["stripTarget"], "_NovaStripShippingCoreClrDiagnostics")
        self.assertTrue(policy["shippingDisablesDebugSymbols"])
        self.assertTrue(policy["manifestWired"])

        # Negative: csproj missing libmscordbi exclusion fails closed
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "Bad.csproj"
            bad.write_text(_REAL_CSPROJ.read_text(encoding="utf-8").replace("libmscordbi", "libother"), encoding="utf-8")
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "libmscordbi"):
                cmf.inspect_csproj_policy(bad)


class ManagedFootprintAuditorTests(unittest.TestCase):
    def test_valid_shipping_dev_and_native_footprints(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Clean shipping managed APK (no libmscordaccore/libmscordbi, no .debug sections)
            ship_pkg, ship_pin = _make_package(
                root, "ship_clean", backend="vulkan", profile="shipping", language="managed",
                include_diag_libs=False, host_sections=[".text", ".rodata", ".dynsym"],
            )
            res_ship = cmf.audit_package(ship_pkg, ship_pin)
            self.assertEqual(res_ship["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(res_ship["deviceExecution"], "not_run")
            self.assertEqual(res_ship["findings"], [])
            self.assertEqual(res_ship["coreClrDiagnostics"]["uncompressedBytes"], 0)
            self.assertEqual(res_ship["hostElfDebugSections"], [])

            # Clean development managed APK (preserves libmscordaccore & libmscordbi)
            dev_pkg, dev_pin = _make_package(
                root, "dev_clean", backend="gles3", profile="development", language="managed",
                include_diag_libs=True, host_sections=[".text", ".debug_info", ".debug_line"],
            )
            res_dev = cmf.audit_package(dev_pkg, dev_pin, require_dev_diagnostics=True)
            self.assertEqual(res_dev["status"], "PASSED_OFFLINE_ONLY")
            self.assertTrue(res_dev["coreClrDiagnostics"]["developmentDiagnosticsPresent"])
            self.assertGreater(res_dev["coreClrDiagnostics"]["uncompressedBytes"], 0)
            self.assertEqual(len(res_dev["coreClrDiagnostics"]["files"]), 2)

            # Clean native shipping APK
            nat_pkg, nat_pin = _make_package(
                root, "nat_clean", backend="vulkan", profile="shipping", language="native",
                include_diag_libs=False, host_sections=[".text", ".rodata"],
            )
            res_nat = cmf.audit_package(nat_pkg, nat_pin)
            self.assertEqual(res_nat["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(res_nat["categories"]["coreClrRuntime"]["count"], 0)

    def test_negative_bloat_debug_and_contamination_rejections_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1. Shipping managed with both libmscordaccore.so & libmscordbi.so
            p1, pin1 = _make_package(root, "ship_both_diag", profile="shipping", language="managed", include_diag_libs=True)
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "shipping_coreclr_diag_bloat"):
                cmf.audit_package(p1, pin1)
            rep1 = cmf.audit_package(p1, pin1, fail_on_findings=False)
            self.assertEqual(rep1["status"], "FAILED_OFFLINE_ONLY")
            self.assertEqual(rep1["findings"][0]["code"], "shipping_coreclr_diag_bloat")
            self.assertEqual(len(rep1["findings"][0]["files"]), 2)

            # 2. Shipping managed with only libmscordaccore.so or only libmscordbi.so
            for single in (("libmscordaccore.so",), ("libmscordbi.so",)):
                ps, pins = _make_package(
                    root, f"ship_{single[0]}", profile="shipping", language="managed",
                    include_diag_libs=True, diag_libs=single,
                )
                with self.subTest(single=single[0]), self.assertRaisesRegex(cmf.ManagedFootprintError, "shipping_coreclr_diag_bloat"):
                    cmf.audit_package(ps, pins)

            # 3. Shipping managed with unstripped DWARF .debug_* sections in libnova_android_host.so
            p_dbg, pin_dbg = _make_package(
                root, "ship_dwarf", profile="shipping", language="managed",
                include_diag_libs=False, host_sections=[".text", ".debug_info", ".debug_str"],
            )
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "shipping_host_debug_sections"):
                cmf.audit_package(p_dbg, pin_dbg)

            # 4. Shipping managed with .pdb or sources.json
            p_pdb, pin_pdb = _make_package(
                root, "ship_pdb", profile="shipping", language="managed",
                extra_entries={"assemblies/NovaAndroid.pdb": b"BSJB"},
            )
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "shipping_pdb_symbols"):
                cmf.audit_package(p_pdb, pin_pdb)

            p_src, pin_src = _make_package(
                root, "ship_src", profile="shipping", language="managed",
                extra_entries={"assets/p/sources.json": b"{}"},
            )
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "shipping_sources_json"):
                cmf.audit_package(p_src, pin_src)

            # 5. Development managed missing diagnostic libs when require_dev_diagnostics=True
            p_dev_miss, pin_dev_miss = _make_package(
                root, "dev_miss_diag", profile="development", language="managed", include_diag_libs=False,
            )
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "missing_dev_coreclr_diagnostics"):
                cmf.audit_package(p_dev_miss, pin_dev_miss, require_dev_diagnostics=True)

            # 6. Native APK contaminated with libmscordaccore.so
            p_nat_clr, pin_nat_clr = _make_package(
                root, "nat_diag", profile="shipping", language="native", include_diag_libs=True,
            )
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "native_vm_contamination"):
                cmf.audit_package(p_nat_clr, pin_nat_clr)

            # 7. Managed APK with Mono or non-arm64 ABI or missing libcoreclr.so
            p_mono, pin_mono = _make_package(
                root, "managed_mono", profile="shipping", language="managed",
                extra_entries={"lib/arm64-v8a/libmonosgen-2.0.so": b"mono"},
            )
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "forbidden_mono_runtime"):
                cmf.audit_package(p_mono, pin_mono)

            p_abi, pin_abi = _make_package(
                root, "managed_x86", profile="shipping", language="managed",
                extra_entries={"lib/x86_64/libfoo.so": b"x86"},
            )
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "non_arm64_abi"):
                cmf.audit_package(p_abi, pin_abi)

            p_noclr, pin_noclr = _make_package(
                root, "managed_noclr", profile="shipping", language="managed", omit_coreclr=True,
            )
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "missing_coreclr_runtime"):
                cmf.audit_package(p_noclr, pin_noclr)

            # 8. Wrong receipt pin rejected
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "digest mismatch"):
                cmf.audit_package(p1, "0" * 64)

            # Restore check: clean shipping package passes
            p_ok, pin_ok = _make_package(
                root, "ship_restored", profile="shipping", language="managed",
                include_diag_libs=False, host_sections=[".text", ".rodata"],
            )
            self.assertEqual(cmf.audit_package(p_ok, pin_ok)["status"], "PASSED_OFFLINE_ONLY")

    def test_cli_exit_codes(self):
        script = _HERE / "check_managed_footprint.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ok_pkg, ok_pin = _make_package(root, "cli_ok", profile="shipping", language="managed", include_diag_libs=False)
            bad_pkg, bad_pin = _make_package(root, "cli_bad", profile="shipping", language="managed", include_diag_libs=True)

            r_ok = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(ok_pkg), "--pin", ok_pin],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertEqual(json.loads(r_ok.stdout)["status"], "PASSED_OFFLINE_ONLY")

            r_bad = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(bad_pkg), "--pin", bad_pin, "--report-only"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_bad.returncode, 1)
            self.assertEqual(json.loads(r_bad.stdout)["findings"][0]["code"], "shipping_coreclr_diag_bloat")

            r_proj = subprocess.run(
                [sys.executable, "-B", str(script), "--csproj", str(_REAL_CSPROJ)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_proj.returncode, 0, r_proj.stderr)
            self.assertEqual(json.loads(r_proj.stdout)["excludedStems"], ["libmscordaccore", "libmscordbi"])

    def test_live_readonly_lbship04_android_apks(self):
        if not _REAL_LBSHIP04.is_dir():
            self.skipTest("optional F:/NovaRuns/LBSHIP04-android not present")

        scan = cmf.scan_packages_dir(_REAL_LBSHIP04)
        self.assertEqual(scan["deviceExecution"], "not_run")
        pkgs = scan["packages"]

        # Native shipping APKs must pass cleanly with zero findings
        for name in ("apk3-gles3-sn", "apk3-vulkan-sn"):
            if name in pkgs:
                self.assertEqual(pkgs[name]["status"], "PASSED_OFFLINE_ONLY")
                self.assertEqual(pkgs[name]["findings"], [])
                self.assertEqual(pkgs[name]["hostElfDebugSections"], [])

        # Development managed APK preserves libmscordaccore.so + libmscordbi.so (4,588,400 B)
        if "apk4-gles3-dm" in pkgs:
            dm = pkgs["apk4-gles3-dm"]
            self.assertEqual(dm["status"], "PASSED_OFFLINE_ONLY")
            self.assertTrue(dm["coreClrDiagnostics"]["developmentDiagnosticsPresent"])
            self.assertEqual(dm["coreClrDiagnostics"]["uncompressedBytes"], 4_588_400)
            self.assertTrue(dm["hostElfDebugSections"])

        # Historical pre-fix shipping managed APK (`apk4-vulkan-sm`) catches the exact #39 bloat finding
        if "apk4-vulkan-sm" in pkgs:
            sm = pkgs["apk4-vulkan-sm"]
            self.assertEqual(sm["status"], "FAILED_OFFLINE_ONLY")
            codes = [f["code"] for f in sm["findings"]]
            self.assertEqual(codes, ["shipping_coreclr_diag_bloat"])
            self.assertEqual(sm["coreClrDiagnostics"]["uncompressedBytes"], 4_588_400)
            self.assertEqual(sm["coreClrDiagnostics"]["compressedBytes"], 1_667_744)
            self.assertEqual(sm["hostElfDebugSections"], [])
            # Strict audit fails closed on the bloated shipping APK
            sm_pin = _sha((_REAL_LBSHIP04 / "apk4-vulkan-sm/receipt.json").read_bytes())
            with self.assertRaisesRegex(cmf.ManagedFootprintError, "shipping_coreclr_diag_bloat"):
                cmf.audit_package(_REAL_LBSHIP04 / "apk4-vulkan-sm", sm_pin)


if __name__ == "__main__":
    unittest.main()
