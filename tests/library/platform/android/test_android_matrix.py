"""Unit, negative/restore, CLI determinism, and optional real-APK tests for check_android_matrix.py."""
from __future__ import annotations

from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import shutil
import struct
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
import check_android_matrix as cam
from historical_inputs import android_inputs

_REAL_RUN_ROOT = android_inputs()[0]
_PROJECT_DIR = _ROOT / "tests/library/platform/project"


def _sha(data: bytes) -> str:
    return sha256(data).hexdigest()


def _canonical_bytes(obj: dict) -> bytes:
    return builder._canonical(obj) + b"\n"


def _build_elf64_aarch64(needed: list[str], markers: list[bytes], *,
                         use_section_headers: bool = True,
                         machine: int = 183) -> bytes:
    """Build a minimal valid 64-bit LE ELF with DT_NEEDED entries and payload markers."""
    dynstr = bytearray(b"\x00")
    offsets = []
    for lib in needed:
        offsets.append(len(dynstr))
        dynstr.extend(lib.encode("utf-8") + b"\x00")
    dynstr_bytes = bytes(dynstr)

    # Dynamic entries: DT_NEEDED (1), DT_STRTAB (5), DT_STRSZ (10), DT_NULL (0).
    payload_bytes = b"\x00" + b"\x00".join(markers) + b"\x00"

    if use_section_headers:
        dyn_entries = bytearray()
        for off in offsets:
            dyn_entries.extend(struct.pack("<qQ", 1, off))
        dyn_entries.extend(struct.pack("<qQ", 10, len(dynstr_bytes)))
        dyn_entries.extend(struct.pack("<qQ", 0, 0))
        dyn_bytes = bytes(dyn_entries)

        ehdr_size = 64
        dyn_off = ehdr_size
        str_off = dyn_off + len(dyn_bytes)
        pay_off = str_off + len(dynstr_bytes)
        sh_off = (pay_off + len(payload_bytes) + 7) & ~7
        pad = b"\x00" * (sh_off - (pay_off + len(payload_bytes)))

        # ELF64 header
        ehdr = bytearray(64)
        ehdr[0:4] = b"\x7fELF"
        ehdr[4] = 2  # ELFCLASS64
        ehdr[5] = 1  # ELFDATA2LSB
        ehdr[6] = 1  # EV_CURRENT
        struct.pack_into("<HHI", ehdr, 16, 3, machine, 1)  # ET_DYN, e_machine, EV_CURRENT
        struct.pack_into("<QQ", ehdr, 32, 0, sh_off)       # e_phoff=0, e_shoff
        struct.pack_into("<HHHHHH", ehdr, 52, 64, 56, 0, 64, 3, 0)

        # 3 section headers: [0]=NULL, [1]=SHT_DYNAMIC(6) linking to [2], [2]=SHT_STRTAB(3)
        sh0 = bytes(64)
        sh1 = struct.pack("<IIQQQQIIQQ", 0, 6, 0, 0, dyn_off, len(dyn_bytes), 2, 0, 8, 16)
        sh2 = struct.pack("<IIQQQQIIQQ", 0, 3, 0, 0, str_off, len(dynstr_bytes), 0, 0, 1, 0)
        return bytes(ehdr) + dyn_bytes + dynstr_bytes + payload_bytes + pad + sh0 + sh1 + sh2

    # Stripped ELF (no section headers): PT_LOAD (1) + PT_DYNAMIC (2)
    ehdr_size = 64
    ph_off = ehdr_size
    ph_size = 56 * 2
    dyn_off = ph_off + ph_size
    # Reserve space for len(offsets) DT_NEEDED + DT_STRTAB + DT_STRSZ + DT_NULL
    dyn_size = (len(offsets) + 3) * 16
    str_off = dyn_off + dyn_size
    base_vaddr = 0x10000
    dyn_entries = bytearray()
    for off in offsets:
        dyn_entries.extend(struct.pack("<qQ", 1, off))
    dyn_entries.extend(struct.pack("<qQ", 5, base_vaddr + str_off))  # DT_STRTAB
    dyn_entries.extend(struct.pack("<qQ", 10, len(dynstr_bytes)))    # DT_STRSZ
    dyn_entries.extend(struct.pack("<qQ", 0, 0))
    dyn_bytes = bytes(dyn_entries)
    total_len = str_off + len(dynstr_bytes) + len(payload_bytes)

    ehdr = bytearray(64)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 2
    ehdr[5] = 1
    ehdr[6] = 1
    struct.pack_into("<HHI", ehdr, 16, 3, machine, 1)
    struct.pack_into("<QQ", ehdr, 32, ph_off, 0)  # e_phoff, e_shoff=0
    struct.pack_into("<HHHHHH", ehdr, 52, 64, 56, 2, 64, 0, 0)

    ph_load = struct.pack("<IIQQQQQQ", 1, 5, 0, base_vaddr, base_vaddr, total_len, total_len, 0x1000)
    ph_dyn = struct.pack("<IIQQQQQQ", 2, 6, dyn_off, base_vaddr + dyn_off, base_vaddr + dyn_off,
                         len(dyn_bytes), len(dyn_bytes), 8)
    return bytes(ehdr) + ph_load + ph_dyn + dyn_bytes + dynstr_bytes + payload_bytes


