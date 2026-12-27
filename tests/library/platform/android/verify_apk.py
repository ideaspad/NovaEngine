"""Independent offline APK / ELF / ABI / shipping isolation verifier for LBSHIP-04.

Verifies an Android package produced by `nova_platform.py --target android`
against its pinned receipt.json, checking APK signature, AArch64 ELF headers,
strict GLES3 vs Vulkan library separation (no silent fallback), native no-VM
isolation vs managed CoreCLR presence, embedded p/q assets, and shipping
isolation.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

_HEX64 = re.compile(r"^[0-9a-f]{64}$")


class AndroidVerifyError(ValueError):
    """Raised when an Android APK or receipt fails offline verification."""


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise AndroidVerifyError(message)


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _find_tool(root: Path, *candidates: str) -> Path:
    for rel in candidates:
        p = root / rel
        if p.is_file():
            return p
    raise AndroidVerifyError(f"missing Android tool under {root}: {candidates[0]}")


def _load_receipt(package_dir: Path, pin: str) -> dict:
    _require(_HEX64.fullmatch(pin) is not None, f"invalid receipt pin: {pin!r}")
    rpath = package_dir / "receipt.json"
    _require(rpath.is_file(), f"missing receipt.json in {package_dir}")
    raw = rpath.read_bytes()
    actual = _sha(raw)
    _require(actual == pin, f"receipt.json digest mismatch: expected {pin}, got {actual}")

    def unique_pairs(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise AndroidVerifyError(f"duplicate JSON key {k!r}")
            obj[k] = v
        return obj

    receipt = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs)
    _require(isinstance(receipt, dict), "receipt.json must be a JSON object")
    _require(receipt.get("schema") == "nova.platform.app.v1", "unexpected receipt schema")
    _require(receipt.get("target") == "android", f"expected target=android, got {receipt.get('target')!r}")
    _require(receipt.get("linked") is True, "expected linked=true")
    _require(receipt.get("entry") == "NovaGame.apk", f"unexpected entry {receipt.get('entry')!r}")
    _require(receipt.get("backend") in ("gles3", "vulkan"), f"unsupported backend {receipt.get('backend')!r}")
    _require(receipt.get("profile") in ("development", "shipping"), "invalid profile")
    _require(receipt.get("language") in ("native", "managed"), "invalid language")
    return receipt


def inspect_apk_contents(apk_path: Path, receipt: dict) -> dict:
    """Pure-Python ZIP & payload audit (no external tools required)."""
    _require(apk_path.is_file(), f"missing APK at {apk_path}")
    apk_bytes = apk_path.read_bytes()
    apk_sha = _sha(apk_bytes)
    expected_apk_sha = receipt["files"].get("NovaGame.apk")
    _require(apk_sha == expected_apk_sha, f"NovaGame.apk digest mismatch: expected {expected_apk_sha}, got {apk_sha}")

    with zipfile.ZipFile(apk_path, "r") as zf:
        names = set(zf.namelist())
        host_entry = "lib/arm64-v8a/libnova_android_host.so"
        _require(host_entry in names, f"APK missing {host_entry}")
        # Reject non-arm64 ABIs sneaking in
        other_abis = [n for n in names if n.startswith("lib/") and not n.startswith("lib/arm64-v8a/")]
        _require(not other_abis, f"unexpected non-arm64 native libraries: {other_abis[:4]}")

        host_bytes = zf.read(host_entry)
        _require(host_bytes[:4] == b"\x7fELF" and host_bytes[4] == 2 and host_bytes[18:20] == b"\xb7\x00",
                 "libnova_android_host.so is not a 64-bit little-endian AArch64 ELF")
        _require(receipt["buildId"].encode("ascii") in host_bytes,
                 "libnova_android_host.so missing application buildId")
        for slot in ("p", "q"):
            delivery_sha = receipt["content"][slot]["delivery"]
            _require(delivery_sha.encode("ascii") in host_bytes,
                     f"libnova_android_host.so missing {slot} delivery digest")
            for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                asset_name = f"assets/{slot}/{fname}"
                _require(asset_name in names, f"APK missing {asset_name}")
                actual_asset_sha = _sha(zf.read(asset_name))
                expected_asset_sha = receipt["files"].get(f"{slot}/{fname}")
                _require(actual_asset_sha == expected_asset_sha,
                         f"APK {asset_name} digest mismatch: expected {expected_asset_sha}, got {actual_asset_sha}")

        if receipt["profile"] == "shipping":
            sources = [n for n in names if n.endswith("sources.json")]
            _require(not sources, f"shipping APK must not contain sources.json: {sources}")
            _require(b"F:/NovaEngine" not in host_bytes and b"F:\\NovaEngine" not in host_bytes,
                     "shipping host library leaked local workspace path")

        if receipt["language"] == "native":
            vm_files = [n for n in names if n.endswith(".dll") or "coreclr" in n.lower() or "monosgen" in n.lower()]
            _require(not vm_files, f"native no-VM APK must not contain CLR/Mono artifacts: {vm_files[:5]}")
        else:
            _require("lib/arm64-v8a/libcoreclr.so" in names, "managed Android APK missing libcoreclr.so")
            _require(not any("monosgen" in n.lower() for n in names),
                     "managed Android APK must use CoreCLR, not Mono")

        return {
            "apkSha256": apk_sha,
            "apkBytes": len(apk_bytes),
            "hostSoSha256": _sha(host_bytes),
            "entryCount": len(names),
        }


def inspect_apk_with_toolchain(apk_path: Path, receipt: dict, ndk: Path, android_sdk: Path,
                               java_home: Path | None = None) -> dict:
    """Run apksigner, aapt2, llvm-readelf, and llvm-nm checks when toolchain is provided."""
    bt_versions = sorted(p for p in (android_sdk / "build-tools").iterdir() if p.is_dir())
    _require(bool(bt_versions), f"missing build-tools under {android_sdk}")
    bt = bt_versions[-1]
    apksigner = _find_tool(bt, "apksigner.bat", "apksigner")
    aapt2 = _find_tool(bt, "aapt2.exe", "aapt2")
    host_tag = "windows-x86_64" if sys.platform == "win32" else "linux-x86_64"
    ndk_bin = ndk / "toolchains/llvm/prebuilt" / host_tag / "bin"
    readelf = _find_tool(ndk_bin, "llvm-readelf.exe", "llvm-readelf")
    nm = _find_tool(ndk_bin, "llvm-nm.exe", "llvm-nm")

    sig_env = os.environ.copy()
    if java_home:
        sig_env["JAVA_HOME"] = str(java_home)
        sig_env["PATH"] = os.pathsep.join([str(java_home / "bin"), sig_env.get("PATH", "")])

    sig = subprocess.run([str(apksigner), "verify", "--verbose", str(apk_path)],
                         env=sig_env, capture_output=True, text=True, check=False)
    _require(sig.returncode == 0, f"apksigner verify failed: {sig.stderr.strip() or sig.stdout.strip()}")

    badging = subprocess.run([str(aapt2), "dump", "badging", str(apk_path)],
                             capture_output=True, text=True, check=False)
    _require(badging.returncode == 0, f"aapt2 dump badging failed: {badging.stderr.strip()}")
    _require("minSdkVersion:'29'" in badging.stdout or "sdkVersion:'29'" in badging.stdout,
             "APK minSdkVersion must be 29")

    with tempfile.TemporaryDirectory() as tmp:
        so_file = Path(tmp) / "libnova_android_host.so"
        with zipfile.ZipFile(apk_path, "r") as zf:
            so_file.write_bytes(zf.read("lib/arm64-v8a/libnova_android_host.so"))
        dyn = subprocess.run([str(readelf), "-h", "-d", str(so_file)],
                             capture_output=True, text=True, check=False)
        _require(dyn.returncode == 0 and "AArch64" in dyn.stdout, "llvm-readelf failed or non-AArch64")
        needed = sorted(set(re.findall(r"Shared library:\s+\[([^\]]+)\]", dyn.stdout)))
        backend = receipt["backend"]
        if backend == "vulkan":
            _require("libvulkan.so" in needed, f"Vulkan APK missing libvulkan.so: {needed}")
            _require("libGLESv3.so" not in needed and "libEGL.so" not in needed,
                     f"Vulkan APK must not link GLES3/EGL: {needed}")
        else:
            _require("libGLESv3.so" in needed and "libEGL.so" in needed,
                     f"GLES3 APK missing libGLESv3.so/libEGL.so: {needed}")
            _require("libvulkan.so" not in needed, f"GLES3 APK must not link libvulkan.so: {needed}")

        syms = subprocess.run([str(nm), "-D", "--defined-only", str(so_file)],
                              capture_output=True, text=True, check=False)
        _require(syms.returncode == 0, "llvm-nm failed")
        expected_syms = ["NovaAndroidStart", "NovaAndroidState", "NovaAndroidInput", "NovaAndroidTick", "NovaAndroidStop"]
        if receipt["language"] == "native":
            expected_syms.append("ANativeActivity_onCreate")
        for sym in expected_syms:
            _require(re.search(rf"\b{sym}\b", syms.stdout) is not None, f"missing exported symbol {sym}")

    return {"signatureVerified": True, "needed": needed, "minSdk": 29}


def verify_package(package_dir: Path, pin: str, *, ndk: Path | None = None,
                   android_sdk: Path | None = None, java_home: Path | None = None) -> dict:
    package_dir = package_dir.resolve()
    receipt = _load_receipt(package_dir, pin)
    apk_path = package_dir / "app/NovaGame.apk"
    zip_info = inspect_apk_contents(apk_path, receipt)
    tc_info = None
    if ndk and android_sdk:
        tc_info = inspect_apk_with_toolchain(apk_path, receipt, ndk.resolve(), android_sdk.resolve(),
                                             java_home.resolve() if java_home else None)
    return {
        "schema": "nova.platform.android.offline_verify.v1",
        "status": "PASSED_OFFLINE_ONLY",
        "deviceExecution": "not_run",
        "backend": receipt["backend"],
        "profile": receipt["profile"],
        "language": receipt["language"],
        "buildId": receipt["buildId"],
        "receiptPin": pin,
        "apk": zip_info,
        "toolchain": tc_info,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--ndk", type=Path)
    parser.add_argument("--android-sdk", type=Path)
    parser.add_argument("--java", type=Path)
    args = parser.parse_args(argv)
    try:
        result = verify_package(args.package, args.pin, ndk=args.ndk, android_sdk=args.android_sdk, java_home=args.java)
    except AndroidVerifyError as exc:
        print(f"Android offline verification failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
