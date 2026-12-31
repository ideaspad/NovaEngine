"""Offline unit and negative tests for Android CoreCLR managed diagnostic variants."""
from __future__ import annotations

import hashlib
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
_REAL_PROJECT = _ROOT / "tests/library/platform/project"
for _path in (_HERE, _HERE.parents[1] / "audit"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

import check_exception as ce
from historical_inputs import android_inputs

_REAL_ANDROID_PKG = android_inputs()[0] / "apk4-gles3-dm"


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _canonical(obj: object) -> bytes:
    return json.dumps(obj, allow_nan=False, sort_keys=True, separators=(",", ":")).encode("utf-8")


def _fake_arm64_elf(markers: list[bytes]) -> bytes:
    header = bytearray(64)
    header[0:4] = b"\x7fELF"
    header[4] = 2  # ELFCLASS64
    header[5] = 1  # ELFDATA2LSB
    header[18:20] = b"\xb7\x00"  # EM_AARCH64
    return bytes(header) + b"\x00" + b"\x00".join(markers) + b"\x00"


def _make_project_bytes() -> dict[str, bytes]:
    return {name: (_REAL_PROJECT / name).read_bytes() for name in sorted(ce.PROJECT_FILES)}


def _build_managed_package(
    root: Path,
    name: str,
    *,
    backend: str = "gles3",
    profile: str = "development",
    language: str = "managed",
    game_cs_bytes: bytes | None = None,
    project_overrides: dict[str, bytes] | None = None,
    extra_source_hash: tuple[str, str] | None = None,
    archive_override: tuple[str, str] | None = None,
    sdk_build_id: str | None = None,
    coreclr_bytes: bytes = b"coreclr-runtime-10.0.0",
    clrjit_bytes: bytes = b"clrjit-runtime-10.0.0",
    system_native_bytes: bytes = b"system-native-10.0.0",
    assembly_blob_bytes: bytes | None = None,
    include_assembly_blob: bool = True,
    host_extra_marker: bytes | None = None,
    content_q_override: bytes | None = None,
    apk_asset_override: tuple[str, bytes] | None = None,
    extra_apk_entries: dict[str, bytes] | None = None,
    needed_libs: list[str] | None = None,
    spoof_build_id: str | None = None,
    tamper_disk_game_cs: bytes | None = None,
    extra_app_file: tuple[str, bytes] | None = None,
) -> tuple[Path, str, dict]:
    pkg = root / name
    app = pkg / "app"
    src_project = pkg / "src/project"
    (app / "p").mkdir(parents=True)
    (app / "q").mkdir(parents=True)
    src_project.mkdir(parents=True)

    proj = _make_project_bytes()
    if game_cs_bytes is not None:
        proj["Game.cs"] = game_cs_bytes
    if project_overrides:
        proj.update(project_overrides)

    project_hashes = {}
    for fname, raw in sorted(proj.items()):
        (src_project / fname).write_bytes(raw)
        project_hashes[fname] = _sha(raw)

    p_files = {
        "delivery.json": b'{"slot":"p","target":"android","profile":"' + profile.encode("ascii") + b'"}',
        "catalog.json": b'{"catalog":"p","version":1}',
        "startup.pack": b"NPK1p-start",
        "onDemand.pack": b"NPK1p-ondemand",
    }
    q_files = {
        "delivery.json": b'{"slot":"q","target":"android","profile":"' + profile.encode("ascii") + b'"}',
        "catalog.json": b'{"catalog":"q","version":1}',
        "startup.pack": content_q_override if content_q_override is not None else b"NPK1q-start",
        "onDemand.pack": b"NPK1q-ondemand",
    }
    if profile == "development":
        p_files["sources.json"] = b'{"slot":"p","sources":[]}'
        q_files["sources.json"] = b'{"slot":"q","sources":[]}'

    files_map: dict[str, str] = {}
    for slot, items in (("p", p_files), ("q", q_files)):
        for fname, raw in items.items():
            (app / slot / fname).write_bytes(raw)
            files_map[f"{slot}/{fname}"] = _sha(raw)

    content = {
        "p": {
            "delivery": files_map["p/delivery.json"],
            "buildId": _sha(b"content-build-id"),
            "compatibility": _sha(b"content-compat"),
            "contentRevision": files_map["p/catalog.json"],
        },
        "q": {
            "delivery": files_map["q/delivery.json"],
            "buildId": _sha(b"content-build-id"),
            "compatibility": _sha(b"content-compat"),
            "contentRevision": files_map["q/catalog.json"],
        },
    }

    lang_build_id = sdk_build_id or _sha(b"android-lang-sdk-v1")
    sources = {f"project/{k}": v for k, v in project_hashes.items()}
    sources["android/host.cpp"] = _sha(b"host.cpp")
    sources["managed/MainActivity.cs"] = _sha(b"MainActivity.cs")
    if extra_source_hash:
        sources[extra_source_hash[0]] = extra_source_hash[1]

    abi = 1 if profile == "development" else 3
    inputs = {
        "target": "android",
        "language": language,
        "profile": profile,
        "abi": abi,
        "kit": _sha(b"android-kit-pin"),
        "languageBuildId": lang_build_id,
        "sdkSha256": _sha(b"android-sdk-pin"),
        "tools": {"backend": backend, "dotnetSdk": "10.0.100"},
        "project": project_hashes,
        "sources": sources,
        "content": content,
    }
    build_id = spoof_build_id if spoof_build_id is not None else _sha(_canonical(inputs))

    markers = [
        build_id.encode("ascii"),
        content["p"]["delivery"].encode("ascii"),
        content["q"]["delivery"].encode("ascii"),
    ]
    if host_extra_marker is not None:
        markers.append(host_extra_marker)
    host_elf = _fake_arm64_elf(markers)

    asm_payload = assembly_blob_bytes if assembly_blob_bytes is not None else (b"ASMBLOB:" + proj["Game.cs"])
    apk_path = app / "NovaGame.apk"
    with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_STORED) as zf:
        zf.writestr("lib/arm64-v8a/libnova_android_host.so", host_elf)
        if language == "managed":
            zf.writestr("lib/arm64-v8a/libcoreclr.so", _fake_arm64_elf([coreclr_bytes]))
            zf.writestr("lib/arm64-v8a/libclrjit.so", _fake_arm64_elf([clrjit_bytes]))
            zf.writestr("lib/arm64-v8a/libSystem.Native.so", _fake_arm64_elf([system_native_bytes]))
            if include_assembly_blob:
                zf.writestr("lib/arm64-v8a/libassemblies.arm64-v8a.blob.so", _fake_arm64_elf([asm_payload]))
        for slot, items in (("p", p_files), ("q", q_files)):
            for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                asset_name = f"assets/{slot}/{fname}"
                raw = items[fname]
                if apk_asset_override and apk_asset_override[0] == asset_name:
                    raw = apk_asset_override[1]
                zf.writestr(asset_name, raw)
        if extra_apk_entries:
            for k, v in extra_apk_entries.items():
                zf.writestr(k, v)

    files_map["NovaGame.apk"] = _sha(apk_path.read_bytes())
    if extra_app_file is not None:
        extra_path = app / extra_app_file[0]
        extra_path.parent.mkdir(parents=True, exist_ok=True)
        extra_path.write_bytes(extra_app_file[1])

    archives = {
        f"graphics/{backend}/{'dev' if profile == 'development' else 'ship'}/lib/libnova_graphics.a": _sha(
            f"gfx-{backend}-{profile}".encode("ascii")
        ),
        "language/lib/libnova_language.a": _sha(b"libnova_language"),
        "runtime/lib/libnova_runtime.a": _sha(b"libnova_runtime"),
    }
    if archive_override:
        archives[archive_override[0]] = archive_override[1]

    default_needed = (
        ["libandroid.so", "libc.so", "libdl.so", "liblog.so", "libm.so", "libvulkan.so"]
        if backend == "vulkan"
        else ["libEGL.so", "libGLESv3.so", "libandroid.so", "libc.so", "libdl.so", "liblog.so", "libm.so"]
    )
    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "android",
        "backend": backend,
        "profile": profile,
        "language": language,
        "linked": True,
        "entry": "NovaGame.apk",
        "buildId": build_id,
        "sdkBuildId": lang_build_id,
        "languageBuildId": lang_build_id,
        "content": content,
        "inputs": inputs,
        "files": files_map,
        "archives": archives,
        "map": "native/nova_android_host.map",
        "mapSha256": _sha(b"map-" + build_id.encode("ascii")),
        "elf": {
            "needed": needed_libs if needed_libs is not None else default_needed,
            "soSha256": _sha(host_elf),
        },
    }
    raw_receipt = _canonical(receipt) + b"\n"
    (pkg / "receipt.json").write_bytes(raw_receipt)
    if tamper_disk_game_cs is not None:
        (src_project / "Game.cs").write_bytes(tamper_disk_game_cs)
    return pkg, _sha(raw_receipt), receipt