def _write_content_slot(slot_dir: Path, *, profile: str, build_id: str, compatibility: str,
                        startup_block: bytes, ondemand_block: bytes) -> tuple[Path, str]:
    slot_dir.mkdir(parents=True)
    header = b"NPK1" + (b"\x00" * 12) + bytes.fromhex(compatibility)
    assert len(header) == 48

    startup_pack = header + startup_block
    ondemand_pack = header + ondemand_block
    (slot_dir / "startup.pack").write_bytes(startup_pack)
    (slot_dir / "onDemand.pack").write_bytes(ondemand_pack)

    packs = {
        "startup": {"file": "startup.pack", "size": len(startup_pack), "sha256": _sha(startup_pack)},
        "onDemand": {"file": "onDemand.pack", "size": len(ondemand_pack), "sha256": _sha(ondemand_pack)},
    }
    guid_a = "11111111-1111-1111-1111-111111111111"
    guid_b = "22222222-2222-2222-2222-222222222222"
    catalog = {
        "schema": "nova.library.catalog",
        "version": 1,
        "target": "android",
        "compatibility": compatibility,
        "packs": packs,
        "graph": {
            "startup": [guid_a],
            "onDemand": [guid_b],
            "groups": {"startup": [guid_a], "onDemand": [guid_b]},
        },
        "assets": {
            guid_a: {
                "key": "v05/startup_mesh",
                "typeGuid": "aaaa0000-0000-0000-0000-000000000001",
                "pack": "startup",
                "offset": 48,
                "size": len(startup_block),
                "sha256": _sha(startup_block),
            },
            guid_b: {
                "key": "v05/ondemand_tex",
                "typeGuid": "bbbb0000-0000-0000-0000-000000000002",
                "pack": "onDemand",
                "offset": 48,
                "size": len(ondemand_block),
                "sha256": _sha(ondemand_block),
            },
        },
    }
    cat_bytes = _canonical_bytes(catalog)
    (slot_dir / "catalog.json").write_bytes(cat_bytes)
    content_rev = _sha(cat_bytes)

    delivery = {
        "schema": "nova.library.delivery.v1",
        "linked": False,
        "target": "android",
        "profile": profile,
        "abi": 1 if profile == "development" else 3,
        "buildId": build_id,
        "compatibility": compatibility,
        "contentRevision": content_rev,
        "catalog": {"file": "catalog.json", "sha256": content_rev},
        "packs": packs,
    }
    if profile == "development":
        src_map = {
            "buildId": build_id,
            "contentRevision": content_rev,
            "groups": catalog["graph"]["groups"],
            "assets": {guid_a: "assets/startup.mesh", guid_b: "assets/ondemand.tex"},
        }
        src_bytes = _canonical_bytes(src_map)
        (slot_dir / "sources.json").write_bytes(src_bytes)
        delivery["sourceMap"] = {"file": "sources.json", "sha256": _sha(src_bytes)}

    del_bytes = _canonical_bytes(delivery)
    (slot_dir / "delivery.json").write_bytes(del_bytes)
    return slot_dir, _sha(del_bytes)


def _build_v05_content_pair(root: Path, profile: str, *, q_salt: bytes = b"q-v05") -> tuple[Path, str, Path, str]:
    base = root / f"content_{profile}_{_sha(q_salt)[:8]}"
    build_id = _sha(f"v05-content-build-{profile}".encode())
    compat = _sha(f"v05-compat-{profile}".encode())
    p_start = b"NBL1p-startup-cooked-block"
    p_ondem = b"NBL1p-ondemand-cooked-block"
    q_start = b"NBL1p-startup-cooked-block"
    q_ondem = b"NBL1" + q_salt + b"-ondemand-cooked-block"
    p_dir, p_pin = _write_content_slot(
        base / "p", profile=profile, build_id=build_id, compatibility=compat,
        startup_block=p_start, ondemand_block=p_ondem,
    )
    q_dir, q_pin = _write_content_slot(
        base / "q", profile=profile, build_id=build_id, compatibility=compat,
        startup_block=q_start, ondemand_block=q_ondem,
    )
    return p_dir, p_pin, q_dir, q_pin


def _build_android_kit(root: Path, *, tag: str = "kit",
                       alias_vulkan_to_gles3: bool = False,
                       with_halo: bool = True,
                       split_resources: bool = False,
                       salt: bytes = b"kit-1") -> tuple[Path, str]:
    kit_dir = root / tag
    sdk_dir = kit_dir / "sdk"
    sdk_dir.mkdir(parents=True)

    lang_build_id = _sha(b"android-lang-sdk-" + salt)
    manifest_path = sdk_dir / "language/share/NovaLanguage/manifest.json"
    manifest_path.parent.mkdir(parents=True)
    manifest = {
        "platform": "android",
        "callConvention": "cdecl",
        "abiVersion": 1,
        "buildId": lang_build_id,
    }
    if not with_halo:
        manifest.update(functions={"Api": {"batch": ["Status"]}}, descriptionVersion=1)
    manifest_path.write_bytes(_canonical_bytes(manifest))

    common = (
        "runtime/lib/libnova_runtime.a",
        "language/lib/libnova_language.a",
        "world/lib/libnova_world.a",
        "resources/lib/libnova_resources.a",
        "resources/lib/libnova_world_resources.a",
    )
    if with_halo:
        common += ("ship/lib/libnova_halo.a",)
    if split_resources:
        common += (
            "resources/ship/lib/libnova_resources.a",
            "resources/ship/lib/libnova_world_resources.a",
        )
    for rel in common:
        p = sdk_dir / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b"!<arch>\n" + rel.encode("ascii") + b":" + salt)

    for backend in ("gles3", "vulkan"):
        for tier in ("dev", "ship"):
            rel = f"graphics/{backend}/{tier}/lib/libnova_graphics.a"
            p = sdk_dir / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            tag_backend = "gles3" if (alias_vulkan_to_gles3 and backend == "vulkan") else backend
            p.write_bytes(b"!<arch>\n" + f"{tag_backend}:{tier}".encode("ascii") + b":" + salt)

    for key, origin in builder._templates("android"):
        dst = kit_dir / key
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(origin, dst)

    return kit_dir, _pin_android_kit(kit_dir, lang_build_id)


