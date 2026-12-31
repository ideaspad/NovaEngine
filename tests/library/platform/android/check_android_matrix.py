"""Offline Android 8-configuration matrix auditor for SPEC-010 (LBSHIP-04).

Validates all 8 standard Android arm64-v8a configurations:
  (gles3, vulkan) x (development, shipping) x (native, managed)
against one pinned Android kit.json and same-source V05 p/q content revisions.
Enforces strict GLES3 vs Vulkan library separation (static SDK archives and
AArch64 ELF DT_NEEDED), native no-VM vs CoreCLR separation, and shipping
isolation, outputting a deterministic canonical JSON report with
`deviceExecution: "not_run"`.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import struct
import sys
import zipfile

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
_BUILDER_ROOT = _ROOT / "tools/project_builder"
for _path in (_BUILDER_ROOT, _HERE):
    _text = str(_path)
    if _text not in sys.path:
        sys.path.insert(0, _text)

from nova_builder import platform as builder
import verify_apk as va

MATRIX_SCHEMA = "nova.platform.android.matrix.v1"
BACKENDS = ("gles3", "vulkan")
PROFILES = ("development", "shipping")
LANGUAGES = ("native", "managed")
REQUIRED_VARIANTS = tuple(
    (backend, profile, language)
    for backend in BACKENDS
    for profile in PROFILES
    for language in LANGUAGES
)
COMMON_NATIVE_TOOL_KEYS = ("cmake", "ninja", "ndkToolchain", "aapt2")
_RESOURCE_ROLES = ("resources", "world_resources")
_HALO_ARCHIVE = "sdk/ship/lib/libnova_halo.a"
_HEX64 = re.compile(r"^[0-9a-f]{64}$")

_GLES_LIBS = ("libGLESv3.so", "libGLESv2.so", "libGLESv1_CM.so", "libEGL.so")
_VULKAN_LIBS = ("libvulkan.so",)
_FORBIDDEN_NATIVE_VM_TOKENS = (
    "coreclr",
    "monosgen",
    "monodroid",
    "libclrjit",
    "libxamarin",
    "libassemblies",
    "libmscordaccore",
    "libmscordbi",
)
_SHIPPING_FORBIDDEN_PATH_BYTES = (
    b"F:/NovaEngine",
    b"F:\\NovaEngine",
    b"F:/NovaRuns",
    b"F:\\NovaRuns",
    b"C:/Users/",
    b"C:\\Users\\",
)


class AndroidMatrixError(ValueError):
    """Raised when the Android matrix or any member build fails offline audit."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AndroidMatrixError(message)


