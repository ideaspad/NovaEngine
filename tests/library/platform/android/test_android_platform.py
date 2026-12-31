"""Offline regression and negative tests for LBSHIP-04 Android APK verifier & shader builder."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_apk as va
import run_native_activity_contracts as contracts

_GLSLC = Path("F:/NovaRuns/LBPORT-04-toolchain/android-sdk/ndk/28.2.13676358/shader-tools/windows-x86_64/glslc.exe")
if os.name == "nt" and os.environ.get("ANDROID_NDK_HOME"):
    candidate = Path(os.environ["ANDROID_NDK_HOME"]) / "shader-tools/windows-x86_64/glslc.exe"
    if candidate.is_file():
        _GLSLC = candidate


class HostCompilerTests(unittest.TestCase):
    def test_standalone_msvc_requires_configured_prompt(self):
        work = Path.cwd()
        with patch.dict(os.environ, {"INCLUDE": "headers", "LIB": "libs"}, clear=True), \
                patch.object(os, "name", "nt"), patch("shutil.which", return_value="toolchain/cl.exe"):
            kind, compiler, env = contracts._discover_compiler(work)
            self.assertEqual((kind, compiler, env["VSLANG"]), ("msvc", "toolchain/cl.exe", "1033"))
            self.assertNotIn("VSLANG", os.environ)
            del os.environ["LIB"]
            self.assertIsNone(contracts._discover_msvc_env(work))


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _fake_arm64_elf(payload_markers: list[bytes]) -> bytes:
    header = bytearray(64)
    header[0:4] = b"\x7fELF"
    header[4] = 2  # ELFCLASS64
    header[5] = 1  # ELFDATA2LSB
    header[18:20] = b"\xb7\x00"  # EM_AARCH64 (183)
    return bytes(header) + b"\x00" + b"\x00".join(payload_markers) + b"\x00"


def _make_package(root: Path, *, backend: str, profile: str, language: str,
                  tag: str = "",
                  app_id: str | None = None,
                  extra_apk_entries: dict[str, bytes] | None = None,
                  corrupt_asset: bool = False,
                  leak_workspace_path: bool = False) -> tuple[Path, str]:
    suffix = f"_{tag}" if tag else ""
    pkg = root / f"pkg_{backend}_{profile}_{language}{suffix}"
    app = pkg / "app"
    (app / "p").mkdir(parents=True)
    (app / "q").mkdir(parents=True)

    p_files = {
        "delivery.json": b'{"slot":"p","target":"android"}',
        "catalog.json": b'{"catalog":"p"}',
        "startup.pack": b"NPK1p-start",
        "onDemand.pack": b"NPK1p-ondemand",
    }
    q_files = {
        "delivery.json": b'{"slot":"q","target":"android"}',
        "catalog.json": b'{"catalog":"q"}',
        "startup.pack": b"NPK1q-start",
        "onDemand.pack": b"NPK1q-ondemand",
    }
    files_map = {}
    for slot, items in (("p", p_files), ("q", q_files)):
        for name, raw in items.items():
            (app / slot / name).write_bytes(raw)
            files_map[f"{slot}/{name}"] = _sha(raw)

    build_id = _sha(f"{backend}-{profile}-{language}".encode())
    if app_id is not None:
        inputs = dict(target="android", language=language, profile=profile, applicationId=app_id,
                      abi=1 if profile == "development" else 3, tools=dict(backend=backend),
                      languageBuildId=_sha(b"android-lang-sdk"),
                      content={s: {"delivery": files_map[f"{s}/delivery.json"]} for s in "pq"})
        build_id = _sha(json.dumps(inputs, sort_keys=True, separators=(",", ":")).encode())
    markers = [
        build_id.encode("ascii"),
        files_map["p/delivery.json"].encode("ascii"),
        files_map["q/delivery.json"].encode("ascii"),
    ]
    if leak_workspace_path:
        markers.append(b"F:/NovaEngine/engine/library/src/runtime.cpp")
    host_elf = _fake_arm64_elf(markers)

    apk_path = app / "NovaGame.apk"
    with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_STORED) as zf:
        zf.writestr("lib/arm64-v8a/libnova_android_host.so", host_elf)
        if language == "managed":
            zf.writestr("lib/arm64-v8a/libcoreclr.so", _fake_arm64_elf([b"coreclr"]))
        for slot, items in (("p", p_files), ("q", q_files)):
            for name, raw in items.items():
                data = (raw + b"X") if (corrupt_asset and slot == "q" and name == "onDemand.pack") else raw
                zf.writestr(f"assets/{slot}/{name}", data)
        if extra_apk_entries:
            for k, v in extra_apk_entries.items():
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
        "sdkBuildId": _sha(b"android-lang-sdk"),
        "languageBuildId": _sha(b"android-lang-sdk"),
        "content": {
            "p": {"delivery": files_map["p/delivery.json"]},
            "q": {"delivery": files_map["q/delivery.json"]},
        },
        "files": files_map,
    }
    if app_id is not None:
        receipt.update(inputs=inputs, applicationId=app_id, signingMode="debug")
    raw_receipt = (json.dumps(receipt, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    (pkg / "receipt.json").write_bytes(raw_receipt)
    return pkg, _sha(raw_receipt)


class AndroidPlatformOfflineTests(unittest.TestCase):
    def test_custom_identity_pins_package_and_keeps_the_launcher_class(self):
        import run_device

        with tempfile.TemporaryDirectory() as tmp:
            for language, (default, activity) in va.COMPONENTS.items():
                name = f"com.example.game_{language}"
                pkg, pin = _make_package(Path(tmp), backend="gles3", profile="shipping",
                                         language=language, app_id=name)
                verified = va.verify_package(pkg, pin)
                self.assertEqual(verified["applicationId"], name)
                self.assertEqual(verified["declaredSigningMode"], "debug")
                self.assertFalse(verified["releaseSigningVerified"])
                self.assertEqual(run_device.pin_package(pkg, pin)["component"], f"{name}/{activity}")
                badging = (f"package: name='{name}'\nsdkVersion:'29'\n"
                           f"launchable-activity: name='{activity}'\n")
                va._check_badging(badging, language, name)
                with self.assertRaisesRegex(va.AndroidVerifyError, "package mismatch"):
                    va._check_badging(badging, language, default)
                path = pkg / "receipt.json"
                original = json.loads(path.read_bytes())
                for field in ("applicationId", "inputs", "both"):
                    row = json.loads(json.dumps(original))
                    if field != "inputs":
                        row["applicationId"] = "org.example.substitute"
                    if field != "applicationId":
                        row["inputs"]["applicationId"] = "org.example.substitute"
                    path.write_text(json.dumps(row), encoding="utf-8")
                    with self.assertRaises(va.AndroidVerifyError):
                        va.verify_package(pkg, _sha(path.read_bytes()))
                for invalid in ("", "single", "com..name", "test.123", "com.a\n", "com.name'"):
                    self.assertFalse(va.valid_application_id(invalid))
                    with self.assertRaises(run_device.AndroidDeviceRunError):
                        run_device._focused(invalid)

    def test_full_receipt_must_match_linked_variant(self):
        from test_android_matrix import _build_full_matrix

        with tempfile.TemporaryDirectory() as tmp:
            _, _, apps = _build_full_matrix(Path(tmp))
            pkg, pin = apps[0]
            path = pkg / "receipt.json"
            original = path.read_bytes()
            for label in ("backend", "sdkBuildId", "abi", "inputs", "signingMode"):
                row = json.loads(original)
                if label == "backend":
                    row["backend"] = "gles3" if row["backend"] == "vulkan" else "vulkan"
                elif label == "abi":
                    del row["inputs"]["abi"]
                elif label == "inputs":
                    row["inputs"]["kit"] = "0" * 64
                elif label == "signingMode":
                    row["signingMode"] = "release"
                else:
                    row["sdkBuildId"] = "0" * 64
                raw = json.dumps(row).encode()
                path.write_bytes(raw)
                with self.subTest(field=label), self.assertRaises(va.AndroidVerifyError):
                    va.verify_package(pkg, _sha(raw))
            path.write_bytes(original)
            self.assertEqual(va.verify_package(pkg, pin)["deviceExecution"], "not_run")

    def test_repinned_ambiguities_and_incomplete_toolchain(self):
        # Synthetic ZIP and tool output only. These cases cannot sign off a device.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin = _make_package(root, backend="gles3", profile="shipping", language="native")
            receipt = pkg / "receipt.json"
            original = receipt.read_bytes()
            for label, mutate in (
                ("build ID", lambda row: row.update(buildId="")),
                ("ABI type", lambda row: row.update(inputs={"abi": True}, profile="development")),
                ("ABI profile", lambda row: row.update(inputs={"abi": 1})),
                ("delivery", lambda row: row["content"]["q"].update(delivery=row["content"]["p"]["delivery"])),
                ("content", lambda row: row["content"]["q"].update(contentRevision="0" * 64)),
            ):
                row = json.loads(original)
                mutate(row)
                raw = json.dumps(row).encode()
                receipt.write_bytes(raw)
                with self.subTest(label=label), self.assertRaises(va.AndroidVerifyError):
                    va.verify_package(pkg, _sha(raw))
            receipt.write_bytes(original)
            for field in ("ndk", "android_sdk", "java_home"):
                with self.subTest(field=field), self.assertRaisesRegex(va.AndroidVerifyError, "provide both"):
                    va.verify_package(pkg, pin, **{field: root})
            path = pkg / "app/NovaGame.apk"
            apk = path.read_bytes()
            entry = "assets/p/startup.pack"
            with zipfile.ZipFile(path, "a") as archive, self.assertWarns(UserWarning):
                archive.writestr(entry, archive.read(entry))
            row = json.loads(original)
            row["files"]["NovaGame.apk"] = _sha(path.read_bytes())
            receipt.write_text(json.dumps(row), encoding="utf-8")
            with self.assertRaisesRegex(va.AndroidVerifyError, "duplicate APK entry"):
                va.verify_package(pkg, _sha(receipt.read_bytes()))
            path.write_bytes(apk)
            receipt.write_bytes(original)
            restored = va.verify_package(pkg, pin)
            self.assertIsNone(restored["toolchain"])
            self.assertEqual(restored["deviceExecution"], "not_run")

    def test_manifest_binds_the_only_launcher_and_minimum_sdk(self):
        for language, (package, activity) in va.COMPONENTS.items():
            base = (f"package: name='{package}' versionCode='1'\nminSdkVersion:'29'\n"
                    f"launchable-activity: name='{activity}' label=''\n")
            for bad in (base + base, base + "sdkVersion:'34'\n", base.replace("29", "28"),
                        base.replace(package, "org.example.other", 1), base.replace(activity, "other")):
                with self.subTest(language=language, bad=bad), self.assertRaises(va.AndroidVerifyError):
                    va._check_badging(bad, language)
            va._check_badging(base, language)
            va._check_badging(base.replace("minSdkVersion", "sdkVersion"), language)

    def test_valid_native_and_managed_gles3_and_vulkan_packages(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for backend in ("gles3", "vulkan"):
                for profile in ("development", "shipping"):
                    for language in ("native", "managed"):
                        pkg, pin = _make_package(root, backend=backend, profile=profile, language=language)
                        res = va.verify_package(pkg, pin)
                        self.assertEqual(res["status"], "PASSED_OFFLINE_ONLY")
                        self.assertEqual(res["deviceExecution"], "not_run")
                        self.assertEqual(res["backend"], backend)
                        self.assertEqual(res["applicationId"], va.COMPONENTS[language][0])

    def test_negative_rejections_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # Native APK containing CoreCLR or .dll must be rejected
            pkg, pin = _make_package(
                root, backend="vulkan", profile="shipping", language="native",
                extra_apk_entries={"lib/arm64-v8a/libcoreclr.so": b"clr"},
            )
            with self.assertRaises(va.AndroidVerifyError):
                va.verify_package(pkg, pin)

            # Managed APK containing Mono instead of CoreCLR must be rejected
            pkg2, pin2 = _make_package(
                root, backend="gles3", profile="development", language="managed",
                extra_apk_entries={"lib/arm64-v8a/libmonosgen-2.0.so": b"mono"},
            )
            with self.assertRaises(va.AndroidVerifyError):
                va.verify_package(pkg2, pin2)

            # Shipping APK with sources.json or leaked local path must be rejected
            pkg3, pin3 = _make_package(
                root, backend="gles3", profile="shipping", language="native",
                extra_apk_entries={"assets/p/sources.json": b"{}"},
            )
            with self.assertRaises(va.AndroidVerifyError):
                va.verify_package(pkg3, pin3)

            pkg4, pin4 = _make_package(
                root, backend="vulkan", profile="shipping", language="native",
                tag="leak_path",
                leak_workspace_path=True,
            )
            with self.assertRaises(va.AndroidVerifyError):
                va.verify_package(pkg4, pin4)

            # Corrupted APK asset must be rejected
            pkg5, pin5 = _make_package(
                root, backend="vulkan", profile="development", language="managed",
                corrupt_asset=True,
            )
            with self.assertRaises(va.AndroidVerifyError):
                va.verify_package(pkg5, pin5)

            # Non-arm64 ABI inside APK must be rejected
            pkg6, pin6 = _make_package(
                root, backend="gles3", profile="development", language="native",
                extra_apk_entries={"lib/x86_64/libfoo.so": b"x86"},
            )
            with self.assertRaises(va.AndroidVerifyError):
                va.verify_package(pkg6, pin6)

            # Clean restore passes
            ok_pkg, ok_pin = _make_package(root, backend="vulkan", profile="shipping", language="native", tag="clean")
            self.assertEqual(va.verify_package(ok_pkg, ok_pin)["status"], "PASSED_OFFLINE_ONLY")

    def test_shader_builder_gles3_and_vulkan_spirv(self):
        script = _ROOT / "engine/rendering/library/src/build_shaders.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            gles_out = root / "gles3_shaders.hpp"
            proc = subprocess.run([sys.executable, "-B", str(script), "--backend", "gles3", "--out", str(gles_out)],
                                  capture_output=True, text=True, check=False)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertIn("kVertexShader", gles_out.read_text(encoding="ascii"))

            if _GLSLC.is_file():
                vk_out = root / "vk_shaders.hpp"
                proc2 = subprocess.run(
                    [sys.executable, "-B", str(script), "--backend", "vulkan",
                     "--glslc", str(_GLSLC), "--out", str(vk_out)],
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(proc2.returncode, 0, proc2.stderr)
                text = vk_out.read_text(encoding="ascii")
                self.assertIn("0x03, 0x02, 0x23, 0x07", text)

    def test_verify_apk_cli_exit_codes(self):
        script = _HERE / "verify_apk.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin = _make_package(root, backend="gles3", profile="shipping", language="native", tag="cli")
            ok = subprocess.run([sys.executable, "-B", str(script), "--package", str(pkg), "--pin", pin],
                                capture_output=True, text=True, check=False)
            self.assertEqual(ok.returncode, 0, ok.stderr)
            out = json.loads(ok.stdout)
            self.assertEqual(out["status"], "PASSED_OFFLINE_ONLY")
            bad = subprocess.run([sys.executable, "-B", str(script), "--package", str(pkg), "--pin", "0" * 64],
                                 capture_output=True, text=True, check=False)
            self.assertEqual(bad.returncode, 1)


if __name__ == "__main__":
    unittest.main()