def _pin_android_kit(kit_dir: Path, lang_build_id: str) -> str:
    files = builder._files(kit_dir, exclude="kit.json")
    sdk_files = {k[4:]: v for k, v in files.items() if k.startswith("sdk/")}
    sdk_pin = _sha(_canonical_bytes(sdk_files))
    kit_obj = {
        "schema": "nova.platform.kit.v1",
        "target": "android",
        "sdkSha256": sdk_pin,
        "languageBuildId": lang_build_id,
        "files": files,
    }
    kit_bytes = _canonical_bytes(kit_obj)
    (kit_dir / "kit.json").write_bytes(kit_bytes)
    return _sha(kit_bytes)


def _default_tools(backend: str, language: str, *, salt: str = "t1") -> dict[str, str]:
    tools = {
        "cmake": _sha(f"cmake-{salt}".encode()),
        "ninja": _sha(f"ninja-{salt}".encode()),
        "ndkToolchain": _sha(f"ndk-{salt}".encode()),
        "aapt2": _sha(f"aapt2-{salt}".encode()),
        "backend": backend,
    }
    if language == "managed":
        tools.update({
            "dotnet": _sha(f"dotnet-{salt}".encode()),
            "dotnetSdk": "10.0.403",
            "MSBuild.dll": _sha(f"msbuild-{salt}".encode()),
            "Roslyn/bincore/csc.dll": _sha(f"csc-{salt}".encode()),
            "Roslyn/bincore/Microsoft.CodeAnalysis.CSharp.dll": _sha(f"roslyn-{salt}".encode()),
        })
    return tools


def _default_needed(backend: str) -> list[str]:
    base = ["libandroid.so", "libc.so", "libdl.so", "liblog.so", "libm.so"]
    if backend == "vulkan":
        return sorted(base + ["libvulkan.so"])
    return sorted(base + ["libEGL.so", "libGLESv3.so"])


def _build_android_package(
    root: Path,
    *,
    kit_dir: Path,
    kit_pin: str,
    project_dir: Path,
    p_dir: Path,
    p_pin: str,
    q_dir: Path,
    q_pin: str,
    backend: str,
    profile: str,
    language: str,
    tag: str = "",
    elf_needed_override: list[str] | None = None,
    receipt_needed_override: list[str] | None = None,
    archives_override: dict[str, str] | None = None,
    extra_apk_entries: dict[str, bytes] | None = None,
    omit_coreclr: bool = False,
    leak_shipping_path: bytes | None = None,
    use_section_headers: bool = True,
    tools_salt: str = "t1",
    tamper_link_map: bool = False,
) -> tuple[Path, str]:
    kit = builder._read(kit_dir / "kit.json", kit_pin)
    project_files = builder._files(project_dir)
    content = builder._pair(p_dir, p_pin, q_dir, q_pin, "android", profile)
    abi = 1 if profile == "development" else 3

    suffix = f"_{tag}" if tag else ""
    pkg = root / f"pkg_{backend}_{profile}_{language}{suffix}"
    src_dir = pkg / "src"
    work_dir = pkg / "work"
    app_dir = pkg / "app"
    (work_dir / "native").mkdir(parents=True)
    shutil.copytree(kit_dir / "src", src_dir)
    shutil.copytree(project_dir, src_dir / "project")
    shutil.copytree(p_dir, app_dir / "p")
    shutil.copytree(q_dir, app_dir / "q")

    header_bytes = builder._header(content, abi).encode("ascii")
    (src_dir / "generated").mkdir()
    (src_dir / "generated/packages.hpp").write_bytes(header_bytes)
    expected_sources = builder._files(src_dir)

    tools = _default_tools(backend, language, salt=tools_salt)
    inputs = {
        "target": "android",
        "language": language,
        "profile": profile,
        "abi": abi,
        "kit": kit_pin,
        "languageBuildId": kit["languageBuildId"],
        "sdkSha256": kit["sdkSha256"],
        "tools": tools,
        "project": project_files,
        "sources": expected_sources,
        "content": content,
    }
    build_id = _sha(builder._canonical(inputs))

    needed = sorted(elf_needed_override if elf_needed_override is not None else _default_needed(backend))
    markers = [
        build_id.encode("ascii"),
        content["p"]["delivery"].encode("ascii"),
        content["q"]["delivery"].encode("ascii"),
    ]
    if leak_shipping_path is not None:
        markers.append(leak_shipping_path)
    host_so = _build_elf64_aarch64(needed, markers, use_section_headers=use_section_headers)

    apk_path = app_dir / "NovaGame.apk"
    with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_STORED) as zf:
        zf.writestr("lib/arm64-v8a/libnova_android_host.so", host_so)
        if language == "managed" and not omit_coreclr:
            zf.writestr("lib/arm64-v8a/libcoreclr.so", _build_elf64_aarch64(["libc.so"], [b"coreclr"]))
            zf.writestr("classes.dex", b"dex\n035\x00")
        for slot in ("p", "q"):
            for name in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                zf.writestr(f"assets/{slot}/{name}", (app_dir / slot / name).read_bytes())
        if extra_apk_entries:
            for k, v in extra_apk_entries.items():
                zf.writestr(k, v)

    link_map_path = work_dir / "native/nova_android_host.map"
    link_map_path.write_bytes(f"link map for {build_id}\n".encode("ascii"))
    map_sha = _sha(link_map_path.read_bytes())
    if tamper_link_map:
        link_map_path.write_bytes(b"tampered link map\n")

    tier = "dev" if profile == "development" else "ship"
    archive_names = (
        f"graphics/{backend}/{tier}/lib/libnova_graphics.a",
        "language/lib/libnova_language.a",
        "resources/lib/libnova_world_resources.a",
        "world/lib/libnova_world.a",
        "resources/lib/libnova_resources.a",
        "runtime/lib/libnova_runtime.a",
    )
    if "sdk/ship/lib/libnova_halo.a" in kit["files"]:
        archive_names += ("ship/lib/libnova_halo.a",)
    if archives_override is not None:
        archives = archives_override
    else:
        archives = {name: kit["files"]["sdk/" + name] for name in archive_names}

    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "android",
        "backend": backend,
        "profile": profile,
        "language": language,
        "linked": True,
        "entry": "NovaGame.apk",
        "buildId": build_id,
        "sdkBuildId": kit["languageBuildId"],
        "languageBuildId": kit["languageBuildId"],
        "content": content,
        "inputs": inputs,
        "files": builder._files(app_dir),
        "archives": archives,
        "map": "native/nova_android_host.map",
        "mapSha256": map_sha,
        "elf": {
            "needed": receipt_needed_override if receipt_needed_override is not None else needed,
            "soSha256": _sha(host_so),
        },
    }
    raw_receipt = _canonical_bytes(receipt)
    (pkg / "receipt.json").write_bytes(raw_receipt)
    return pkg, _sha(raw_receipt)