def _frame2_log(build_id: str, backend: str = "vulkan") -> str:
    events = [
        {
            "event": "application", "backend": backend, "appBuildId": build_id,
            "runtime": 1, "generation": 1, "abi": 1, "managed": True, "development": True, "status": 0,
        },
        {
            "event": "present", "backend": backend, "frame": 1, "width": 1080, "height": 2400,
            "elapsedNs": 0, "mount": 1, "build": "b" * 64, "revision": "c" * 64,
            "device": 1, "targetGeneration": 1, "submission": 1, "present": 1,
            "outfit": 0, "desired": 0, "r": 255, "g": 0, "b": 0, "a": 255,
            "managed": True, "sdkCalls": 8, "batched": 3, "copiedBytes": 24,
            "managedBytes": 0, "gc0": 0, "gc1": 0, "gc2": 0, "callbacks": 0, "settled": 0,
        },
        {
            "event": "release", "backend": backend, "frame": 1, "status": 0,
            "runtime": 0, "display": False, "state": False,
            "gameFrames": 1, "callbacks": 1, "settled": 1, "cancelled": 0, "sourceReferences": 0,
        },
    ]
    return "\n".join(
        f"12-27 14:00:0{i}.123  2048  2048 I NovaAndroid: NOVA_ANDROID {json.dumps(ev, separators=(',', ':'))}"
        for i, ev in enumerate(events)
    ) + "\n"