def _unique_json_loads(raw: bytes, label: str) -> dict:
    def unique_pairs(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise AndroidMatrixError(f"duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    obj = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs)
    require(isinstance(obj, dict), f"expected JSON object in {label}")
    return obj


def _shipping_resources(files: dict) -> str:
    """Only kits predating the separate shipping install may reuse both base archives."""
    if not any(path.startswith("sdk/resources/ship/") for path in files):
        return "resources"
    for role in _RESOURCE_ROLES:
        path = f"sdk/resources/ship/lib/libnova_{role}.a"
        require(path in files, f"incomplete Android shipping resources: missing {path}")
    # Only nova_resources compiles out the development source-map reader.
    # The separate world bridge may be byte-identical across both installs.
    require(
        files["sdk/resources/ship/lib/libnova_resources.a"] != files.get("sdk/resources/lib/libnova_resources.a"),
        "Android kit aliases development and stripped shipping resources",
    )
    return "resources/ship"


def kit_input(folder: Path, pin: str, *, check_templates: bool = True) -> dict:
    """Pin and validate a single Android platform kit.json and its SDK/template tree."""
    require(_HEX64.fullmatch(pin) is not None, f"invalid kit pin: {pin!r}")
    kit = builder._read(folder / "kit.json", pin)
    require(
        kit.get("schema") == "nova.platform.kit.v1" and kit.get("target") == "android",
        f"expected Android kit (schema=nova.platform.kit.v1, target=android) at {folder}",
    )
    require(
        _HEX64.fullmatch(str(kit.get("sdkSha256", ""))) is not None
        and _HEX64.fullmatch(str(kit.get("languageBuildId", ""))) is not None,
        f"invalid SDK or languageBuildId digest in {folder / 'kit.json'}",
    )
    files = kit.get("files")
    require(isinstance(files, dict), f"missing files map in {folder / 'kit.json'}")
    builder._match(builder._files(folder, exclude="kit.json"), files, folder)

    language_path = "sdk/language/share/NovaLanguage/manifest.json"
    require(language_path in files, "Android kit missing Language manifest")
    manifest = _unique_json_loads((folder / language_path).read_bytes(), language_path)
    require(
        manifest.get("platform") == "android" and manifest.get("buildId") == kit["languageBuildId"],
        "Android kit Language manifest mismatch",
    )
    require(
        (_HALO_ARCHIVE in files) == builder._has_halo(manifest),
        "Android kit Halo archive disagrees with Language manifest",
    )
    common_archives = (
        "sdk/runtime/lib/libnova_runtime.a",
        "sdk/language/lib/libnova_language.a",
        "sdk/world/lib/libnova_world.a",
        "sdk/resources/lib/libnova_resources.a",
        "sdk/resources/lib/libnova_world_resources.a",
    )
    for rel in common_archives:
        require(rel in files, f"Android kit missing required SDK archive {rel}")
    _shipping_resources(files)

    gfx = {}
    for backend in BACKENDS:
        for tier in ("dev", "ship"):
            rel = f"sdk/graphics/{backend}/{tier}/lib/libnova_graphics.a"
            require(rel in files, f"Android kit missing graphics archive {rel}")
            gfx[(backend, tier)] = files[rel]
    require(
        gfx[("gles3", "dev")] != gfx[("vulkan", "dev")]
        and gfx[("gles3", "ship")] != gfx[("vulkan", "ship")],
        "Android kit aliases GLES3 and Vulkan graphics archives",
    )

    if check_templates:
        for key, origin in builder._templates("android"):
            require(
                files.get(key) == builder._sha(origin),
                f"rebuild android kit after change to {origin}",
            )
    return kit


def assets(folder: Path) -> dict[str, list[str]]:
    """Verify cooked V05 NBL1 asset blocks for one content slot (p or q)."""
    catalog = _unique_json_loads((folder / "catalog.json").read_bytes(), str(folder / "catalog.json"))
    result: dict[str, list[str]] = {}
    for group in ("startup", "onDemand"):
        data = (folder / f"{group}.pack").read_bytes()
        for guid in catalog["graph"][group]:
            item = catalog["assets"][guid]
            start, length = item["offset"], item["size"]
            require(
                item["pack"] == group
                and guid not in result
                and type(start) is int
                and type(length) is int
                and start >= 0
                and length > 0
                and start + length <= len(data),
                f"invalid V05 cooked block for {guid} in {folder}",
            )
            block = data[start:start + length]
            require(
                block.startswith(b"NBL1") and sha256(block).hexdigest() == item["sha256"],
                f"wrong V05 cooked block for {guid} in {folder}",
            )
            result[guid] = [item["key"], item["typeGuid"], item["sha256"]]
    require(bool(result) and result.keys() == catalog["assets"].keys(), f"incomplete V05 asset closure in {folder}")
    return {guid: result[guid] for guid in sorted(result)}


def check_libraries(backend: str, profile: str, language: str, libraries: dict, installed: dict) -> None:
    """Require the exact Android static link roles matching (backend, profile)."""
    require(backend in BACKENDS, f"unsupported backend {backend!r}")
    require(profile in PROFILES, f"unsupported profile {profile!r}")
    require(language in LANGUAGES, f"unsupported language {language!r}")
    require(isinstance(libraries, dict), "receipt archives must be a JSON object")

    tier = "dev" if profile == "development" else "ship"
    shipping_resources = _shipping_resources(installed)
    resources = "resources" if profile == "development" else shipping_resources
    roles = (
        ("runtime", "runtime"),
        ("language", "language"),
        ("world", "world"),
        *((resources, role) for role in _RESOURCE_ROLES),
        (f"graphics/{backend}/{tier}", "graphics"),
    )
    expected = {f"{directory}/lib/libnova_{role}.a" for directory, role in roles}
    # kit_input already bound this archive to the pinned Language profile.
    if _HALO_ARCHIVE in installed:
        expected.add(_HALO_ARCHIVE.removeprefix("sdk/"))
    require(libraries.keys() == expected, f"wrong Android archive set for {backend}/{profile}/{language}: {sorted(libraries.keys())}")
    for name, digest in libraries.items():
        require(
            isinstance(digest, str) and installed.get("sdk/" + name) == digest,
            f"Android library differs from pinned kit SDK: {name}",
        )


def _read_cstr(table: bytes, offset: int) -> str:
    require(0 <= offset < len(table), f"ELF dynstr offset out of bounds: {offset}")
    end = table.find(b"\x00", offset)
    require(end != -1, f"unterminated string in ELF dynstr at {offset}")
    return table[offset:end].decode("utf-8")


def parse_elf64_aarch64_needed(elf_bytes: bytes) -> list[str]:
    """Parse DT_NEEDED shared library names from a 64-bit LE AArch64 ELF binary."""
    require(len(elf_bytes) >= 64, "ELF binary too short")
    require(
        elf_bytes[:4] == b"\x7fELF"
        and elf_bytes[4] == 2
        and elf_bytes[5] == 1
        and struct.unpack_from("<H", elf_bytes, 18)[0] == 183,
        "libnova_android_host.so is not a 64-bit little-endian AArch64 ELF",
    )

    e_phoff, e_shoff = struct.unpack_from("<QQ", elf_bytes, 32)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", elf_bytes, 54)

    # Prefer section headers (SHT_DYNAMIC == 6 -> sh_link points to .dynstr).
    if e_shoff and e_shnum:
        require(e_shentsize >= 64 and e_shoff + e_shnum * e_shentsize <= len(elf_bytes),
                "corrupt ELF64 section header table")
        sections = []
        for idx in range(e_shnum):
            off = e_shoff + idx * e_shentsize
            _, sh_type, _, _, sh_offset, sh_size, sh_link = struct.unpack_from("<IIQQQQI", elf_bytes, off)
            sections.append((sh_type, sh_offset, sh_size, sh_link))
        for sh_type, sh_offset, sh_size, sh_link in sections:
            if sh_type == 6:  # SHT_DYNAMIC
                require(0 <= sh_link < len(sections), "invalid SHT_DYNAMIC sh_link")
                _, str_off, str_size, _ = sections[sh_link]
                require(sh_offset + sh_size <= len(elf_bytes) and str_off + str_size <= len(elf_bytes),
                        "corrupt ELF64 dynamic/dynstr section bounds")
                dynstr = elf_bytes[str_off:str_off + str_size]
                needed = []
                for pos in range(sh_offset, sh_offset + sh_size - 15, 16):
                    d_tag, d_val = struct.unpack_from("<qQ", elf_bytes, pos)
                    if d_tag == 0:
                        break
                    if d_tag == 1:  # DT_NEEDED
                        needed.append(_read_cstr(dynstr, d_val))
                return sorted(set(needed))

    # Fallback for stripped ELFs without section headers: PT_DYNAMIC (2) + PT_LOAD (1).
    if e_phoff and e_phnum:
        require(e_phentsize >= 56 and e_phoff + e_phnum * e_phentsize <= len(elf_bytes),
                "corrupt ELF64 program header table")
        loads = []
        dyn_seg = None
        for idx in range(e_phnum):
            off = e_phoff + idx * e_phentsize
            p_type, _, p_offset, p_vaddr, _, p_filesz, p_memsz = struct.unpack_from("<IIQQQQQ", elf_bytes, off)
            if p_type == 1:  # PT_LOAD
                loads.append((p_vaddr, p_offset, p_filesz, p_memsz))
            elif p_type == 2:  # PT_DYNAMIC
                dyn_seg = (p_offset, p_filesz)
        if dyn_seg is not None:
            d_off, d_size = dyn_seg
            require(d_off + d_size <= len(elf_bytes), "corrupt PT_DYNAMIC bounds")
            needed_offsets = []
            strtab_va = None
            strsz = None
            for pos in range(d_off, d_off + d_size - 15, 16):
                d_tag, d_val = struct.unpack_from("<qQ", elf_bytes, pos)
                if d_tag == 0:
                    break
                if d_tag == 1:  # DT_NEEDED
                    needed_offsets.append(d_val)
                elif d_tag == 5:  # DT_STRTAB
                    strtab_va = d_val
                elif d_tag == 10:  # DT_STRSZ
                    strsz = d_val
            require(strtab_va is not None and strsz is not None, "PT_DYNAMIC missing DT_STRTAB/DT_STRSZ")
            str_file_off = None
            for p_vaddr, p_offset, p_filesz, _ in loads:
                if p_vaddr <= strtab_va < p_vaddr + p_filesz:
                    str_file_off = p_offset + (strtab_va - p_vaddr)
                    break
            require(str_file_off is not None and str_file_off + strsz <= len(elf_bytes),
                    "unable to map DT_STRTAB into ELF file")
            dynstr = elf_bytes[str_file_off:str_file_off + strsz]
            return sorted({_read_cstr(dynstr, off) for off in needed_offsets})

    raise AndroidMatrixError("AArch64 ELF missing dynamic section (SHT_DYNAMIC / PT_DYNAMIC)")


def check_backend_separation(backend: str, needed: list[str]) -> None:
    """Enforce strict GLES3 vs Vulkan DT_NEEDED library separation (zero silent fallback)."""
    require(backend in BACKENDS, f"unsupported backend {backend!r}")
    libs = set(needed)
    require("libandroid.so" in libs and "liblog.so" in libs,
            f"Android host library missing core NDK libs (libandroid.so/liblog.so): {sorted(libs)}")
    if backend == "vulkan":
        require("libvulkan.so" in libs, f"Vulkan build missing libvulkan.so: {sorted(libs)}")
        forbidden = sorted(libs.intersection(_GLES_LIBS))
        require(not forbidden, f"Vulkan build must not link GLES/EGL (no silent fallback): {forbidden}")
    else:
        require("libGLESv3.so" in libs and "libEGL.so" in libs,
                f"GLES3 build missing libGLESv3.so/libEGL.so: {sorted(libs)}")
        forbidden = sorted(libs.intersection(_VULKAN_LIBS))
        require(not forbidden, f"GLES3 build must not link Vulkan: {forbidden}")


def inspect_apk_payload(apk_path: Path, receipt: dict, *, ndk: Path | None = None,
                        android_sdk: Path | None = None, java_home: Path | None = None) -> dict:
    """Audit APK ZIP entries, AArch64 ELF DT_NEEDED, native/CoreCLR isolation, and shipping isolation."""
    try:
        base_info = va.inspect_apk_contents(apk_path, receipt)
    except va.AndroidVerifyError as exc:
        raise AndroidMatrixError(str(exc)) from exc

    backend = receipt["backend"]
    profile = receipt["profile"]
    language = receipt["language"]

    with zipfile.ZipFile(apk_path, "r") as zf:
        names = set(zf.namelist())
        host_bytes = zf.read("lib/arm64-v8a/libnova_android_host.so")

    actual_needed = parse_elf64_aarch64_needed(host_bytes)
    check_backend_separation(backend, actual_needed)

    elf_meta = receipt.get("elf")
    require(isinstance(elf_meta, dict), "Android receipt missing elf metadata")
    require(
        elf_meta.get("soSha256") == base_info["hostSoSha256"],
        f"receipt elf.soSha256 mismatch for {apk_path}",
    )
    receipt_needed = elf_meta.get("needed")
    require(
        isinstance(receipt_needed, list) and sorted(set(receipt_needed)) == actual_needed,
        f"receipt elf.needed {receipt_needed} does not match actual ELF DT_NEEDED {actual_needed}",
    )

    if language == "native":
        vm_leaks = sorted(
            n for n in names
            if n.endswith((".dll", ".dex"))
            or any(token in n.lower() for token in _FORBIDDEN_NATIVE_VM_TOKENS)
        )
        require(not vm_leaks, f"native no-VM APK must not contain VM/managed artifacts: {vm_leaks[:5]}")
        native_libs = sorted(n for n in names if n.startswith("lib/"))
        require(
            native_libs == ["lib/arm64-v8a/libnova_android_host.so"],
            f"native no-VM APK has unexpected shared libraries: {native_libs}",
        )
        vm_runtime = "none"
    else:
        require("lib/arm64-v8a/libcoreclr.so" in names, "managed Android APK missing libcoreclr.so")
        mono_leaks = sorted(n for n in names if "monosgen" in n.lower())
        require(not mono_leaks, f"managed Android APK must use CoreCLR, not Mono: {mono_leaks[:5]}")
        vm_runtime = "coreclr"

    shipping_isolated = False
    if profile == "shipping":
        require(receipt["inputs"]["abi"] == 3, "shipping Android build must use ABI 3")
        app_sources = sorted(k for k in receipt["files"] if k.endswith("sources.json"))
        require(not app_sources, f"shipping package must not ship sources.json: {app_sources}")
        apk_sources = sorted(n for n in names if n.endswith("sources.json"))
        require(not apk_sources, f"shipping APK must not contain sources.json: {apk_sources}")
        for marker in _SHIPPING_FORBIDDEN_PATH_BYTES:
            require(marker not in host_bytes, f"shipping host library leaked local path marker {marker!r}")
        shipping_isolated = True
    else:
        require(receipt["inputs"]["abi"] == 1, "development Android build must use ABI 1")

    tc_info = None
    if ndk is not None or android_sdk is not None:
        require(ndk is not None and android_sdk is not None, "provide both --ndk and --android-sdk")
        try:
            tc_info = va.inspect_apk_with_toolchain(
                apk_path, receipt, ndk.resolve(), android_sdk.resolve(),
                java_home.resolve() if java_home else None,
            )
        except va.AndroidVerifyError as exc:
            raise AndroidMatrixError(str(exc)) from exc
        require(tc_info["needed"] == actual_needed, "toolchain llvm-readelf DT_NEEDED diverged from ELF parser")

    return {
        "apkSha256": base_info["apkSha256"],
        "apkBytes": base_info["apkBytes"],
        "hostSoSha256": base_info["hostSoSha256"],
        "entryCount": base_info["entryCount"],
        "needed": actual_needed,
        "vmRuntime": vm_runtime,
        "shippingIsolated": shipping_isolated,
        "toolchain": tc_info,
    }


def inspect_android_package(folder: Path, pin: str, kit_pin: str, kit: dict, project: dict, *,
                            ndk: Path | None = None, android_sdk: Path | None = None,
                            java_home: Path | None = None) -> dict:
    """Audit one Android application build against the pinned kit, project, and V05 content."""
    require(_HEX64.fullmatch(pin) is not None, f"invalid receipt pin: {pin!r}")
    try:
        builder.verify(package=folder, pin=pin)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        raise AndroidMatrixError(f"package verification failed at {folder}: {exc}") from exc

    receipt = builder._read(folder / "receipt.json", pin)
    require(receipt.get("target") == "android", f"expected android package at {folder}, got {receipt.get('target')!r}")
    backend = receipt["backend"]
    profile = receipt["profile"]
    language = receipt["language"]
    require(backend in BACKENDS and profile in PROFILES and language in LANGUAGES,
            f"invalid Android variant {backend}/{profile}/{language} at {folder}")

    inputs = receipt["inputs"]
    require(
        inputs["kit"] == kit_pin
        and inputs["sdkSha256"] == kit["sdkSha256"]
        and inputs["languageBuildId"] == kit["languageBuildId"],
        f"kit identity mismatch at {folder}",
    )
    require(
        isinstance(inputs.get("tools"), dict) and inputs["tools"].get("backend") == backend,
        f"tools.backend mismatch at {folder}",
    )

    expected_sources = {k[4:]: v for k, v in kit["files"].items() if k.startswith("src/")}
    header = builder._header(receipt["content"], inputs["abi"])
    expected_sources["generated/packages.hpp"] = sha256(header.encode("ascii")).hexdigest()
    expected_sources.update({"project/" + key: value for key, value in project.items()})
    require(
        inputs["sources"] == expected_sources and inputs["project"] == project,
        f"wrong project or kit sources at {folder}",
    )
    builder._match(builder._files(folder / "src"), expected_sources, folder / "src")

    work = (folder / "work").resolve(strict=True)
    link_map = (work / receipt["map"]).resolve(strict=True)
    require(
        link_map.is_relative_to(work) and builder._sha(link_map) == receipt["mapSha256"],
        f"wrong link map at {folder}",
    )

    check_libraries(backend, profile, language, receipt["archives"], kit["files"])
    apk_info = inspect_apk_payload(
        folder / "app" / "NovaGame.apk", receipt,
        ndk=ndk, android_sdk=android_sdk, java_home=java_home,
    )

    blocks = {slot: assets(folder / "app" / slot) for slot in ("p", "q")}
    require(
        blocks["p"].keys() == blocks["q"].keys() and blocks["p"] != blocks["q"],
        f"no V05 p/q replacement at {folder}",
    )

    return {
        "target": "android",
        "backend": backend,
        "profile": profile,
        "language": language,
        "receipt": pin,
        "buildId": receipt["buildId"],
        "kit": kit_pin,
        "tools": inputs["tools"],
        "content": receipt["content"],
        "assets": blocks,
        "files": receipt["files"],
        "archives": receipt["archives"],
        "apk": apk_info,
    }


def group(rows: list[dict]) -> dict[str, dict]:
    """Validate completeness and cross-variant invariants across all 8 Android builds."""
    require(bool(rows), "empty Android matrix")
    required = set(REQUIRED_VARIANTS)
    indexed: dict[tuple[str, str, str], dict] = {}
    contents_by_profile: dict[str, dict] = {}
    tools_by_language: dict[str, dict] = {}
    shared_native_tools: dict[str, str] | None = None
    first_kit = rows[0]["kit"]
    first_assets = rows[0]["assets"]

    for row in rows:
        require(row.get("target") == "android", f"non-android target in Android matrix: {row.get('target')!r}")
        backend, profile, language = row["backend"], row["profile"], row["language"]
        key = (backend, profile, language)
        require(key in required and key not in indexed, f"duplicate or unexpected Android variant {key}")
        require(row["kit"] == first_kit, f"mixed Android kit pin for {key}")
        require(row["assets"] == first_assets, f"cooked V05 p/q assets differ for {key}")
        require(
            row["content"] == contents_by_profile.setdefault(profile, row["content"]),
            f"different {profile} content metadata for {key}",
        )

        tools = row["tools"]
        require(tools.get("backend") == backend, f"tools.backend mismatch for {key}")
        normalized_tools = {k: v for k, v in tools.items() if k != "backend"}
        require(
            normalized_tools == tools_by_language.setdefault(language, normalized_tools),
            f"different {language} toolchain for {key}",
        )
        native_subset = {k: normalized_tools.get(k) for k in COMMON_NATIVE_TOOL_KEYS}
        require(all(v is not None for v in native_subset.values()), f"missing native tool fingerprint for {key}")
        if shared_native_tools is None:
            shared_native_tools = native_subset
        else:
            require(native_subset == shared_native_tools, f"divergent native Android toolchain for {key}")

        apk = row["apk"]
        check_backend_separation(backend, apk["needed"])
        expected_vm = "none" if language == "native" else "coreclr"
        require(apk.get("vmRuntime") == expected_vm, f"wrong vmRuntime for {key}: {apk.get('vmRuntime')!r}")
        require(
            apk.get("shippingIsolated") is (profile == "shipping"),
            f"wrong shippingIsolated flag for {key}",
        )
        indexed[key] = row

    missing = sorted(required - indexed.keys())
    require(not missing, f"missing Android matrix builds {missing}")
    require(
        contents_by_profile["development"] != contents_by_profile["shipping"],
        "development and shipping variants must not share identical content metadata",
    )

    for field in ("receipt", "buildId"):
        require(len({r[field] for r in rows}) == len(rows), f"reused {field} across Android matrix")
    for apk_field in ("apkSha256", "hostSoSha256"):
        require(len({r["apk"][apk_field] for r in rows}) == len(rows), f"reused apk.{apk_field} across Android matrix")

    return {"/".join(("android", *key)): indexed[key] for key in sorted(indexed)}


def audit_android_matrix(kit_folder: Path, kit_pin: str, packages: list[tuple[Path, str]],
                         project: Path, *, check_templates: bool = True,
                         ndk: Path | None = None, android_sdk: Path | None = None,
                         java_home: Path | None = None) -> dict:
    """Run the complete offline audit over 1 pinned Android kit and 8 Android APK packages."""
    kit = kit_input(Path(kit_folder), kit_pin, check_templates=check_templates)
    sources = builder._files(Path(project))
    rows = [
        inspect_android_package(
            Path(folder), pin, kit_pin, kit, sources,
            ndk=ndk, android_sdk=android_sdk, java_home=java_home,
        )
        for folder, pin in packages
    ]
    builds = group(rows)
    return {
        "schema": MATRIX_SCHEMA,
        "status": "PASSED_OFFLINE_ONLY",
        "deviceExecution": "not_run",
        "target": "android",
        "kit": {
            "pin": kit_pin,
            "sdkSha256": kit["sdkSha256"],
            "languageBuildId": kit["languageBuildId"],
        },
        "project": sources,
        "matrix": {
            "expected": len(REQUIRED_VARIANTS),
            "verified": len(builds),
            "backends": list(BACKENDS),
            "profiles": list(PROFILES),
            "languages": list(LANGUAGES),
        },
        "builds": builds,
    }


def archive(report: dict, packages: list[tuple[Path, str]], output: Path) -> dict:
    """Write deterministic verified deployment ZIPs (app/ + receipt.json only)."""
    sources = {pin: Path(folder) for folder, pin in packages}
    pending = output.with_name(output.name + ".pending")
    require(not output.exists() and not pending.exists(), f"archive destination already exists: {output}")
    pending.mkdir()
    index = {}
    try:
        for key, row in report["builds"].items():
            source = sources[row["receipt"]]
            name = key.replace("/", "-") + ".zip"
            file = pending / name
            entries = {"receipt.json": row["receipt"]}
            entries.update({"app/" + path: digest for path, digest in row["files"].items()})
            builder._match(builder._files(source / "app"), row["files"], source / "app")
            with zipfile.ZipFile(file, "x") as package:
                for path in sorted(entries):
                    info = zipfile.ZipInfo(path)
                    info.create_system = 3
                    info.external_attr = 0o100644 << 16
                    package.writestr(info, (source / path).read_bytes(), compress_type=zipfile.ZIP_DEFLATED)
            with zipfile.ZipFile(file) as package:
                require(package.namelist() == sorted(entries), f"unexpected archive content in {file}")
                for path, expected in entries.items():
                    require(sha256(package.read(path)).hexdigest() == expected, f"changed archive entry {path}")
            index[key] = {"file": name, "sha256": builder._sha(file), "size": file.stat().st_size}
        pending.rename(output)
    except Exception:
        for child in pending.glob("*"):
            child.unlink(missing_ok=True)
        if pending.exists():
            pending.rmdir()
        raise
    return index


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--kit", nargs=2, required=True, metavar=("FOLDER", "KIT_PIN"))
    parser.add_argument("--app", action="append", nargs=2, required=True, metavar=("PACKAGE", "RECEIPT_PIN"))
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--archive", type=Path, help="write verified deployment ZIPs to a new directory")
    parser.add_argument("--ndk", type=Path, help="optional Android NDK for toolchain llvm-readelf/llvm-nm verification")
    parser.add_argument("--android-sdk", type=Path, help="optional Android SDK for apksigner/aapt2 verification")
    parser.add_argument("--java", type=Path, help="optional JAVA_HOME for apksigner")
    parser.add_argument("--skip-template-check", action="store_true",
                        help="skip checking kit templates against current workspace files")
    args = parser.parse_args(argv)

    try:
        roots = [args.project, Path(args.kit[0]), *(Path(folder) for folder, _ in args.app)]
        for path in (args.out, args.archive):
            if path is not None:
                require(
                    not path.exists() and path.parent.is_dir(),
                    f"expected a new output in an existing directory: {path}",
                )
                require(
                    all(not path.resolve().is_relative_to(root.resolve()) for root in roots),
                    f"output inside inputs: {path}",
                )
        if args.archive is not None:
            require(args.archive.resolve() != args.out.resolve(), "overlapping output names")

        report = audit_android_matrix(
            Path(args.kit[0]),
            args.kit[1],
            [(Path(folder), pin) for folder, pin in args.app],
            args.project,
            check_templates=not args.skip_template_check,
            ndk=args.ndk,
            android_sdk=args.android_sdk,
            java_home=args.java,
        )
        if args.archive is not None:
            report["archives"] = archive(report, [(Path(f), p) for f, p in args.app], args.archive)

        encoded = builder._canonical(report) + b"\n"
        with args.out.open("xb") as stream:
            stream.write(encoded)
    except (AndroidMatrixError, va.AndroidVerifyError, OSError, ValueError, KeyError, TypeError) as exc:
        print(f"Android matrix audit failed: {exc}", file=sys.stderr)
        return 1

    print(json.dumps({
        "sha256": builder._sha(args.out),
        "builds": len(report["builds"]),
        "status": report["status"],
        "deviceExecution": report["deviceExecution"],
    }, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