def _build_full_matrix(root: Path, *, kit_dir: Path | None = None, kit_pin: str | None = None,
                       overrides: dict[tuple[str, str, str], dict] | None = None):
    if kit_dir is None or kit_pin is None:
        kit_dir, kit_pin = _build_android_kit(root)
    dev_content = _build_v05_content_pair(root, "development")
    ship_content = _build_v05_content_pair(root, "shipping")
    packages = []
    overrides = overrides or {}
    for backend, profile, language in cam.REQUIRED_VARIANTS:
        p_dir, p_pin, q_dir, q_pin = dev_content if profile == "development" else ship_content
        extra = dict(overrides.get((backend, profile, language), {}))
        pkg, pin = _build_android_package(
            root,
            kit_dir=kit_dir,
            kit_pin=kit_pin,
            project_dir=_PROJECT_DIR,
            p_dir=extra.pop("p_dir", p_dir),
            p_pin=extra.pop("p_pin", p_pin),
            q_dir=extra.pop("q_dir", q_dir),
            q_pin=extra.pop("q_pin", q_pin),
            backend=backend,
            profile=profile,
            language=language,
            **extra,
        )
        packages.append((pkg, pin))
    return kit_dir, kit_pin, packages


class AndroidMatrixUnitTests(unittest.TestCase):
    def test_elf64_parser_supports_section_and_stripped_program_headers(self):
        needed = _default_needed("vulkan")
        elf_sec = _build_elf64_aarch64(needed, [b"id"], use_section_headers=True)
        self.assertEqual(cam.parse_elf64_aarch64_needed(elf_sec), needed)

        elf_ph = _build_elf64_aarch64(needed, [b"id"], use_section_headers=False)
        self.assertEqual(cam.parse_elf64_aarch64_needed(elf_ph), needed)

        # Wrong architecture (x86_64 == 62) must fail
        elf_x86 = _build_elf64_aarch64(needed, [b"id"], machine=62)
        with self.assertRaisesRegex(cam.AndroidMatrixError, "AArch64"):
            cam.parse_elf64_aarch64_needed(elf_x86)

        # Header-only fake ELF without dynamic table must fail
        bare_elf = bytearray(64)
        bare_elf[0:4] = b"\x7fELF"
        bare_elf[4] = 2
        bare_elf[5] = 1
        bare_elf[18:20] = b"\xb7\x00"
        with self.assertRaisesRegex(cam.AndroidMatrixError, "missing dynamic"):
            cam.parse_elf64_aarch64_needed(bytes(bare_elf))

    def test_check_libraries_strict_android_archive_roles(self):
        common = {
            "runtime/lib/libnova_runtime.a": "r",
            "ship/lib/libnova_halo.a": "h",
            "language/lib/libnova_language.a": "l",
            "world/lib/libnova_world.a": "w",
            "resources/lib/libnova_resources.a": "res",
            "resources/lib/libnova_world_resources.a": "wres",
        }
        gfx = {
            "graphics/gles3/dev/lib/libnova_graphics.a": "gdev",
            "graphics/gles3/ship/lib/libnova_graphics.a": "gship",
            "graphics/vulkan/dev/lib/libnova_graphics.a": "vdev",
            "graphics/vulkan/ship/lib/libnova_graphics.a": "vship",
        }
        installed = {"sdk/" + k: v for k, v in (common | gfx).items()}

        for backend, profile, language in cam.REQUIRED_VARIANTS:
            tier = "dev" if profile == "development" else "ship"
            gfx_key = f"graphics/{backend}/{tier}/lib/libnova_graphics.a"
            valid = common | {gfx_key: gfx[gfx_key]}
            cam.check_libraries(backend, profile, language, valid, installed)

            # Swapping in any other graphics archive (wrong backend or wrong profile) must fail
            for other_key, other_val in gfx.items():
                if other_key == gfx_key:
                    continue
                wrong = common | {other_key: other_val}
                with self.assertRaisesRegex(cam.AndroidMatrixError, "wrong Android archive set"):
                    cam.check_libraries(backend, profile, language, wrong, installed)

            # Digest mismatch must fail
            tampered = dict(valid)
            tampered[gfx_key] = "tampered"
            with self.assertRaisesRegex(cam.AndroidMatrixError, "differs"):
                cam.check_libraries(backend, profile, language, tampered, installed)

    def test_group_unit_completeness_duplicates_and_invariants(self):
        rows = []
        for idx, (backend, profile, language) in enumerate(cam.REQUIRED_VARIANTS):
            rows.append({
                "target": "android",
                "backend": backend,
                "profile": profile,
                "language": language,
                "receipt": f"r{idx}",
                "buildId": f"b{idx}",
                "kit": "kit-pin-1",
                "tools": _default_tools(backend, language),
                "content": {"slot": profile},
                "assets": {"p": {"a": ["k", "t", "1"]}, "q": {"a": ["k", "t", "2"]}},
                "apk": {
                    "apkSha256": f"apk{idx}",
                    "hostSoSha256": f"so{idx}",
                    "needed": _default_needed(backend),
                    "vmRuntime": "none" if language == "native" else "coreclr",
                    "shippingIsolated": profile == "shipping",
                },
            })

        grouped = cam.group(rows)
        self.assertEqual(len(grouped), 8)
        self.assertEqual(
            list(grouped.keys()),
            sorted(f"android/{b}/{p}/{l}" for b, p, l in cam.REQUIRED_VARIANTS),
        )

        # Dropping or duplicating any of the 8 rows must fail
        for i, row in enumerate(rows):
            with self.subTest(drop=i):
                with self.assertRaisesRegex(cam.AndroidMatrixError, "missing"):
                    cam.group(rows[:i] + rows[i + 1:])
            with self.subTest(dup=i):
                with self.assertRaisesRegex(cam.AndroidMatrixError, "duplicate"):
                    cam.group(rows + [row])

        # Mixed kit, changed assets, changed content, changed tools, reused receipt/buildId/apkSha256
        mutations = [
            ("kit", lambda rs: rs[-1].__setitem__("kit", "other-kit")),
            ("assets", lambda rs: rs[-1].__setitem__("assets", {"p": {"a": ["k", "t", "9"]}, "q": {"a": ["k", "t", "2"]}})),
            ("content_mismatch", lambda rs: rs[-1].__setitem__("content", {"slot": "different"})),
            ("dev_equals_ship", lambda rs: [r.__setitem__("content", {"slot": "same"}) for r in rs]),
            ("tools_divergence", lambda rs: rs[-1]["tools"].__setitem__("cmake", "different-cmake")),
            ("tools_backend", lambda rs: rs[-1]["tools"].__setitem__("backend", "gles3")),
            ("reused_receipt", lambda rs: rs[-1].__setitem__("receipt", rs[0]["receipt"])),
            ("reused_buildId", lambda rs: rs[-1].__setitem__("buildId", rs[0]["buildId"])),
            ("reused_apkSha", lambda rs: rs[-1]["apk"].__setitem__("apkSha256", rs[0]["apk"]["apkSha256"])),
            ("reused_soSha", lambda rs: rs[-1]["apk"].__setitem__("hostSoSha256", rs[0]["apk"]["hostSoSha256"])),
        ]
        for label, mutate in mutations:
            with self.subTest(mutation=label):
                bad = deepcopy(rows)
                mutate(bad)
                with self.assertRaises(cam.AndroidMatrixError):
                    cam.group(bad)

        # Clean restore passes
        self.assertEqual(len(cam.group(rows)), 8)