def _half_opacity_log(build_id: str, backend: str = "gles3") -> str:
    events = [
        {
            "event": "application", "backend": backend, "appBuildId": build_id,
            "runtime": 1, "generation": 1, "abi": 1, "managed": True, "development": True, "status": 0,
        },
        {
            "event": "present", "backend": backend, "frame": 1, "width": 1080, "height": 2400,
            "elapsedNs": 0, "mount": 1, "build": "b" * 64, "revision": "c" * 64,
            "device": 1, "targetGeneration": 1, "submission": 1, "present": 1,
            "outfit": 0, "desired": 0, "r": 128, "g": 0, "b": 0, "a": 255,
            "managed": True, "sdkCalls": 8, "batched": 3, "copiedBytes": 24,
            "managedBytes": 0, "gc0": 0, "gc1": 0, "gc2": 0, "callbacks": 0, "settled": 0,
        },
        {
            "event": "present", "backend": backend, "frame": 3, "width": 1080, "height": 2400,
            "elapsedNs": 16000000, "mount": 2, "build": "b" * 64, "revision": "d" * 64,
            "device": 1, "targetGeneration": 1, "submission": 3, "present": 3,
            "outfit": 1, "desired": 1, "r": 0, "g": 128, "b": 0, "a": 255,
            "managed": True, "sdkCalls": 24, "batched": 9, "copiedBytes": 72,
            "managedBytes": 0, "gc0": 0, "gc1": 0, "gc2": 0, "callbacks": 2, "settled": 2,
        },
        {
            "event": "release", "backend": backend, "frame": 3, "status": 0,
            "runtime": 0, "display": False, "state": False,
            "gameFrames": 3, "callbacks": 2, "settled": 3, "cancelled": 1, "sourceReferences": 0,
        },
    ]
    return "\n".join(
        f"12-27 14:01:0{i}.456  3096  3096 I NovaAndroid: NOVA_ANDROID {json.dumps(ev, separators=(',', ':'))}"
        for i, ev in enumerate(events)
    ) + "\n"


