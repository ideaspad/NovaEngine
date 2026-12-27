"""Offline regression and negative tests for LBSHIP-04 Android APK verifier & shader builder."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_apk as va

_GLSLC = Path("F:/NovaRuns/LBPORT-04-toolchain/android-sdk/ndk/28.2.13676358/shader-tools/windows-x86_64/glslc.exe")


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
    raw_receipt = (json.dumps(receipt, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    (pkg / "receipt.json").write_bytes(raw_receipt)
    return pkg, _sha(raw_receipt)


class AndroidPlatformOfflineTests(unittest.TestCase):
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