class AndroidMatrixIntegrationAndNegativeTests(unittest.TestCase):
    def test_split_resources_match_the_selected_profile_and_kit(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit_dir, kit_pin = _build_android_kit(root, split_resources=True)
            kit = cam.kit_input(kit_dir, kit_pin)
            installed = kit["files"]
            overrides = {}
            for backend, profile, language in cam.REQUIRED_VARIANTS:
                tier = "dev" if profile == "development" else "ship"
                resource_dir = "resources" if profile == "development" else "resources/ship"
                paths = (
                    "runtime/lib/libnova_runtime.a",
                    "ship/lib/libnova_halo.a",
                    "language/lib/libnova_language.a",
                    "world/lib/libnova_world.a",
                    f"graphics/{backend}/{tier}/lib/libnova_graphics.a",
                    f"{resource_dir}/lib/libnova_resources.a",
                    f"{resource_dir}/lib/libnova_world_resources.a",
                )
                archives = {path: installed["sdk/" + path] for path in paths}
                overrides[backend, profile, language] = {"archives_override": archives}

                # Both pairs are genuine kit files. Picking either role from
                # the other profile must fail even with its matching digest.
                other_dir = "resources/ship" if profile == "development" else "resources"
                wrong_pair = dict(archives)
                for path in paths[-2:]:
                    other = other_dir + "/lib/" + Path(path).name
                    other_hash = installed["sdk/" + other]
                    with self.subTest(backend=backend, profile=profile, language=language, archive=path):
                        mixed = dict(archives)
                        del mixed[path]
                        mixed[other] = other_hash
                        with self.assertRaisesRegex(cam.AndroidMatrixError, "wrong Android archive set"):
                            cam.check_libraries(backend, profile, language, mixed, installed)
                        with self.assertRaisesRegex(cam.AndroidMatrixError, "differs"):
                            cam.check_libraries(backend, profile, language, archives | {path: other_hash}, installed)
                    del wrong_pair[path]
                    wrong_pair[other] = other_hash
                with self.assertRaisesRegex(cam.AndroidMatrixError, "wrong Android archive set"):
                    cam.check_libraries(backend, profile, language, wrong_pair, installed)

            _, _, packages = _build_full_matrix(root, kit_dir=kit_dir, kit_pin=kit_pin, overrides=overrides)
            result = cam.audit_android_matrix(kit_dir, kit_pin, packages, _PROJECT_DIR)
            self.assertEqual(result["matrix"]["verified"], 8)
            self.assertEqual(result["deviceExecution"], "not_run")

    def test_incomplete_shipping_resource_install_never_falls_back(self):
        with tempfile.TemporaryDirectory() as tmp:
            kit_dir, kit_pin = _build_android_kit(Path(tmp), split_resources=True)
            build_id = cam.kit_input(kit_dir, kit_pin)["languageBuildId"]
            for role in ("resources", "world_resources"):
                with self.subTest(missing=role):
                    rel = f"sdk/resources/ship/lib/libnova_{role}.a"
                    archive = kit_dir / rel
                    saved = archive.read_bytes()
                    archive.unlink()
                    partial = _pin_android_kit(kit_dir, build_id)
                    with self.assertRaisesRegex(cam.AndroidMatrixError, "incomplete Android shipping resources"):
                        cam.kit_input(kit_dir, partial)
                    archive.write_bytes(saved)
                    self.assertEqual(_pin_android_kit(kit_dir, build_id), kit_pin)
                    cam.kit_input(kit_dir, kit_pin)

    def test_only_the_world_bridge_may_match_across_resource_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            kit_dir, kit_pin = _build_android_kit(Path(tmp), split_resources=True)
            build_id = cam.kit_input(kit_dir, kit_pin)["languageBuildId"]
            for role in ("world_resources", "resources"):
                name = f"lib/libnova_{role}.a"
                shutil.copyfile(kit_dir / "sdk/resources" / name, kit_dir / "sdk/resources/ship" / name)
                pin = _pin_android_kit(kit_dir, build_id)
                if role == "world_resources":
                    cam.kit_input(kit_dir, pin)
                else:
                    with self.assertRaisesRegex(cam.AndroidMatrixError, "aliases development"):
                        cam.kit_input(kit_dir, pin)

    def test_no_halo_matrix_binds_archives_to_pinned_language_profile(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit_dir, pin = _build_android_kit(root, with_halo=False)
            kit = cam.kit_input(kit_dir, pin)
            _, _, packages = _build_full_matrix(root, kit_dir=kit_dir, kit_pin=pin)
            report = cam.audit_android_matrix(kit_dir, pin, packages, _PROJECT_DIR)
            self.assertEqual(report["matrix"]["verified"], 8)
            halo = "ship/lib/libnova_halo.a"
            for folder, _ in packages:
                receipt = json.loads((folder / "receipt.json").read_bytes())
                self.assertNotIn(halo, receipt["archives"])
                with self.assertRaisesRegex(cam.AndroidMatrixError, "wrong Android archive set"):
                    cam.check_libraries(receipt["backend"], receipt["profile"], receipt["language"],
                                        receipt["archives"] | {halo: "a" * 64}, kit["files"])
            # Even a newly pinned kit must not mix Language profiles and archives.
            extra = kit_dir / "sdk" / halo
            extra.parent.mkdir(parents=True)
            extra.write_bytes(b"!<arch>\n")
            with self.assertRaisesRegex(cam.AndroidMatrixError, "Halo archive disagrees"):
                cam.kit_input(kit_dir, _pin_android_kit(kit_dir, kit["languageBuildId"]))
            legacy, old_pin = _build_android_kit(root, tag="legacy")
            old = cam.kit_input(legacy, old_pin)
            (legacy / "sdk" / halo).unlink()
            with self.assertRaisesRegex(cam.AndroidMatrixError, "Halo archive disagrees"):
                cam.kit_input(legacy, _pin_android_kit(legacy, old["languageBuildId"]))

    def test_full_8_configuration_matrix_passes_and_cli_is_deterministic(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit_dir, kit_pin, packages = _build_full_matrix(root)

            report = cam.audit_android_matrix(kit_dir, kit_pin, packages, _PROJECT_DIR)
            self.assertEqual(report["schema"], cam.MATRIX_SCHEMA)
            self.assertEqual(report["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(report["deviceExecution"], "not_run")
            self.assertEqual(report["target"], "android")
            self.assertEqual(report["kit"]["pin"], kit_pin)
            self.assertEqual(report["matrix"]["expected"], 8)
            self.assertEqual(report["matrix"]["verified"], 8)
            self.assertEqual(len(report["builds"]), 8)

            for key, row in report["builds"].items():
                _, backend, profile, language = key.split("/")
                if backend == "vulkan":
                    self.assertIn("libvulkan.so", row["apk"]["needed"])
                    self.assertNotIn("libGLESv3.so", row["apk"]["needed"])
                    self.assertNotIn("libEGL.so", row["apk"]["needed"])
                else:
                    self.assertIn("libGLESv3.so", row["apk"]["needed"])
                    self.assertIn("libEGL.so", row["apk"]["needed"])
                    self.assertNotIn("libvulkan.so", row["apk"]["needed"])
                self.assertEqual(row["apk"]["vmRuntime"], "none" if language == "native" else "coreclr")
                self.assertEqual(row["apk"]["shippingIsolated"], profile == "shipping")

            # CLI run twice with reversed --app order must produce byte-for-byte identical report & archives
            script = _HERE / "check_android_matrix.py"
            out_a, out_b = root / "report_a.json", root / "report_b.json"
            arc_a, arc_b = root / "archives_a", root / "archives_b"

            def run_cli(pkgs, out_path, arc_path):
                cmd = [
                    sys.executable, "-B", str(script),
                    "--kit", str(kit_dir), kit_pin,
                    "--project", str(_PROJECT_DIR),
                    "--out", str(out_path),
                    "--archive", str(arc_path),
                ]
                for folder, pin in pkgs:
                    cmd += ["--app", str(folder), pin]
                return subprocess.run(cmd, capture_output=True, text=True, check=False)

            proc_a = run_cli(packages, out_a, arc_a)
            self.assertEqual(proc_a.returncode, 0, proc_a.stderr)
            proc_b = run_cli(list(reversed(packages)), out_b, arc_b)
            self.assertEqual(proc_b.returncode, 0, proc_b.stderr)

            summary_a = json.loads(proc_a.stdout)
            summary_b = json.loads(proc_b.stdout)
            self.assertEqual(summary_a, summary_b)
            self.assertEqual(summary_a["builds"], 8)
            self.assertEqual(summary_a["deviceExecution"], "not_run")
            self.assertEqual(out_a.read_bytes(), out_b.read_bytes())

            # Archive ZIPs must exclude work/ and src/
            parsed = json.loads(out_a.read_text(encoding="utf-8"))
            self.assertEqual(len(parsed["archives"]), 8)
            sample_zip = arc_a / parsed["archives"]["android/vulkan/shipping/native"]["file"]
            with zipfile.ZipFile(sample_zip) as zf:
                names = zf.namelist()
                self.assertIn("receipt.json", names)
                self.assertIn("app/NovaGame.apk", names)
                self.assertFalse(any(n.startswith(("work/", "src/")) for n in names))

            # CLI must reject existing --out or --out inside input directory
            bad_existing = run_cli(packages, out_a, root / "archives_c")
            self.assertEqual(bad_existing.returncode, 1)
            bad_inside = run_cli(packages, kit_dir / "leak.json", root / "archives_d")
            self.assertEqual(bad_inside.returncode, 1)

    def test_negative_gles3_vulkan_separation_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1) Vulkan APK linking libGLESv3.so (silent fallback) -> rejected
            r1 = root / "case_vk_gles_leak"
            r1.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r1,
                overrides={
                    ("vulkan", "shipping", "native"): {
                        "elf_needed_override": _default_needed("vulkan") + ["libGLESv3.so"],
                    }
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "no silent fallback"):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 2) GLES3 APK linking libvulkan.so -> rejected
            r2 = root / "case_gles_vk_leak"
            r2.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r2,
                overrides={
                    ("gles3", "development", "managed"): {
                        "elf_needed_override": _default_needed("gles3") + ["libvulkan.so"],
                    }
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "must not link Vulkan"):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 3) Forged receipt elf.needed hiding actual ELF DT_NEEDED -> rejected
            r3 = root / "case_forged_receipt_elf"
            r3.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r3,
                overrides={
                    ("vulkan", "development", "native"): {
                        "elf_needed_override": _default_needed("vulkan") + ["libEGL.so"],
                        "receipt_needed_override": _default_needed("vulkan"),
                    }
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "no silent fallback"):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 4) Vulkan package linking GLES3 graphics archive -> rejected
            r4a = root / "case_vk_gles_archive"
            r4a.mkdir()
            kit_dir_a, kit_pin_a = _build_android_kit(r4a)
            kit_a = builder._read(kit_dir_a / "kit.json", kit_pin_a)
            wrong_archives = {
                "graphics/gles3/ship/lib/libnova_graphics.a": kit_a["files"]["sdk/graphics/gles3/ship/lib/libnova_graphics.a"],
                "language/lib/libnova_language.a": kit_a["files"]["sdk/language/lib/libnova_language.a"],
                "ship/lib/libnova_halo.a": kit_a["files"]["sdk/ship/lib/libnova_halo.a"],
                "resources/lib/libnova_world_resources.a": kit_a["files"]["sdk/resources/lib/libnova_world_resources.a"],
                "world/lib/libnova_world.a": kit_a["files"]["sdk/world/lib/libnova_world.a"],
                "resources/lib/libnova_resources.a": kit_a["files"]["sdk/resources/lib/libnova_resources.a"],
                "runtime/lib/libnova_runtime.a": kit_a["files"]["sdk/runtime/lib/libnova_runtime.a"],
            }
            _, _, pkgs = _build_full_matrix(
                r4a,
                kit_dir=kit_dir_a,
                kit_pin=kit_pin_a,
                overrides={
                    ("vulkan", "shipping", "native"): {"archives_override": wrong_archives}
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "wrong Android archive set"):
                cam.audit_android_matrix(kit_dir_a, kit_pin_a, pkgs, _PROJECT_DIR)

            # 5) Kit aliasing Vulkan archive to GLES3 archive -> rejected
            r4 = root / "case_aliased_kit"
            r4.mkdir()
            aliased_kit, aliased_pin = _build_android_kit(r4, alias_vulkan_to_gles3=True)
            with self.assertRaisesRegex(cam.AndroidMatrixError, "aliases GLES3 and Vulkan"):
                cam.kit_input(aliased_kit, aliased_pin)

            # 6) Clean restore passes
            r5 = root / "case_restore"
            r5.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(r5)
            self.assertEqual(
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)["deviceExecution"],
                "not_run",
            )

    def test_negative_native_vs_coreclr_separation_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1) Native APK embedding libcoreclr.so -> rejected
            r1 = root / "case_native_clr"
            r1.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r1,
                overrides={
                    ("gles3", "shipping", "native"): {
                        "extra_apk_entries": {"lib/arm64-v8a/libcoreclr.so": b"clr"},
                    }
                },
            )
            with self.assertRaises(cam.AndroidMatrixError):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 2) Native APK embedding classes.dex -> rejected
            r2 = root / "case_native_dex"
            r2.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r2,
                overrides={
                    ("vulkan", "development", "native"): {
                        "extra_apk_entries": {"classes.dex": b"dex\n035\x00"},
                    }
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "native no-VM"):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 3) Managed APK missing libcoreclr.so -> rejected
            r3 = root / "case_managed_no_clr"
            r3.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r3,
                overrides={
                    ("vulkan", "shipping", "managed"): {"omit_coreclr": True}
                },
            )
            with self.assertRaises(cam.AndroidMatrixError):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 4) Managed APK embedding Mono -> rejected
            r4 = root / "case_managed_mono"
            r4.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r4,
                overrides={
                    ("gles3", "development", "managed"): {
                        "extra_apk_entries": {"lib/arm64-v8a/libmonosgen-2.0.so": b"mono"},
                    }
                },
            )
            with self.assertRaises(cam.AndroidMatrixError):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 5) Clean restore passes
            r5 = root / "case_restore"
            r5.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(r5)
            self.assertEqual(len(cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)["builds"]), 8)

    def test_negative_shipping_isolation_and_v05_and_kit_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1) Shipping APK containing sources.json -> rejected
            r1 = root / "case_ship_sources"
            r1.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r1,
                overrides={
                    ("gles3", "shipping", "managed"): {
                        "extra_apk_entries": {"assets/p/sources.json": b"{}"},
                    }
                },
            )
            with self.assertRaises(cam.AndroidMatrixError):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 2) Shipping host .so leaking local path -> rejected
            r2 = root / "case_ship_path_leak"
            r2.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r2,
                overrides={
                    ("vulkan", "shipping", "native"): {
                        "leak_shipping_path": b"F:/NovaRuns/LBSHIP04-android/sdk-3/src.cpp",
                    }
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "leaked local path"):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 3) Non-arm64 ABI inside APK -> rejected
            r3 = root / "case_x86_abi"
            r3.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r3,
                overrides={
                    ("gles3", "development", "native"): {
                        "extra_apk_entries": {"lib/x86_64/libextra.so": b"x86"},
                    }
                },
            )
            with self.assertRaises(cam.AndroidMatrixError):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 4) Divergent V05 q content on one variant -> rejected
            r4 = root / "case_divergent_v05"
            r4.mkdir()
            alt_p, alt_p_pin, alt_q, alt_q_pin = _build_v05_content_pair(r4, "shipping", q_salt=b"q-diverged")
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r4,
                overrides={
                    ("vulkan", "shipping", "managed"): {
                        "p_dir": alt_p, "p_pin": alt_p_pin, "q_dir": alt_q, "q_pin": alt_q_pin,
                    }
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "cooked V05 p/q assets differ"):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 5) One variant built from a second Android kit -> rejected
            r5 = root / "case_mixed_kit"
            r5.mkdir()
            kit1_dir, kit1_pin, pkgs = _build_full_matrix(r5)
            kit2_dir, kit2_pin = _build_android_kit(r5, tag="kit2", salt=b"kit-2")
            p_dir, p_pin, q_dir, q_pin = _build_v05_content_pair(r5 / "foreign_content", "shipping")
            foreign_pkg, foreign_pin = _build_android_package(
                r5, kit_dir=kit2_dir, kit_pin=kit2_pin, project_dir=_PROJECT_DIR,
                p_dir=p_dir, p_pin=p_pin, q_dir=q_dir, q_pin=q_pin,
                backend="vulkan", profile="shipping", language="managed", tag="foreign",
            )
            mixed = pkgs[:-1] + [(foreign_pkg, foreign_pin)]
            with self.assertRaisesRegex(cam.AndroidMatrixError, "kit identity mismatch"):
                cam.audit_android_matrix(kit1_dir, kit1_pin, mixed, _PROJECT_DIR)

            # 6) Divergent native toolchain on one variant -> rejected
            r5b = root / "case_divergent_tools"
            r5b.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r5b,
                overrides={
                    ("vulkan", "development", "managed"): {"tools_salt": "t2"}
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "different managed toolchain"):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 7) Tampered link map -> rejected
            r6 = root / "case_tampered_map"
            r6.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r6,
                overrides={
                    ("gles3", "development", "native"): {"tamper_link_map": True}
                },
            )
            with self.assertRaisesRegex(cam.AndroidMatrixError, "wrong link map"):
                cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)

            # 7) Clean restore passes (including stripped PT_DYNAMIC-only ELF)
            r7 = root / "case_restore_stripped"
            r7.mkdir()
            kit_dir, kit_pin, pkgs = _build_full_matrix(
                r7,
                overrides={
                    ("vulkan", "shipping", "native"): {"use_section_headers": False}
                },
            )
            res = cam.audit_android_matrix(kit_dir, kit_pin, pkgs, _PROJECT_DIR)
            self.assertEqual(res["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(res["deviceExecution"], "not_run")

    def test_optional_real_lbship04_android_apks_if_present(self):
        required_dirs = (
            "kit-3", "kit-4",
            "apk3-gles3-sn", "apk3-vulkan-sn",
            "apk4-gles3-dm", "apk4-vulkan-sm",
        )
        if not all((_REAL_RUN_ROOT / name).is_dir() for name in required_dirs):
            self.skipTest(f"real LBSHIP04-android artifacts not present under {_REAL_RUN_ROOT}")

        project_dir = _REAL_RUN_ROOT / "apk4-gles3-dm/src/project"
        project_files = builder._files(project_dir)

        kits = {}
        for kname in ("kit-3", "kit-4"):
            kdir = _REAL_RUN_ROOT / kname
            kpin = _sha((kdir / "kit.json").read_bytes())
            # Historical kits were exported on a checkout with LF line endings; skip workspace template diff.
            kits[kname] = (kpin, cam.kit_input(kdir, kpin, check_templates=False))

        real_cases = [
            ("apk3-gles3-sn", "kit-3", "gles3", "shipping", "native"),
            ("apk3-vulkan-sn", "kit-3", "vulkan", "shipping", "native"),
            ("apk4-gles3-dm", "kit-4", "gles3", "development", "managed"),
            ("apk4-vulkan-sm", "kit-4", "vulkan", "shipping", "managed"),
        ]

        rows = []
        for pkg_name, kit_name, exp_backend, exp_profile, exp_lang in real_cases:
            pkg_dir = _REAL_RUN_ROOT / pkg_name
            pin = _sha((pkg_dir / "receipt.json").read_bytes())
            kpin, kit = kits[kit_name]
            row = cam.inspect_android_package(pkg_dir, pin, kpin, kit, project_files)
            self.assertEqual(row["backend"], exp_backend)
            self.assertEqual(row["profile"], exp_profile)
            self.assertEqual(row["language"], exp_lang)
            self.assertEqual(row["apk"]["vmRuntime"], "none" if exp_lang == "native" else "coreclr")
            self.assertEqual(row["apk"]["shippingIsolated"], exp_profile == "shipping")
            if exp_backend == "vulkan":
                self.assertIn("libvulkan.so", row["apk"]["needed"])
                self.assertNotIn("libGLESv3.so", row["apk"]["needed"])
                self.assertNotIn("libEGL.so", row["apk"]["needed"])
            else:
                self.assertIn("libGLESv3.so", row["apk"]["needed"])
                self.assertIn("libEGL.so", row["apk"]["needed"])
                self.assertNotIn("libvulkan.so", row["apk"]["needed"])
            rows.append(row)

        # All 4 real APKs must share the exact same cooked V05 p/q asset blocks
        for row in rows[1:]:
            self.assertEqual(row["assets"], rows[0]["assets"])

        # Fail-closed matrix enforcement: partial 4/8 set (and mixed kit-3/kit-4) must be rejected
        with self.assertRaises(cam.AndroidMatrixError):
            cam.group(rows)


if __name__ == "__main__":
    unittest.main()