class AndroidManagedDiagnosticTests(unittest.TestCase):
    def test_game_cs_transforms_and_exact_diff(self):
        real_game = (_REAL_PROJECT / "Game.cs").read_bytes()

        # Test both CRLF and LF inputs preserve line ending style
        for eol in (b"\r\n", b"\n"):
            sample = real_game.replace(b"\r\n", b"\n").replace(b"\n", eol)
            f2 = ce.modified(sample, ce.VARIANT_FRAME2_THROW)
            self.assertEqual(
                f2.count(ce.FRAME2_THROW_LINE + eol + ce.FRAME2_THROW_MARKER),
                1,
            )
            diff_f2 = ce.verify_game_cs_diff(sample, f2, ce.VARIANT_FRAME2_THROW)
            self.assertTrue(diff_f2["exactMatch"])
            self.assertNotEqual(diff_f2["normalSha256"], diff_f2["diagnosticSha256"])

            half = ce.modified(sample, ce.VARIANT_HALF_OPACITY)
            self.assertEqual(half.count(ce.HALF_OPACITY_AFTER), 1)
            self.assertNotIn(ce.HALF_OPACITY_BEFORE, half)
            diff_half = ce.verify_game_cs_diff(sample, half, ce.VARIANT_HALF_OPACITY)
            self.assertTrue(diff_half["exactMatch"])

            # Cross-variant or extra edit must fail
            with self.assertRaises(ce.AndroidDiagnosticError):
                ce.verify_game_cs_diff(sample, half, ce.VARIANT_FRAME2_THROW)
            with self.assertRaises(ce.AndroidDiagnosticError):
                ce.verify_game_cs_diff(sample, f2, ce.VARIANT_HALF_OPACITY)
            with self.assertRaises(ce.AndroidDiagnosticError):
                ce.verify_game_cs_diff(sample, f2 + b" ", ce.VARIANT_FRAME2_THROW)
            with self.assertRaises(ce.AndroidDiagnosticError):
                ce.verify_game_cs_diff(sample, sample, ce.VARIANT_HALF_OPACITY)

        # Unknown variant and double-transform rejected
        with self.assertRaises(ce.AndroidDiagnosticError):
            ce.modified(real_game, "unknown")
        with self.assertRaises(ce.AndroidDiagnosticError):
            ce.modified(ce.modified(real_game, ce.VARIANT_FRAME2_THROW), ce.VARIANT_FRAME2_THROW)
        with self.assertRaises(ce.AndroidDiagnosticError):
            ce.modified(ce.modified(real_game, ce.VARIANT_HALF_OPACITY), ce.VARIANT_HALF_OPACITY)
        with self.assertRaises(ce.AndroidDiagnosticError):
            ce.modified(b"class Game {}", ce.VARIANT_FRAME2_THROW)
        with self.assertRaises(ce.AndroidDiagnosticError):
            ce.modified(b"class Game {}", ce.VARIANT_HALF_OPACITY)

    def test_prepare_both_variants_and_negative_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for variant in ce.VARIANTS:
                out = root / f"diag-{variant}"
                res = ce.prepare(_REAL_PROJECT, out, variant=variant)
                self.assertEqual(res["schema"], "nova.platform.android.diagnostic_project.v1")
                self.assertEqual(res["variant"], variant)
                self.assertEqual(set(res["files"].keys()), ce.PROJECT_FILES)
                self.assertNotEqual(res["sourceGameSha256"], res["modifiedGameSha256"])
                self.assertEqual(res["files"]["Game.cs"], res["modifiedGameSha256"])
                for unchanged in ce.PROJECT_FILES - {"Game.cs"}:
                    self.assertEqual(
                        (out / unchanged).read_bytes(),
                        (_REAL_PROJECT / unchanged).read_bytes(),
                    )
                ce.verify_game_cs_diff(
                    (_REAL_PROJECT / "Game.cs").read_bytes(),
                    (out / "Game.cs").read_bytes(),
                    variant,
                )

            # Negative: existing output directory must fail closed
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "fresh"):
                ce.prepare(_REAL_PROJECT, root / f"diag-{ce.VARIANT_FRAME2_THROW}", variant=ce.VARIANT_FRAME2_THROW)

            # Negative: output inside repository must be rejected without creating dir
            in_repo_out = _ROOT / "_should_never_be_created_android_diag"
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "outside the repository"):
                ce.prepare(_REAL_PROJECT, in_repo_out, variant=ce.VARIANT_FRAME2_THROW)
            self.assertFalse(in_repo_out.exists())

            # Negative: output inside project directory rejected
            proj_copy = root / "proj-copy"
            shutil.copytree(_REAL_PROJECT, proj_copy)
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "disjoint"):
                ce.prepare(proj_copy, proj_copy / "nested-out", variant=ce.VARIANT_HALF_OPACITY)

            # Negative: extra or missing file in project rejected, output not created
            (proj_copy / "extra.txt").write_text("bad", encoding="ascii")
            fail_out = root / "must-not-exist"
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "unexpected project inputs"):
                ce.prepare(proj_copy, fail_out, variant=ce.VARIANT_FRAME2_THROW)
            self.assertFalse(fail_out.exists())
            (proj_copy / "extra.txt").unlink()
            (proj_copy / "project.h").unlink()
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "unexpected project inputs"):
                ce.prepare(proj_copy, fail_out, variant=ce.VARIANT_HALF_OPACITY)
            self.assertFalse(fail_out.exists())

    def test_compare_valid_all_backends_and_variants(self):
        real_game = (_REAL_PROJECT / "Game.cs").read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for backend in ("gles3", "vulkan"):
                good, good_pin, _ = _build_managed_package(root, f"std-{backend}", backend=backend)
                for variant in ce.VARIANTS:
                    diag_game = ce.modified(real_game, variant)
                    diag, diag_pin, _ = _build_managed_package(
                        root, f"diag-{backend}-{variant}", backend=backend, game_cs_bytes=diag_game
                    )
                    res = ce.compare(good, good_pin, diag, diag_pin, variant=variant)
                    self.assertEqual(res["schema"], "nova.platform.android.diagnostic_compare.v1")
                    self.assertEqual(res["status"], "PASSED_OFFLINE_ONLY")
                    self.assertEqual(res["deviceExecution"], "not_run")
                    self.assertEqual(res["backend"], backend)
                    self.assertEqual(res["variant"], variant)
                    self.assertNotEqual(res["normal"]["buildId"], res["diagnostic"]["buildId"])
                    self.assertNotEqual(res["normal"]["apkSha256"], res["diagnostic"]["apkSha256"])
                    self.assertNotEqual(res["normal"]["hostSoSha256"], res["diagnostic"]["hostSoSha256"])
                    self.assertTrue(res["isolation"]["exactGameCsDiff"])
                    self.assertTrue(res["isolation"]["coreClrUnchanged"])
                    self.assertTrue(res["isolation"]["contentUnchanged"])
                    self.assertTrue(res["isolation"]["archivesUnchanged"])
                    self.assertTrue(res["isolation"]["hostSoRebuilt"])
                    self.assertTrue(res["isolation"]["managedAssemblyRebuilt"])
                    self.assertEqual(
                        res["isolation"]["rebuiltManagedEntries"],
                        ["lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"],
                    )

    def test_compare_negative_isolation_and_restore(self):
        real_game = (_REAL_PROJECT / "Game.cs").read_bytes()
        f2_game = ce.modified(real_game, ce.VARIANT_FRAME2_THROW)
        half_game = ce.modified(real_game, ce.VARIANT_HALF_OPACITY)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            good, good_pin, _ = _build_managed_package(root, "good", backend="vulkan")

            # 1. Shipping profile rejected
            ship_good, ship_gpin, _ = _build_managed_package(root, "ship-g", backend="vulkan", profile="shipping")
            ship_diag, ship_dpin, _ = _build_managed_package(
                root, "ship-d", backend="vulkan", profile="shipping", game_cs_bytes=half_game
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "development"):
                ce.compare(ship_good, ship_gpin, ship_diag, ship_dpin, variant=ce.VARIANT_HALF_OPACITY)

            # 2. Native language rejected
            nat_good, nat_gpin, _ = _build_managed_package(root, "nat-g", backend="vulkan", language="native")
            nat_diag, nat_dpin, _ = _build_managed_package(
                root, "nat-d", backend="vulkan", language="native", game_cs_bytes=f2_game
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "managed"):
                ce.compare(nat_good, nat_gpin, nat_diag, nat_dpin, variant=ce.VARIANT_FRAME2_THROW)

            # 3. Same directory or swapped variant rejected
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "distinct"):
                ce.compare(good, good_pin, good, good_pin, variant=ce.VARIANT_FRAME2_THROW)
            d_half, d_half_pin, _ = _build_managed_package(root, "d-half", backend="vulkan", game_cs_bytes=half_game)
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "single expected"):
                ce.compare(good, good_pin, d_half, d_half_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 4. Extra unrelated change in Game.cs rejected
            d_extra_cs, d_extra_cs_pin, _ = _build_managed_package(
                root, "d-extra-cs", backend="vulkan", game_cs_bytes=f2_game + b"\n// extra\n"
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "single expected"):
                ce.compare(good, good_pin, d_extra_cs, d_extra_cs_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 5. Unrelated project.cpp change rejected
            d_cpp, d_cpp_pin, _ = _build_managed_package(
                root, "d-cpp", backend="vulkan", game_cs_bytes=f2_game,
                project_overrides={"project.cpp": (_REAL_PROJECT / "project.cpp").read_bytes() + b"\n"},
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "unrelated input changes"):
                ce.compare(good, good_pin, d_cpp, d_cpp_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 6. Unrelated template source change rejected
            d_tpl, d_tpl_pin, _ = _build_managed_package(
                root, "d-tpl", backend="vulkan", game_cs_bytes=f2_game,
                extra_source_hash=("managed/MainActivity.cs", _sha(b"modified-activity")),
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "unrelated input changes"):
                ce.compare(good, good_pin, d_tpl, d_tpl_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 7. Changed linked SDK archive rejected
            d_arch, d_arch_pin, _ = _build_managed_package(
                root, "d-arch", backend="vulkan", game_cs_bytes=f2_game,
                archive_override=("runtime/lib/libnova_runtime.a", _sha(b"different-runtime")),
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "archives changed"):
                ce.compare(good, good_pin, d_arch, d_arch_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 8. Backend mismatch rejected
            d_gles, d_gles_pin, _ = _build_managed_package(root, "d-gles", backend="gles3", game_cs_bytes=f2_game)
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "backend mismatch"):
                ce.compare(good, good_pin, d_gles, d_gles_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 9. Changed CoreCLR runtime binary rejected
            d_clr, d_clr_pin, _ = _build_managed_package(
                root, "d-clr", backend="vulkan", game_cs_bytes=f2_game, coreclr_bytes=b"swapped-coreclr"
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "libcoreclr.so changed"):
                ce.compare(good, good_pin, d_clr, d_clr_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 10. Changed libclrjit.so rejected
            d_jit, d_jit_pin, _ = _build_managed_package(
                root, "d-jit", backend="vulkan", game_cs_bytes=f2_game, clrjit_bytes=b"swapped-jit"
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "libclrjit.so"):
                ce.compare(good, good_pin, d_jit, d_jit_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 11. Stale managed assembly payload (not rebuilt!) rejected
            d_stale_asm, d_stale_asm_pin, _ = _build_managed_package(
                root, "d-stale-asm", backend="vulkan", game_cs_bytes=f2_game,
                assembly_blob_bytes=b"ASMBLOB:" + real_game,
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "rebuilt managed assembly"):
                ce.compare(good, good_pin, d_stale_asm, d_stale_asm_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 12. Missing managed assembly payload rejected
            d_no_asm, d_no_asm_pin, _ = _build_managed_package(
                root, "d-no-asm", backend="vulkan", game_cs_bytes=f2_game, include_assembly_blob=False
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "native library set"):
                ce.compare(good, good_pin, d_no_asm, d_no_asm_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 13. Mono sneaking into diagnostic APK rejected
            d_mono, d_mono_pin, _ = _build_managed_package(
                root, "d-mono", backend="vulkan", game_cs_bytes=f2_game,
                extra_apk_entries={"lib/arm64-v8a/libmonosgen-2.0.so": b"mono"},
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "CoreCLR, not Mono"):
                ce.compare(good, good_pin, d_mono, d_mono_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 14. Changed cooked content between normal and diagnostic rejected
            d_cnt, d_cnt_pin, _ = _build_managed_package(
                root, "d-cnt", backend="vulkan", game_cs_bytes=f2_game, content_q_override=b"NPK1q-modified"
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "p/q content"):
                ce.compare(good, good_pin, d_cnt, d_cnt_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 15. Spoofed buildId rejected
            d_spoof, d_spoof_pin, _ = _build_managed_package(
                root, "d-spoof", backend="vulkan", game_cs_bytes=f2_game, spoof_build_id="f" * 64
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "canonical"):
                ce.compare(good, good_pin, d_spoof, d_spoof_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 16. On-disk src/project/Game.cs tampered after receipt rejected
            d_tamper, d_tamper_pin, _ = _build_managed_package(
                root, "d-tamper", backend="vulkan", game_cs_bytes=f2_game, tamper_disk_game_cs=real_game
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "src/project/Game.cs"):
                ce.compare(good, good_pin, d_tamper, d_tamper_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 17. Extra untracked file in app/ rejected
            d_extra_app, d_extra_app_pin, _ = _build_managed_package(
                root, "d-extra-app", backend="vulkan", game_cs_bytes=f2_game,
                extra_app_file=("stray.bin", b"stray"),
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "inventory"):
                ce.compare(good, good_pin, d_extra_app, d_extra_app_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 18. Changed ELF DT_NEEDED (e.g. GLES3 fallback linked!) rejected
            d_needed, d_needed_pin, _ = _build_managed_package(
                root, "d-needed", backend="vulkan", game_cs_bytes=f2_game,
                needed_libs=["libEGL.so", "libGLESv3.so", "libandroid.so", "libvulkan.so"],
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "DT_NEEDED"):
                ce.compare(good, good_pin, d_needed, d_needed_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 19. Uppercase pin and duplicate JSON key in receipt rejected
            d_clean, d_clean_pin, _ = _build_managed_package(root, "d-clean", backend="vulkan", game_cs_bytes=f2_game)
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "invalid receipt pin"):
                ce.compare(good, good_pin.upper(), d_clean, d_clean_pin, variant=ce.VARIANT_FRAME2_THROW)

            dup_pkg = root / "d-dup-json"
            shutil.copytree(d_clean, dup_pkg)
            dup_raw = b'{"schema":"nova.platform.app.v1","schema":"nova.platform.app.v1"}\n'
            (dup_pkg / "receipt.json").write_bytes(dup_raw)
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "duplicate JSON key"):
                ce.compare(good, good_pin, dup_pkg, _sha(dup_raw), variant=ce.VARIANT_FRAME2_THROW)

            # 20. SDK buildId mismatch rejected
            d_sdk, d_sdk_pin, _ = _build_managed_package(
                root, "d-sdk", backend="vulkan", game_cs_bytes=f2_game, sdk_build_id=_sha(b"other-sdk")
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "SDK build identity"):
                ce.compare(good, good_pin, d_sdk, d_sdk_pin, variant=ce.VARIANT_FRAME2_THROW)

            # 21. Tampered embedded APK asset rejected
            d_asset, d_asset_pin, _ = _build_managed_package(
                root, "d-asset", backend="vulkan", game_cs_bytes=f2_game,
                apk_asset_override=("assets/p/startup.pack", b"CORRUPT-PACK"),
            )
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "digest mismatch"):
                ce.compare(good, good_pin, d_asset, d_asset_pin, variant=ce.VARIANT_FRAME2_THROW)

            # Restore check: clean pair passes
            ok = ce.compare(good, good_pin, d_clean, d_clean_pin, variant=ce.VARIANT_FRAME2_THROW)
            self.assertEqual(ok["status"], "PASSED_OFFLINE_ONLY")

    def test_check_log_frame2_throw_and_half_opacity(self):
        bid = "a" * 64
        # Valid frame2-throw log
        f2_log = _frame2_log(bid, "vulkan")
        res = ce.check_log(f2_log, build_id=bid, backend="vulkan", variant=ce.VARIANT_FRAME2_THROW, tick_status=9)
        self.assertEqual(res["presented"], 1)
        self.assertTrue(res["released"])

        # Negatives for frame2-throw
        for old, new, pattern in (
            (f'"appBuildId":"{bid}"', f'"appBuildId":"{"b" * 64}"', "appBuildId"),
            ('"managed":true', '"managed":false', "managed=true"),
            ('"development":true', '"development":false', "development=true"),
            ('"sourceReferences":0', '"sourceReferences":1', "sourceReferences"),
            ('"cancelled":0', '"cancelled":1', "0 cancellations"),
            ('"sdkCalls":8', '"sdkCalls":16', "SDK workload"),
            ('"r":255', '"r":128', "frame-1 color"),
            ('"frame":1', '"frame":true', "expected int"),
            ('"status":0', '"status":0,"status":0', "duplicate JSON key"),
        ):
            with self.subTest(case=old + "->" + new):
                mutated = f2_log.replace(old, new, 1)
                with self.assertRaisesRegex(ce.AndroidDiagnosticError, pattern):
                    ce.check_log(mutated, build_id=bid, backend="vulkan", variant=ce.VARIANT_FRAME2_THROW, tick_status=9)

        # Wrong tick_status or bool-as-int tick_status rejected
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "tick status 9"):
            ce.check_log(f2_log, build_id=bid, backend="vulkan", variant=ce.VARIANT_FRAME2_THROW, tick_status=0)
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "tick status 9"):
            ce.check_log(f2_log, build_id=bid, backend="vulkan", variant=ce.VARIANT_FRAME2_THROW, tick_status=True)

        # Second present event in frame2-throw must fail (frame 2 must NOT submit)
        second_present = f2_log.splitlines()[1].replace('"frame":1', '"frame":2').replace('"present":1', '"present":2')
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "exactly 1 frame"):
            ce.check_log(f2_log + second_present + "\n", build_id=bid, backend="vulkan", variant=ce.VARIANT_FRAME2_THROW)

        # Malformed JSON after NOVA_ANDROID prefix must fail closed
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "invalid JSON"):
            ce.check_log(f2_log + "NOVA_ANDROID {broken\n", build_id=bid, backend="vulkan", variant=ce.VARIANT_FRAME2_THROW)

        # Valid half-opacity log
        half_log = _half_opacity_log(bid, "gles3")
        hres = ce.check_log(half_log, build_id=bid, backend="gles3", variant=ce.VARIANT_HALF_OPACITY)
        self.assertEqual(hres["presented"], 2)
        self.assertEqual(hres["frames"], 3)
        self.assertEqual(hres["observedOutfits"], [0, 1])

        # Negatives for half-opacity: full opacity (255) or wrong alpha (128) rejected
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "half-opacity present color"):
            ce.check_log(half_log.replace('"r":128', '"r":255', 1), build_id=bid, backend="gles3",
                         variant=ce.VARIANT_HALF_OPACITY)
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "half-opacity present color"):
            ce.check_log(half_log.replace('"g":128', '"g":255', 1), build_id=bid, backend="gles3",
                         variant=ce.VARIANT_HALF_OPACITY)
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "half-opacity present color"):
            ce.check_log(half_log.replace('"a":255', '"a":128', 1), build_id=bid, backend="gles3",
                         variant=ce.VARIANT_HALF_OPACITY)
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "settlement counts"):
            ce.check_log(half_log.replace('"cancelled":1', '"cancelled":0', 1), build_id=bid, backend="gles3",
                         variant=ce.VARIANT_HALF_OPACITY)
        with self.assertRaisesRegex(ce.AndroidDiagnosticError, "must not contain error"):
            ce.check_log(
                half_log + 'NOVA_ANDROID {"event":"error","status":9,"frame":2}\n',
                build_id=bid, backend="gles3", variant=ce.VARIANT_HALF_OPACITY,
            )

    def test_replay_and_cli(self):
        real_game = (_REAL_PROJECT / "Game.cs").read_bytes()
        script = _HERE / "check_exception.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # CLI prepare
            prep_out = root / "cli-prep-half"
            p = subprocess.run(
                [sys.executable, "-B", str(script), "prepare",
                 "--project", str(_REAL_PROJECT), "--out", str(prep_out), "--variant", ce.VARIANT_HALF_OPACITY],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p.returncode, 0, p.stderr)
            prep_json = json.loads(p.stdout)
            self.assertEqual(prep_json["variant"], ce.VARIANT_HALF_OPACITY)

            # Build normal + diagnostic packages
            good, good_pin, _ = _build_managed_package(root, "pkg-std", backend="vulkan")
            diag, diag_pin, diag_rec = _build_managed_package(
                root, "pkg-f2", backend="vulkan", game_cs_bytes=ce.modified(real_game, ce.VARIANT_FRAME2_THROW)
            )

            # CLI compare using --fault / --fault-pin alias
            c = subprocess.run(
                [sys.executable, "-B", str(script), "compare",
                 "--package", str(good), "--pin", good_pin,
                 "--fault", str(diag), "--fault-pin", diag_pin,
                 "--variant", ce.VARIANT_FRAME2_THROW],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(c.returncode, 0, c.stderr)
            cmp_json = json.loads(c.stdout)
            self.assertEqual(cmp_json["status"], "PASSED_OFFLINE_ONLY")

            # Prepare replay evidence directory
            ev_dir = root / "evidence-f2"
            ev_dir.mkdir()
            log_text = _frame2_log(diag_rec["buildId"], "vulkan")
            (ev_dir / "logcat.log").write_text(log_text, encoding="utf-8")
            log_sha = _sha((ev_dir / "logcat.log").read_bytes())
            log_res = ce.check_log(
                log_text, build_id=diag_rec["buildId"], backend="vulkan",
                variant=ce.VARIANT_FRAME2_THROW, tick_status=9,
            )
            report = {
                "schema": "nova.platform.android.diagnostic_evidence.v1",
                "variant": ce.VARIANT_FRAME2_THROW,
                "backend": "vulkan",
                "normal": cmp_json["normal"],
                "diagnostic": cmp_json["diagnostic"],
                "isolation": cmp_json["isolation"],
                "log": log_res,
                "logcatSha256": log_sha,
                "tickStatus": 9,
            }
            report_bytes = _canonical(report) + b"\n"
            (ev_dir / "report.json").write_bytes(report_bytes)
            report_pin = _sha(report_bytes)

            # CLI replay succeeds
            r = subprocess.run(
                [sys.executable, "-B", str(script), "replay",
                 "--package", str(good), "--pin", good_pin,
                 "--diagnostic", str(diag), "--diagnostic-pin", diag_pin,
                 "--out", str(ev_dir), "--report-pin", report_pin,
                 "--variant", ce.VARIANT_FRAME2_THROW],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue(json.loads(r.stdout)["replayed"])

            # Tampered logcat fails replay with exit code 1
            (ev_dir / "logcat.log").write_text(log_text + "\n", encoding="utf-8")
            bad_r = subprocess.run(
                [sys.executable, "-B", str(script), "replay",
                 "--package", str(good), "--pin", good_pin,
                 "--diagnostic", str(diag), "--diagnostic-pin", diag_pin,
                 "--out", str(ev_dir), "--report-pin", report_pin,
                 "--variant", ce.VARIANT_FRAME2_THROW],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(bad_r.returncode, 1)

            # Half-opacity replay end-to-end
            half_diag, half_pin, half_rec = _build_managed_package(
                root, "pkg-half", backend="vulkan", game_cs_bytes=ce.modified(real_game, ce.VARIANT_HALF_OPACITY)
            )
            half_cmp = ce.compare(good, good_pin, half_diag, half_pin, variant=ce.VARIANT_HALF_OPACITY)
            ev_half = root / "evidence-half"
            ev_half.mkdir()
            half_log_text = _half_opacity_log(half_rec["buildId"], "vulkan")
            (ev_half / "logcat.log").write_text(half_log_text, encoding="utf-8")
            half_log_sha = _sha((ev_half / "logcat.log").read_bytes())
            half_log_res = ce.check_log(
                half_log_text, build_id=half_rec["buildId"], backend="vulkan", variant=ce.VARIANT_HALF_OPACITY
            )
            half_report = {
                "schema": "nova.platform.android.diagnostic_evidence.v1",
                "variant": ce.VARIANT_HALF_OPACITY,
                "backend": "vulkan",
                "normal": half_cmp["normal"],
                "diagnostic": half_cmp["diagnostic"],
                "isolation": half_cmp["isolation"],
                "log": half_log_res,
                "logcatSha256": half_log_sha,
            }
            half_report_bytes = _canonical(half_report) + b"\n"
            (ev_half / "report.json").write_bytes(half_report_bytes)
            replayed_half = ce.replay(
                good, good_pin, half_diag, half_pin, ev_half, _sha(half_report_bytes),
                variant=ce.VARIANT_HALF_OPACITY,
            )
            self.assertTrue(replayed_half["replayed"])
            self.assertEqual(replayed_half["log"]["observedOutfits"], [0, 1])

            # Evidence directory inside package rejected
            nested_ev = diag / "inside-ev"
            nested_ev.mkdir()
            with self.assertRaisesRegex(ce.AndroidDiagnosticError, "unsafe evidence location"):
                ce.replay(good, good_pin, diag, diag_pin, nested_ev, report_pin, variant=ce.VARIANT_FRAME2_THROW)

    def test_optional_real_android_managed_package_unpack(self):
        if not (_REAL_ANDROID_PKG / "receipt.json").is_file():
            self.skipTest("optional real Android package not present")
        pin = _sha((_REAL_ANDROID_PKG / "receipt.json").read_bytes())
        unpacked = ce.unpack_managed_package(_REAL_ANDROID_PKG, pin)
        self.assertEqual(unpacked["receipt"]["backend"], "gles3")
        self.assertEqual(unpacked["receipt"]["language"], "managed")
        self.assertEqual(unpacked["receipt"]["profile"], "development")
        self.assertIn("lib/arm64-v8a/libassemblies.arm64-v8a.blob.so", unpacked["apkEntries"])


if __name__ == "__main__":
    unittest.main()
