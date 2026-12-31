"""Pure-Python 8-cell Android arm64 matrix build, verify, footprint & diff orchestrator (SPEC-010 LBSHIP-04).

Orchestrates the full Android arm64-v8a build and offline verification matrix:
  {gles3, vulkan} x {development, shipping} x {native, managed}

Drives:
  1. tests/library/platform/android/build_sdk.py               (when building a fresh SDK)
  2. tools/project_builder/nova_platform.py export             (when exporting a fresh kit)
  3. <kit>/nova_platform.py build                              (once per selected cell)
  4. tests/library/platform/android/verify_apk.py              (once per selected cell)
  5. tests/library/platform/android/check_managed_footprint.py (once per selected cell)
  6. tests/library/audit/check_shipping_isolation.py           (once per shipping cell)
  7. tests/library/platform/android/check_assembly_store.py    (once per managed shipping cell)
  8. tests/library/platform/android/check_android_matrix.py    (when all 8 cells are selected)

Isolation findings fail the build after collecting the remaining offline reports.
The final build/signature matrix is independent of the shipping checks.
With --runtime-sources, verify the upstream inputs per managed shipping APK
and bind both shipping checks to that APK's own isolation manifest.

Also supports deterministic read-only `--compare-dir BASELINE CANDIDATE` diff
reporting across two Android matrix runs (e.g. `sdk-3` vs `sdk-4`), comparing
APK sizes, CoreCLR diagnostic footprint, footprint findings, and raw APK
isolation findings. The diff is diagnostic only and does not run the
assembly-store gate. Never executes APKs on device (`deviceExecution: "not_run"`).
"""
from __future__ import annotations

import argparse
from collections import Counter
from dataclasses import dataclass
from fnmatch import fnmatch
import hashlib
import json
from pathlib import Path
import re
import stat
import subprocess
import sys
from typing import Callable, Iterable

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
_BUILDER_ROOT = _ROOT / "tools/project_builder"
_AUDIT_ROOT = _ROOT / "tests/library/audit"
for _path in (_BUILDER_ROOT, _HERE, _AUDIT_ROOT):
    _text = str(_path)
    if _text not in sys.path:
        sys.path.insert(0, _text)

from nova_builder import platform as builder
import check_android_matrix as cam
import check_assembly_store as cas
import check_managed_footprint as cmf
import check_shipping_isolation as csi
from runtime_provenance import verify as provenance

SCHEMA = "nova.platform.android.matrix_build.v1"
DIFF_SCHEMA = "nova.platform.android.matrix_diff.v1"
BACKENDS = cam.BACKENDS
PROFILES = cam.PROFILES
LANGUAGES = cam.LANGUAGES
ALL_CELLS: tuple[tuple[str, str, str], ...] = cam.REQUIRED_VARIANTS

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_DRIVE_REL = re.compile(r"^[A-Za-z]:(?![\\/])")

_BUILD_SDK_SCRIPT = _HERE / "build_sdk.py"
_NOVA_PLATFORM_SCRIPT = _ROOT / "tools/project_builder/nova_platform.py"
_VERIFY_APK_SCRIPT = _HERE / "verify_apk.py"
_CHECK_FOOTPRINT_SCRIPT = _HERE / "check_managed_footprint.py"
_CHECK_MATRIX_SCRIPT = _HERE / "check_android_matrix.py"
_CHECK_ISOLATION_SCRIPT = _ROOT / "tests/library/audit/check_shipping_isolation.py"
_CHECK_STORE_SCRIPT = _HERE / "check_assembly_store.py"


class MatrixBuildError(ValueError):
    """Raised when Android matrix build planning, pin checks, comparison, or execution fails."""


class ShippingFindingsError(MatrixBuildError):
    """A completed offline run produced valid reports with blocking findings."""

    def __init__(self, summary: dict):
        self.summary = summary
        super().__init__(f"shipping checks failed, see {summary['summaryPath']}")


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise MatrixBuildError(message)


def _sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha_file(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _require_hex64(value: str | None, label: str) -> str:
    _require(isinstance(value, str) and _HEX64.fullmatch(value) is not None,
             f"invalid SHA-256 pin for {label}: {value!r}")
    return value


def _reject_drive_relative(path: Path, label: str) -> None:
    raw = str(path)
    _require(_DRIVE_REL.match(raw) is None, f"drive-relative path rejected for {label}: {raw!r}")


def _reject_symlink(path: Path, label: str) -> None:
    _reject_drive_relative(path, label)
    try:
        info = path.lstat()
    except OSError as exc:
        raise MatrixBuildError(f"cannot stat {label} at {path}: {exc}") from exc
    _require(
        not stat.S_ISLNK(info.st_mode)
        and not bool(getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT),
        f"symlink or reparse point rejected for {label}: {path}",
    )


def _load_json_strict(path: Path, label: str, *, expected_pin: str | None = None) -> tuple[dict, str]:
    _reject_symlink(path, label)
    _require(path.is_file(), f"missing {label}: {path}")
    raw = path.read_bytes()
    actual = _sha_bytes(raw)
    if expected_pin is not None:
        _require_hex64(expected_pin, label)
        _require(actual == expected_pin, f"{label} SHA-256 mismatch at {path}: expected {expected_pin}, got {actual}")

    return _json_object(raw, str(path)), actual


def _json_object(raw: str | bytes, label: str) -> dict:
    def unique_pairs(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise MatrixBuildError(f"duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    def reject_constant(value):
        raise MatrixBuildError(f"invalid JSON number {value!r} in {label}")

    try:
        if isinstance(raw, bytes):
            raw = raw.decode("utf-8")
        doc = json.loads(raw, object_pairs_hook=unique_pairs, parse_constant=reject_constant)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise MatrixBuildError(f"invalid JSON in {label}: {exc}") from exc
    _require(isinstance(doc, dict), f"expected JSON object in {label}")
    return doc


def _find_tool(root: Path, *candidates: str, label: str) -> Path:
    for rel in candidates:
        candidate = root / rel
        if candidate.is_file():
            _reject_symlink(candidate, label)
            return candidate
    raise MatrixBuildError(f"missing {label} under {root}: tried {', '.join(candidates)}")


def _latest_subdir(parent: Path, label: str) -> Path:
    _reject_symlink(parent, label)
    _require(parent.is_dir(), f"missing {label} directory: {parent}")
    dirs = sorted(p for p in parent.iterdir() if p.is_dir())
    _require(bool(dirs), f"no version directories under {parent} for {label}")
    _reject_symlink(dirs[-1], label)
    return dirs[-1]


def cell_key(cell: tuple[str, str, str]) -> str:
    return "/".join(cell)


def cell_slug(cell: tuple[str, str, str]) -> str:
    return f"apk-{cell[0]}-{cell[1]}-{cell[2]}"


def parse_cells(spec: str | Iterable[str] | None) -> tuple[tuple[str, str, str], ...]:
    """Parse --cells specification into canonical sorted (backend, profile, language) tuples."""
    if spec is None:
        return ALL_CELLS
    if isinstance(spec, str):
        tokens = [tok.strip() for tok in spec.split(",") if tok.strip()]
    else:
        tokens = []
        for item in spec:
            tokens.extend(tok.strip() for tok in str(item).split(",") if tok.strip())
    _require(bool(tokens), "empty --cells specification")
    if tokens == ["all"]:
        return ALL_CELLS

    selected: list[tuple[str, str, str]] = []
    seen: set[tuple[str, str, str]] = set()
    for token in tokens:
        _require(token != "all", "cannot combine 'all' with individual cell names in --cells")
        parts = token.split("/")
        if len(parts) == 4 and parts[0] == "android":
            parts = parts[1:]
        _require(len(parts) == 3, f"invalid cell specifier {token!r}; expected <backend>/<profile>/<language>")
        backend, profile, language = parts
        _require(backend in BACKENDS, f"invalid backend {backend!r} in cell {token!r}")
        _require(profile in PROFILES, f"invalid profile {profile!r} in cell {token!r}")
        _require(language in LANGUAGES, f"invalid language {language!r} in cell {token!r}")
        cell = (backend, profile, language)
        _require(cell not in seen, f"duplicate cell {token!r} in --cells")
        seen.add(cell)
        selected.append(cell)
    return tuple(sorted(selected))


@dataclass(frozen=True)
class ToolchainPaths:
    ndk: Path
    android_sdk: Path
    java: Path
    dotnet: Path | None
    nuget_cache: Path | None
    vma: Path | None
    ndk_toolchain_cmake: Path
    aapt2: Path
    apksigner: Path
    zipalign: Path
    readelf: Path
    nm: Path
    platform_jar: Path
    keytool: Path
    pins: dict[str, str]


def resolve_toolchain(
    *,
    toolchain_root: Path | None = None,
    ndk: Path | None = None,
    android_sdk: Path | None = None,
    java: Path | None = None,
    dotnet: Path | None = None,
    nuget_cache: Path | None = None,
    vma: Path | None = None,
    need_managed: bool = True,
    need_vma: bool = True,
) -> ToolchainPaths:
    """Resolve and strictly validate Android NDK, SDK, JDK, .NET 10, and optional VMA paths."""
    if toolchain_root is not None:
        _reject_symlink(toolchain_root, "toolchain_root")
        _require(toolchain_root.is_dir(), f"missing --toolchain-root directory: {toolchain_root}")
        tc = toolchain_root.resolve()
        if android_sdk is None:
            android_sdk = tc / "android-sdk"
        if ndk is None and (android_sdk / "ndk").is_dir():
            ndk = _latest_subdir(android_sdk / "ndk", "NDK")
        if java is None and (tc / "jdk").is_dir():
            java = _latest_subdir(tc / "jdk", "JDK")
        if dotnet is None:
            cand = tc / "dotnet" / ("dotnet.exe" if sys.platform == "win32" else "dotnet")
            if cand.is_file():
                dotnet = cand
        if nuget_cache is None and (tc / "nugetcache").is_dir():
            nuget_cache = tc / "nugetcache"

    _require(ndk is not None, "missing --ndk (or --toolchain-root with android-sdk/ndk)")
    _require(android_sdk is not None, "missing --android-sdk (or --toolchain-root with android-sdk)")
    _require(java is not None, "missing --java (or --toolchain-root with jdk)")

    _reject_symlink(ndk, "ndk")
    _reject_symlink(android_sdk, "android_sdk")
    _reject_symlink(java, "java")
    ndk_res = ndk.resolve()
    sdk_res = android_sdk.resolve()
    java_res = java.resolve()
    _require(ndk_res.is_dir(), f"NDK directory not found: {ndk_res}")
    _require(sdk_res.is_dir(), f"Android SDK directory not found: {sdk_res}")
    _require(java_res.is_dir(), f"JAVA_HOME directory not found: {java_res}")

    ndk_cmake = _find_tool(ndk_res, "build/cmake/android.toolchain.cmake", label="android.toolchain.cmake")
    host_tag = "windows-x86_64" if sys.platform == "win32" else "linux-x86_64"
    ndk_bin = ndk_res / "toolchains/llvm/prebuilt" / host_tag / "bin"
    readelf = _find_tool(ndk_bin, "llvm-readelf.exe", "llvm-readelf", label="llvm-readelf")
    nm = _find_tool(ndk_bin, "llvm-nm.exe", "llvm-nm", label="llvm-nm")

    bt_dir = _latest_subdir(sdk_res / "build-tools", "Android build-tools")
    aapt2 = _find_tool(bt_dir, "aapt2.exe", "aapt2", label="aapt2")
    apksigner = _find_tool(bt_dir, "apksigner.bat", "apksigner", label="apksigner")
    zipalign = _find_tool(bt_dir, "zipalign.exe", "zipalign", label="zipalign")

    plat_root = sdk_res / "platforms"
    _reject_symlink(plat_root, "Android platforms")
    _require(plat_root.is_dir(), f"missing Android platforms directory: {plat_root}")
    jars = sorted(plat_root.glob("android-*/android.jar"))
    _require(bool(jars), f"missing android.jar under {plat_root}")
    platform_jar = jars[-1]
    _reject_symlink(platform_jar, "android.jar")

    keytool = _find_tool(java_res / "bin", "keytool.exe", "keytool", label="keytool")

    dotnet_res: Path | None = None
    if dotnet is not None:
        _reject_symlink(dotnet, "dotnet")
        _require(dotnet.is_file(), f"missing dotnet executable: {dotnet}")
        dotnet_res = dotnet.resolve()
    elif need_managed:
        raise MatrixBuildError("missing --dotnet (required because managed cells are selected)")

    nuget_res: Path | None = None
    if nuget_cache is not None:
        _reject_symlink(nuget_cache, "nuget_cache")
        _require(nuget_cache.is_dir(), f"missing --nuget-cache directory: {nuget_cache}")
        nuget_res = nuget_cache.resolve()

    vma_res: Path | None = None
    if vma is not None:
        _reject_symlink(vma, "vma")
        _require(vma.is_dir() and (vma / "vk_mem_alloc.h").is_file(),
                 f"missing vk_mem_alloc.h in --vma directory: {vma}")
        vma_res = vma.resolve()
    elif need_vma:
        raise MatrixBuildError("missing --vma (required when building a fresh Android SDK via build_sdk.py)")

    pins = {
        "ndkToolchain": _sha_file(ndk_cmake),
        "aapt2": _sha_file(aapt2),
    }
    if dotnet_res is not None:
        pins["dotnet"] = _sha_file(dotnet_res)
    if vma_res is not None:
        pins["vk_mem_alloc.h"] = _sha_file(vma_res / "vk_mem_alloc.h")

    return ToolchainPaths(
        ndk=ndk_res,
        android_sdk=sdk_res,
        java=java_res,
        dotnet=dotnet_res,
        nuget_cache=nuget_res,
        vma=vma_res,
        ndk_toolchain_cmake=ndk_cmake,
        aapt2=aapt2,
        apksigner=apksigner,
        zipalign=zipalign,
        readelf=readelf,
        nm=nm,
        platform_jar=platform_jar,
        keytool=keytool,
        pins=pins,
    )


def _resolve_slot_from_content_root(root: Path | None, slot_name: str, explicit_dir: Path | None,
                                    explicit_pin: str | None) -> tuple[Path, str]:
    if explicit_dir is not None:
        _reject_symlink(explicit_dir, slot_name)
        _require(explicit_dir.is_dir(), f"missing content directory for {slot_name}: {explicit_dir}")
        pin = _require_hex64(explicit_pin, f"{slot_name} pin")
        return explicit_dir.resolve(), pin

    _require(root is not None, f"missing {slot_name} directory/pin (or pass --content-root)")
    slot_root = root / slot_name
    cur_doc, _ = _load_json_strict(slot_root / "current.json", f"{slot_name}/current.json")
    rel_dir = cur_doc.get("directory")
    _require(isinstance(rel_dir, str) and rel_dir and "/" not in rel_dir and "\\" not in rel_dir and rel_dir != "..",
             f"invalid directory in {slot_root / 'current.json'}: {rel_dir!r}")
    delivery = cur_doc.get("delivery")
    _require(isinstance(delivery, dict) and delivery.get("file") == "delivery.json",
             f"invalid delivery descriptor in {slot_root / 'current.json'}")
    cur_pin = _require_hex64(delivery.get("sha256"), f"{slot_name}/current.json delivery.sha256")
    if explicit_pin is not None:
        _require_hex64(explicit_pin, f"{slot_name} pin")
        _require(explicit_pin == cur_pin,
                 f"{slot_name} pin mismatch against current.json: expected {explicit_pin}, got {cur_pin}")
    resolved = slot_root / rel_dir
    _reject_symlink(resolved, slot_name)
    _require(resolved.is_dir(), f"missing content directory referenced by current.json: {resolved}")
    return resolved.resolve(), cur_pin


def resolve_content(
    *,
    needed_profiles: set[str],
    content_root: Path | None = None,
    dev_base: Path | None = None,
    dev_base_pin: str | None = None,
    dev_alt: Path | None = None,
    dev_alt_pin: str | None = None,
    ship_base: Path | None = None,
    ship_base_pin: str | None = None,
    ship_alt: Path | None = None,
    ship_alt_pin: str | None = None,
) -> dict[str, dict]:
    """Strictly pin and validate Android V05 p/q content pairs for all needed profiles."""
    if content_root is not None:
        _reject_symlink(content_root, "content_root")
        _require(content_root.is_dir(), f"missing --content-root directory: {content_root}")
        content_root = content_root.resolve()

    resolved: dict[str, dict] = {}
    asset_blocks: dict[str, dict] = {}

    profile_specs = {
        "development": (("dev-p", dev_base, dev_base_pin), ("dev-q", dev_alt, dev_alt_pin)),
        "shipping": (("ship-p", ship_base, ship_base_pin), ("ship-q", ship_alt, ship_alt_pin)),
    }
    for profile in sorted(needed_profiles):
        (p_label, p_dir_arg, p_pin_arg), (q_label, q_dir_arg, q_pin_arg) = profile_specs[profile]
        p_dir, p_pin = _resolve_slot_from_content_root(content_root, p_label, p_dir_arg, p_pin_arg)
        q_dir, q_pin = _resolve_slot_from_content_root(content_root, q_label, q_dir_arg, q_pin_arg)
        try:
            pair_meta = builder._pair(p_dir, p_pin, q_dir, q_pin, "android", profile)
        except (OSError, ValueError, KeyError, TypeError) as exc:
            raise MatrixBuildError(f"invalid Android {profile} V05 content pair: {exc}") from exc

        blocks = {"p": cam.assets(p_dir), "q": cam.assets(q_dir)}
        _require(
            blocks["p"].keys() == blocks["q"].keys() and blocks["p"] != blocks["q"],
            f"no V05 p/q replacement in {profile} content pair",
        )
        asset_blocks[profile] = blocks
        resolved[profile] = {
            "p": {"dir": p_dir, "pin": p_pin, "meta": pair_meta["p"]},
            "q": {"dir": q_dir, "pin": q_pin, "meta": pair_meta["q"]},
        }

    if len(asset_blocks) == 2:
        _require(
            asset_blocks["development"] == asset_blocks["shipping"],
            "development and shipping Android content pairs do not share identical V05 NBL1 asset blocks",
        )
    return resolved


@dataclass(frozen=True)
class MatrixBuildConfig:
    out: Path
    project: Path
    cells: tuple[tuple[str, str, str], ...]
    toolchain: ToolchainPaths
    content: dict[str, dict]
    sdk_mode: str  # "build_sdk" | "reuse_sdk" | "reuse_kit"
    sdk_dir: Path | None = None
    sdk_pin: str | None = None
    kit_dir: Path | None = None
    kit_pin: str | None = None
    jobs: int = 4
    archive: bool = False
    skip_template_check: bool = False
    skip_toolchain_verify: bool = False
    require_dev_diagnostics: bool = False
    python_exe: str = sys.executable
    runtime_sources: tuple[Path, str] | None = None


def _validate_output_path(out: Path, input_roots: list[Path]) -> Path:
    _reject_drive_relative(out, "out")
    if out.exists():
        _reject_symlink(out, "out")
        raise MatrixBuildError(f"output path already exists (must be fresh): {out}")
    parent = out.parent
    _require(parent.is_dir(), f"output parent directory does not exist: {parent}")
    _reject_symlink(parent, "out.parent")
    resolved = parent.resolve() / out.name
    for root in (_ROOT, *input_roots):
        root_res = root.resolve()
        _require(
            not resolved.is_relative_to(root_res),
            f"output path {resolved} must not reside inside input/repo directory {root_res}",
        )
    return resolved


def prepare_config(
    *,
    out: Path,
    project: Path,
    cells_spec: str | Iterable[str] | None = None,
    toolchain_root: Path | None = None,
    ndk: Path | None = None,
    android_sdk: Path | None = None,
    java: Path | None = None,
    dotnet: Path | None = None,
    nuget_cache: Path | None = None,
    vma: Path | None = None,
    sdk_dir: Path | None = None,
    sdk_pin: str | None = None,
    kit_dir: Path | None = None,
    kit_pin: str | None = None,
    content_root: Path | None = None,
    dev_base: Path | None = None,
    dev_base_pin: str | None = None,
    dev_alt: Path | None = None,
    dev_alt_pin: str | None = None,
    ship_base: Path | None = None,
    ship_base_pin: str | None = None,
    ship_alt: Path | None = None,
    ship_alt_pin: str | None = None,
    jobs: int = 4,
    archive: bool = False,
    skip_template_check: bool = False,
    skip_toolchain_verify: bool = False,
    require_dev_diagnostics: bool = False,
    python_exe: str = sys.executable,
    runtime_sources: tuple[Path, str] | None = None,
) -> MatrixBuildConfig:
    """Validate all inputs, pins, paths, and produce an immutable MatrixBuildConfig (strictly read-only)."""
    _require(isinstance(jobs, int) and not isinstance(jobs, bool) and jobs > 0, f"invalid --jobs: {jobs!r}")
    cells = parse_cells(cells_spec)
    _require(not (sdk_dir is not None and kit_dir is not None), "specify at most one of --sdk or --kit")

    _reject_symlink(project, "project")
    _require(project.is_dir(), f"missing --project directory: {project}")
    project_res = project.resolve()
    project_files = builder._files(project_res)
    try:
        for language in sorted({cell[2] for cell in cells}):
            builder._check_project(project_files, language)
    except ValueError as exc:
        raise MatrixBuildError(f"invalid project directory {project_res}: {exc}") from exc

    input_roots: list[Path] = [project_res]

    if kit_dir is not None:
        sdk_mode = "reuse_kit"
        _reject_symlink(kit_dir, "kit")
        _require(kit_dir.is_dir(), f"missing --kit directory: {kit_dir}")
        kit_pin_checked = _require_hex64(kit_pin, "kit-pin")
        kit_res = kit_dir.resolve()
        cam.kit_input(kit_res, kit_pin_checked, check_templates=not skip_template_check)
        sdk_res = None
        sdk_pin_checked = None
        input_roots.append(kit_res)
    elif sdk_dir is not None:
        sdk_mode = "reuse_sdk"
        _reject_symlink(sdk_dir, "sdk")
        _require(sdk_dir.is_dir(), f"missing --sdk directory: {sdk_dir}")
        sdk_pin_checked = _require_hex64(sdk_pin, "sdk-pin")
        sdk_res = sdk_dir.resolve()
        sdk_manifest, _ = _load_json_strict(sdk_res.parent / "sdk.json", "sdk.json", expected_pin=sdk_pin_checked)
        builder._match(builder._files(sdk_res), sdk_manifest, sdk_res)
        kit_res = None
        kit_pin_checked = None
        input_roots.append(sdk_res.parent)
    else:
        sdk_mode = "build_sdk"
        _require(sdk_pin is None and kit_pin is None, "unexpected --sdk-pin or --kit-pin without --sdk/--kit")
        sdk_res = None
        sdk_pin_checked = None
        kit_res = None
        kit_pin_checked = None

    need_managed = any(lang == "managed" for _, _, lang in cells)
    need_vma = sdk_mode == "build_sdk"
    tc = resolve_toolchain(
        toolchain_root=toolchain_root,
        ndk=ndk,
        android_sdk=android_sdk,
        java=java,
        dotnet=dotnet,
        nuget_cache=nuget_cache,
        vma=vma,
        need_managed=need_managed,
        need_vma=need_vma,
    )
    input_roots.extend([tc.ndk, tc.android_sdk, tc.java])
    if runtime_sources is not None:
        _require(any(c[1:] == ("shipping", "managed") for c in cells),
                 "--runtime-sources requires a managed shipping cell")
        _require(tc.dotnet is not None and tc.nuget_cache is not None,
                 "--runtime-sources requires dotnet and a NuGet cache")
        path, pin = runtime_sources
        _reject_symlink(path, "runtime sources")
        try:
            provenance._source_lock(path, _require_hex64(pin, "runtime sources"))
        except (ValueError, TypeError, csi.AuditInputError) as exc:
            raise MatrixBuildError(f"invalid runtime sources: {exc}") from exc
        runtime_sources = (path.resolve(), pin)
    if tc.vma is not None:
        input_roots.append(tc.vma)
    if toolchain_root is not None:
        input_roots.append(toolchain_root.resolve())

    needed_profiles = {profile for _, profile, _ in cells}
    content = resolve_content(
        needed_profiles=needed_profiles,
        content_root=content_root,
        dev_base=dev_base,
        dev_base_pin=dev_base_pin,
        dev_alt=dev_alt,
        dev_alt_pin=dev_alt_pin,
        ship_base=ship_base,
        ship_base_pin=ship_base_pin,
        ship_alt=ship_alt,
        ship_alt_pin=ship_alt_pin,
    )
    for prof_entry in content.values():
        input_roots.append(prof_entry["p"]["dir"])
        input_roots.append(prof_entry["q"]["dir"])
    if content_root is not None:
        input_roots.append(content_root.resolve())

    out_res = _validate_output_path(out, input_roots)
    return MatrixBuildConfig(
        out=out_res,
        project=project_res,
        cells=cells,
        toolchain=tc,
        content=content,
        sdk_mode=sdk_mode,
        sdk_dir=sdk_res,
        sdk_pin=sdk_pin_checked,
        kit_dir=kit_res,
        kit_pin=kit_pin_checked,
        jobs=jobs,
        archive=archive,
        skip_template_check=skip_template_check,
        skip_toolchain_verify=skip_toolchain_verify,
        require_dev_diagnostics=require_dev_diagnostics,
        runtime_sources=runtime_sources,
        python_exe=python_exe,
    )


def build_plan(config: MatrixBuildConfig) -> dict:
    """Build the deterministic command execution plan (used for both --dry-run and execution)."""
    py = config.python_exe
    out = config.out
    tc = config.toolchain
    steps: list[dict] = []

    sdk_out_root = out / "sdk"
    sdk_dir = config.sdk_dir if config.sdk_mode == "reuse_sdk" else (sdk_out_root / "sdk")
    sdk_pin_token = config.sdk_pin if config.sdk_pin is not None else "<SDK_PIN>"

    kit_dir = config.kit_dir if config.sdk_mode == "reuse_kit" else (out / "kit")
    kit_pin_token = config.kit_pin if config.kit_pin is not None else "<KIT_PIN>"

    if config.sdk_mode == "build_sdk":
        steps.append({
            "id": "build-sdk",
            "stage": "build_sdk",
            "cell": None,
            "script": _BUILD_SDK_SCRIPT.relative_to(_ROOT).as_posix(),
            "argv": [
                py, "-B", str(_BUILD_SDK_SCRIPT),
                "--out", str(sdk_out_root),
                "--ndk", str(tc.ndk),
                "--vma", str(tc.vma),
                "--jobs", str(config.jobs),
            ],
            "expectedOutputs": [str(sdk_out_root / "sdk.json"), str(sdk_dir)],
        })

    if config.sdk_mode in ("build_sdk", "reuse_sdk"):
        steps.append({
            "id": "export-kit",
            "stage": "export_kit",
            "cell": None,
            "script": _NOVA_PLATFORM_SCRIPT.relative_to(_ROOT).as_posix(),
            "argv": [
                py, "-B", str(_NOVA_PLATFORM_SCRIPT),
                "export",
                "--target", "android",
                "--sdk", str(sdk_dir),
                "--sdk-pin", sdk_pin_token,
                "--out", str(kit_dir),
            ],
            "expectedOutputs": [str(kit_dir / "kit.json"), str(kit_dir / "nova_platform.py")],
        })

    apps_dir = out / "apps"
    reports_dir = out / "reports"
    app_args_for_matrix: list[str] = []

    for cell in config.cells:
        backend, profile, language = cell
        ckey = cell_key(cell)
        slug = cell_slug(cell)
        pkg_dir = apps_dir / slug
        pin_token = f"<RECEIPT_PIN:{ckey}>"
        prof_content = config.content[profile]

        build_argv = [
            py, "-B", str(kit_dir / "nova_platform.py"),
            "build",
            "--kit-pin", kit_pin_token,
            "--project", str(config.project),
            "--base", str(prof_content["p"]["dir"]),
            "--base-pin", prof_content["p"]["pin"],
            "--alternate", str(prof_content["q"]["dir"]),
            "--alternate-pin", prof_content["q"]["pin"],
            "--profile", profile,
            "--language", language,
            "--backend", backend,
            "--ndk", str(tc.ndk),
            "--android-sdk", str(tc.android_sdk),
            "--java", str(tc.java),
            "--jobs", str(config.jobs),
            "--out", str(pkg_dir),
        ]
        if language == "managed":
            build_argv += ["--dotnet", str(tc.dotnet)]
            if tc.nuget_cache is not None:
                build_argv += ["--nuget-cache", str(tc.nuget_cache)]

        steps.append({
            "id": f"build-{slug}",
            "stage": "build_app",
            "cell": ckey,
            "script": "kit/nova_platform.py",
            "argv": build_argv,
            "expectedOutputs": [str(pkg_dir / "receipt.json"), str(pkg_dir / "app" / "NovaGame.apk")],
        })

        verify_argv = [
            py, "-B", str(_VERIFY_APK_SCRIPT),
            "--package", str(pkg_dir),
            "--pin", pin_token,
        ]
        if not config.skip_toolchain_verify:
            verify_argv += [
                "--ndk", str(tc.ndk),
                "--android-sdk", str(tc.android_sdk),
                "--java", str(tc.java),
            ]
        steps.append({
            "id": f"verify-{slug}",
            "stage": "verify_apk",
            "cell": ckey,
            "script": _VERIFY_APK_SCRIPT.relative_to(_ROOT).as_posix(),
            "argv": verify_argv,
            "expectedOutputs": [],
        })

        footprint_out = reports_dir / f"footprint-{slug}.json"
        footprint_argv = [
            py, "-B", str(_CHECK_FOOTPRINT_SCRIPT),
            "--package", str(pkg_dir),
            "--pin", pin_token,
        ]
        if profile == "development" and language == "managed" and config.require_dev_diagnostics:
            footprint_argv.append("--require-dev-diagnostics")
        steps.append({
            "id": f"footprint-{slug}",
            "stage": "check_managed_footprint",
            "cell": ckey,
            "script": _CHECK_FOOTPRINT_SCRIPT.relative_to(_ROOT).as_posix(),
            "argv": footprint_argv,
            "expectedOutputs": [str(footprint_out)],
        })

        if profile == "shipping":
            provenance_args = []
            if language == "managed" and config.runtime_sources is not None:
                source, source_pin = config.runtime_sources
                manifest = reports_dir / f"runtime-{slug}.json"
                script = _HERE / "runtime_provenance/verify.py"
                steps.append({
                    "id": f"provenance-{slug}",
                    "stage": "verify_runtime",
                    "cell": ckey,
                    "script": script.relative_to(_ROOT).as_posix(),
                    "argv": [py, "-B", str(script), "--package", str(pkg_dir), "--pin", pin_token,
                             "--sources", str(source), source_pin, "--dotnet-root", str(tc.dotnet.parent),
                             "--package-cache", str(tc.nuget_cache), "--emit-isolation-manifest", str(manifest)],
                    "expectedOutputs": [str(manifest), str(reports_dir / f"provenance-{slug}.json")],
                })
                provenance_args = ["--runtime-provenance", str(manifest), f"<RUNTIME_PIN:{ckey}>"]
            iso_out = reports_dir / f"isolation-{slug}.json"
            steps.append({
                "id": f"isolation-{slug}",
                "stage": "check_shipping_isolation",
                "cell": ckey,
                "script": _CHECK_ISOLATION_SCRIPT.relative_to(_ROOT).as_posix(),
                "argv": [
                    py, "-B", str(_CHECK_ISOLATION_SCRIPT),
                    "--target", "android",
                    "--input", str(pkg_dir / "app" / "NovaGame.apk"),
                    "--out", str(iso_out),
                    "--quiet", *provenance_args,
                ],
                "expectedOutputs": [str(iso_out)],
            })
            if language == "managed":
                steps.append({
                    "id": f"assembly-store-{slug}",
                    "stage": "check_assembly_store",
                    "cell": ckey,
                    "script": _CHECK_STORE_SCRIPT.relative_to(_ROOT).as_posix(),
                    "argv": [py, "-B", str(_CHECK_STORE_SCRIPT),
                             "--package", str(pkg_dir), "--pin", pin_token, *provenance_args],
                    "expectedOutputs": [str(reports_dir / f"assembly-store-{slug}.json")],
                })

        app_args_for_matrix += ["--app", str(pkg_dir), pin_token]

    full_matrix = len(config.cells) == len(ALL_CELLS)
    matrix_out = reports_dir / "android-matrix.json"
    if full_matrix:
        matrix_argv = [
            py, "-B", str(_CHECK_MATRIX_SCRIPT),
            "--kit", str(kit_dir), kit_pin_token,
            *app_args_for_matrix,
            "--project", str(config.project),
            "--out", str(matrix_out),
        ]
        if config.archive:
            matrix_argv += ["--archive", str(out / "archives")]
        if not config.skip_toolchain_verify:
            matrix_argv += [
                "--ndk", str(tc.ndk),
                "--android-sdk", str(tc.android_sdk),
                "--java", str(tc.java),
            ]
        if config.skip_template_check:
            matrix_argv.append("--skip-template-check")
        steps.append({
            "id": "audit-matrix",
            "stage": "check_android_matrix",
            "cell": None,
            "script": _CHECK_MATRIX_SCRIPT.relative_to(_ROOT).as_posix(),
            "argv": matrix_argv,
            "expectedOutputs": [str(matrix_out), *([str(out / "archives")] if config.archive else [])],
        })

    return {
        "schema": SCHEMA,
        "mode": "dry_run",
        "status": "DRY_RUN_READY" if full_matrix else "DRY_RUN_PARTIAL",
        "deviceExecution": "not_run",
        "target": "android",
        "sdkMode": config.sdk_mode,
        "fullMatrix": full_matrix,
        "out": str(out),
        "project": str(config.project),
        "cells": [cell_key(c) for c in config.cells],
        "toolchain": {
            "ndk": str(tc.ndk),
            "androidSdk": str(tc.android_sdk),
            "java": str(tc.java),
            "dotnet": str(tc.dotnet) if tc.dotnet else None,
            "nugetCache": str(tc.nuget_cache) if tc.nuget_cache else None,
            "vma": str(tc.vma) if tc.vma else None,
            "pins": tc.pins,
        },
        "pins": {
            "sdkPin": config.sdk_pin,
            "kitPin": config.kit_pin,
            "content": {
                prof: {
                    "p": {"dir": str(entry["p"]["dir"]), "pin": entry["p"]["pin"]},
                    "q": {"dir": str(entry["q"]["dir"]), "pin": entry["q"]["pin"]},
                }
                for prof, entry in sorted(config.content.items())
            },
        },
        "steps": steps,
    }


def _default_runner(argv: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(argv, cwd=cwd, capture_output=True, text=True, check=False)


def _parse_stdout_json(proc: subprocess.CompletedProcess[str], step_id: str) -> dict:
    raw = proc.stdout.strip()
    _require(bool(raw), f"step {step_id} produced empty stdout")
    return _json_object(raw, f"step {step_id} stdout")


def _substitute_tokens(argv: list[str], replacements: dict[str, str]) -> list[str]:
    return [replacements.get(item, item) for item in argv]


def _extract_footprint_summary(doc: dict) -> dict:
    totals = doc.get("totals")
    categories = doc.get("categories")
    diag = doc.get("coreClrDiagnostics")
    _require(isinstance(totals, dict), "footprint report missing totals")
    _require(isinstance(categories, dict), "footprint report missing categories")
    _require(isinstance(diag, dict), "footprint report missing coreClrDiagnostics")
    findings = doc.get("findings")
    _require(isinstance(findings, list), "footprint report missing findings list")
    sorted_findings = sorted(
        (
            {
                "code": str(f.get("code", "")),
                "severity": str(f.get("severity", "")),
                "bytes": int(f.get("bytes", 0)),
                "detail": str(f.get("detail", "")),
            }
            for f in findings
        ),
        key=lambda f: (f["code"], f["detail"]),
    )
    return {
        "status": doc["status"],
        "deviceExecution": doc["deviceExecution"],
        "apkFileBytes": int(totals["apkFileBytes"]),
        "uncompressedBytes": int(totals["uncompressedBytes"]),
        "compressedBytes": int(totals["compressedBytes"]),
        "entryCount": int(totals["entryCount"]),
        "nativeLibCount": int(totals["nativeLibCount"]),
        "hostLibraryBytes": int(categories["hostLibrary"]["uncompressedBytes"]),
        "coreClrRuntimeBytes": int(categories["coreClrRuntime"]["uncompressedBytes"]),
        "coreClrDiagnosticsBytes": int(diag["uncompressedBytes"]),
        "coreClrDiagnosticsCompressedBytes": int(diag["compressedBytes"]),
        "hostElfDebugSections": sorted(str(s) for s in doc.get("hostElfDebugSections", [])),
        "findingCount": len(sorted_findings),
        "findingCodes": sorted(f["code"] for f in sorted_findings),
        "findings": sorted_findings,
    }


def _shipping_findings(doc: dict, label: str) -> list[dict]:
    findings = doc.get("findings")
    _require(isinstance(findings, list) and all(
        isinstance(f, dict) and isinstance(f.get("ruleId"), str) and f["ruleId"]
        and isinstance(f.get("category"), str) and f["category"] for f in findings
    ), f"{label} invalid findings")
    _require(type(doc.get("findingCount")) is int and doc["findingCount"] == len(findings)
             and doc.get("status") == ("FAILED" if findings else "PASSED"),
             f"{label} inconsistent findings")
    return findings


def _runtime_summary(doc: dict, outputs: list[str], cell: str, result: dict, sources_pin: str) -> dict:
    manifest, report = map(Path, outputs)
    identity = doc.get("isolationManifest")
    _require(doc.get("schema") == "nova.platform.android.runtime_provenance.v1"
             and doc.get("status") == "MATCHED" and doc.get("deviceExecution") == "not_run"
             and (doc.get("backend"), doc.get("profile"), doc.get("language")) == tuple(cell.split("/"))
             and doc.get("receiptPin") == result["receiptPin"] and doc.get("buildId") == result["buildId"]
             and doc.get("apkSha256") == result["apkVerify"]["apkSha256"]
             and doc.get("sourcesPin") == sources_pin and isinstance(identity, dict)
             and identity.get("path") == str(manifest), f"{cell} runtime provenance identity mismatch")
    pin = _require_hex64(identity.get("sha256"), f"{cell} runtime manifest")
    emitted, _ = _load_json_strict(manifest, f"{cell} runtime manifest", expected_pin=pin)
    try:
        expected = provenance.build_isolation_provenance_manifest(doc)
    except ValueError as exc:
        raise MatrixBuildError(f"{cell} invalid runtime evidence: {exc}") from exc
    _require(builder._canonical(emitted) == builder._canonical(expected),
             f"{cell} runtime manifest disagrees with source verification")
    encoded = builder._canonical(doc) + b"\n"
    with report.open("xb") as stream:
        stream.write(encoded)
    return {"status": doc["status"], "sourcesPin": sources_pin, "manifestSha256": pin,
            "manifestPath": str(manifest), "reportPath": str(report), "reportSha256": _sha_bytes(encoded)}


def _isolation_summary(path: Path, cell: str, apk_sha: str, code: int, runtime_pin: str | None = None) -> dict:
    doc, digest = _load_json_strict(path, f"isolation report for {cell}")
    _require(doc.get("schema") == csi.SCHEMA and doc.get("target") == "android"
             and doc.get("sha256") == apk_sha, f"{cell} isolation report identity mismatch")
    findings = _shipping_findings(doc, f"{cell} isolation")
    runtime = doc.get("runtimeProvenance")
    _require(("runtimeProvenance" not in doc if runtime_pin is None else
              isinstance(runtime, dict) and runtime.get("manifestSha256") == runtime_pin),
             f"{cell} unexpected isolation provenance")
    categories = dict(Counter(f["category"] for f in findings))
    _require(code == int(bool(findings))
             and builder._canonical(doc.get("summaryByCategory")) == builder._canonical(categories),
             f"{cell} inconsistent isolation report or exit code")
    return {
        "status": doc["status"], "findings": len(findings),
        **({"runtimeProvenance": runtime} if runtime_pin is not None else {}),
        "findingRules": sorted(f["ruleId"] for f in findings),
        "summaryByCategory": categories, "reportPath": str(path), "reportSha256": digest,
    }


def _assembly_summary(doc: dict, path: Path, cell: str, result: dict, code: int) -> dict:
    _require(doc.get("schema") == "nova.platform.android.assembly_store.v1"
             and doc.get("deviceExecution") == "not_run"
             and (doc.get("backend"), doc.get("profile"), doc.get("language")) == tuple(cell.split("/"))
             and doc.get("receiptPin") == result["receiptPin"]
             and doc.get("apkSha256") == result["apkVerify"]["apkSha256"],
             f"{cell} assembly store report identity mismatch")
    # The store scanner also checks the original APK. Require agreement with the
    # standalone audit and keep its count separate from the expanded DLLs.
    raw = result["shippingIsolation"]
    expected = {"schema": csi.SCHEMA, "status": raw["status"], "findingCount": raw["findings"],
                "summaryByCategory": raw["summaryByCategory"]}
    if "runtimeProvenance" in raw:
        expected["runtimeProvenance"] = raw["runtimeProvenance"]
    _require(builder._canonical(doc.get("shippingIsolation")) == builder._canonical(expected),
             f"{cell} assembly store disagrees with shipping isolation")
    store = doc.get("assemblyStore")
    _require(isinstance(store, dict) and store.get("member") == cas.STORE
             and store.get("version") == cas.VERSION, f"{cell} invalid assembly store")
    _require_hex64(store.get("sha256"), f"{cell} assembly store")
    if "runtimeProvenance" in raw:
        runtime = store.get("runtimeProvenance")
        _require(isinstance(runtime, dict) and runtime.get("manifestSha256") ==
                 raw["runtimeProvenance"]["manifestSha256"], f"{cell} assembly store provenance mismatch")
    else:
        _require("runtimeProvenance" not in store, f"{cell} unexpected assembly store provenance")
    assemblies = store.get("assemblies")
    _require(isinstance(assemblies, dict) and {"NovaAndroid.dll", "NovaAndroid.r2r.dll",
             "Mono.Android.Runtime.dll", "System.Private.CoreLib.dll"} <= assemblies.keys(),
             f"{cell} incomplete assembly store")
    for name, item in assemblies.items():
        _require(isinstance(item, dict) and type(item.get("bytes")) is int and item["bytes"] > 0,
                 f"{cell} invalid assembly {name}")
        _require_hex64(item.get("sha256"), f"{cell} assembly {name}")
    _require(type(store.get("expandedBytes")) is int
             and store["expandedBytes"] == sum(item["bytes"] for item in assemblies.values()),
             f"{cell} inconsistent assembly size")
    findings = _shipping_findings(store, f"{cell} assembly store")
    failed = raw["status"] == "FAILED" or bool(findings)
    _require(doc.get("status") == ("FAILED" if failed else "PASSED_OFFLINE_ONLY")
             and code == int(failed), f"{cell} inconsistent assembly store report or exit code")
    encoded = builder._canonical(doc) + b"\n"
    with path.open("xb") as stream:
        stream.write(encoded)
    return {
        "status": store["status"], "findingCount": len(findings),
        "findingRules": sorted(f["ruleId"] for f in findings),
        "assemblyCount": len(assemblies), "expandedBytes": store["expandedBytes"],
        "reportPath": str(path), "reportSha256": _sha_bytes(encoded),
    }


def execute_matrix_build(
    config: MatrixBuildConfig,
    *,
    runner: Callable[[list[str], Path], subprocess.CompletedProcess[str]] = _default_runner,
    verify_disk_outputs: bool = True,
) -> dict:
    """Run offline checks. Shipping findings raise after the summary is saved.

    The isolation CLI reports only via its output file. That file is required
    even when an injected runner disables additional disk verification.
    """
    plan = build_plan(config)
    config.out.mkdir(parents=True, exist_ok=False)
    (config.out / "apps").mkdir()
    (config.out / "reports").mkdir()

    replacements: dict[str, str] = {}
    sdk_pin = config.sdk_pin
    kit_pin = config.kit_pin
    cell_results: dict[str, dict] = {}
    step_logs: list[dict] = []
    matrix_audit_result: dict = {
        "status": "SKIPPED_PARTIAL_MATRIX",
        "reason": f"partial --cells selection ({len(config.cells)}/8); full check_android_matrix.py requires all 8 cells",
    }

    for step in plan["steps"]:
        step_id = step["id"]
        stage = step["stage"]
        cell = step["cell"]
        argv = _substitute_tokens(step["argv"], replacements)
        proc = runner(argv, _ROOT)
        # Exit 1 is a blocking finding only if a matching, well-formed report
        # proves it. Any input, subprocess or protocol error still stops here.
        if proc.returncode != 0 and not (proc.returncode == 1 and stage in (
            "check_shipping_isolation", "check_assembly_store"
        )):
            detail = (proc.stderr or proc.stdout or "").strip()
            raise MatrixBuildError(f"step {step_id} failed with exit code {proc.returncode}: {detail}")

        record: dict = {"id": step_id, "stage": stage, "cell": cell, "returncode": proc.returncode}

        if stage == "build_sdk":
            out_doc = _parse_stdout_json(proc, step_id)
            sdk_pin = _require_hex64(out_doc.get("sdkPin"), "build_sdk sdkPin")
            if verify_disk_outputs:
                sdk_json_path = config.out / "sdk" / "sdk.json"
                _load_json_strict(sdk_json_path, "sdk.json", expected_pin=sdk_pin)
            replacements["<SDK_PIN>"] = sdk_pin
            record["sdkPin"] = sdk_pin

        elif stage == "export_kit":
            out_doc = _parse_stdout_json(proc, step_id)
            kit_pin = _require_hex64(out_doc.get("kit"), "nova_platform export kit pin")
            if verify_disk_outputs:
                kit_dir = config.out / "kit"
                cam.kit_input(kit_dir, kit_pin, check_templates=not config.skip_template_check)
            replacements["<KIT_PIN>"] = kit_pin
            record["kitPin"] = kit_pin

        elif stage == "build_app":
            out_doc = _parse_stdout_json(proc, step_id)
            receipt_pin = _require_hex64(out_doc.get("receipt"), f"{cell} receipt pin")
            build_id = _require_hex64(out_doc.get("buildId"), f"{cell} buildId")
            _require(out_doc.get("entry") == "NovaGame.apk", f"{cell} unexpected entry: {out_doc.get('entry')!r}")
            if verify_disk_outputs:
                pkg_dir = config.out / "apps" / cell_slug(tuple(cell.split("/")))
                receipt_doc, _ = _load_json_strict(pkg_dir / "receipt.json", f"{cell}/receipt.json",
                                                   expected_pin=receipt_pin)
                _require(receipt_doc.get("buildId") == build_id, f"{cell} receipt buildId mismatch")
            replacements[f"<RECEIPT_PIN:{cell}>"] = receipt_pin
            cell_results[cell] = {
                "receiptPin": receipt_pin,
                "buildId": build_id,
                "entry": out_doc["entry"],
                "apkVerify": None,
                "managedFootprint": None,
                "shippingIsolation": None,
                "assemblyStore": None,
            }
            record["receiptPin"] = receipt_pin
            record["buildId"] = build_id

        elif stage == "verify_apk":
            out_doc = _parse_stdout_json(proc, step_id)
            _require(out_doc.get("status") == "PASSED_OFFLINE_ONLY",
                     f"{cell} verify_apk unexpected status: {out_doc.get('status')!r}")
            _require(out_doc.get("deviceExecution") == "not_run",
                     f"{cell} verify_apk unexpected deviceExecution: {out_doc.get('deviceExecution')!r}")
            expected_pin = cell_results[cell]["receiptPin"]
            _require(out_doc.get("receiptPin") == expected_pin, f"{cell} verify_apk receiptPin mismatch")
            cell_results[cell]["apkVerify"] = {
                "status": out_doc["status"],
                "deviceExecution": out_doc["deviceExecution"],
                "apkSha256": _require_hex64(out_doc.get("apk", {}).get("apkSha256"), f"{cell} APK"),
            }
            record["status"] = out_doc["status"]

        elif stage == "check_managed_footprint":
            out_doc = _parse_stdout_json(proc, step_id)
            _require(out_doc.get("schema") == "nova.platform.android.managed_footprint.v1",
                     f"{cell} check_managed_footprint unexpected schema: {out_doc.get('schema')!r}")
            _require(out_doc.get("status") == "PASSED_OFFLINE_ONLY",
                     f"{cell} check_managed_footprint unexpected status: {out_doc.get('status')!r}")
            _require(out_doc.get("deviceExecution") == "not_run",
                     f"{cell} check_managed_footprint unexpected deviceExecution: {out_doc.get('deviceExecution')!r}")
            expected_pin = cell_results[cell]["receiptPin"]
            _require(out_doc.get("receiptPin") == expected_pin,
                     f"{cell} check_managed_footprint receiptPin mismatch")
            fp_summary = _extract_footprint_summary(out_doc)
            _require(fp_summary["findingCount"] == 0,
                     f"{cell} check_managed_footprint reported findings: {fp_summary['findingCodes']}")
            fp_report_path = Path(step["expectedOutputs"][0])
            encoded_fp = builder._canonical(out_doc) + b"\n"
            with fp_report_path.open("xb") as stream:
                stream.write(encoded_fp)
            fp_summary["reportPath"] = str(fp_report_path)
            fp_summary["reportSha256"] = _sha_bytes(encoded_fp)
            cell_results[cell]["managedFootprint"] = fp_summary
            record["status"] = out_doc["status"]
            record["apkFileBytes"] = fp_summary["apkFileBytes"]
            record["coreClrDiagnosticsBytes"] = fp_summary["coreClrDiagnosticsBytes"]

        elif stage == "verify_runtime":
            info = cell_results[cell]
            runtime = _runtime_summary(_parse_stdout_json(proc, step_id), step["expectedOutputs"],
                                       cell, info, config.runtime_sources[1])
            info["runtimeProvenance"] = runtime
            replacements[f"<RUNTIME_PIN:{cell}>"] = runtime["manifestSha256"]
            record["status"] = runtime["status"]

        elif stage == "check_shipping_isolation":
            # --quiet uses the report file as the sole result channel.
            info = cell_results[cell]
            info["shippingIsolation"] = _isolation_summary(
                Path(step["expectedOutputs"][0]), cell, info["apkVerify"]["apkSha256"], proc.returncode,
                info.get("runtimeProvenance", {}).get("manifestSha256"))
            record["status"] = info["shippingIsolation"]["status"]

        elif stage == "check_assembly_store":
            out_doc = _parse_stdout_json(proc, step_id)
            cell_results[cell]["assemblyStore"] = _assembly_summary(
                out_doc, Path(step["expectedOutputs"][0]), cell, cell_results[cell], proc.returncode)
            record["status"] = out_doc["status"]

        elif stage == "check_android_matrix":
            out_doc = _parse_stdout_json(proc, step_id)
            _require(out_doc.get("builds") == len(ALL_CELLS),
                     f"check_android_matrix verified {out_doc.get('builds')} builds, expected {len(ALL_CELLS)}")
            _require(out_doc.get("status") == "PASSED_OFFLINE_ONLY",
                     f"check_android_matrix unexpected status: {out_doc.get('status')!r}")
            _require(out_doc.get("deviceExecution") == "not_run",
                     f"check_android_matrix unexpected deviceExecution: {out_doc.get('deviceExecution')!r}")
            report_sha = _require_hex64(out_doc.get("sha256"), "android-matrix.json sha256")
            matrix_path = config.out / "reports" / "android-matrix.json"
            if verify_disk_outputs:
                _load_json_strict(matrix_path, "android-matrix.json", expected_pin=report_sha)
            matrix_audit_result = {
                "status": out_doc["status"],
                "deviceExecution": out_doc["deviceExecution"],
                "builds": out_doc["builds"],
                "reportSha256": report_sha,
                "reportPath": str(matrix_path),
            }
            record["reportSha256"] = report_sha

        step_logs.append(record)

    full_matrix = len(config.cells) == len(ALL_CELLS)
    failed = any(step["returncode"] for step in step_logs)
    summary = {
        "schema": SCHEMA,
        "mode": "execute",
        "status": "FAILED" if failed else ("PASSED_OFFLINE_ONLY" if full_matrix else "PASSED_PARTIAL_OFFLINE_ONLY"),
        "deviceExecution": "not_run",
        "target": "android",
        "sdkMode": config.sdk_mode,
        "fullMatrix": full_matrix,
        "sdkPin": sdk_pin,
        "kitPin": kit_pin,
        "cells": [cell_key(c) for c in config.cells],
        "results": {k: cell_results[k] for k in sorted(cell_results)},
        "matrixAudit": matrix_audit_result,
        "stepsExecuted": len(step_logs),
        "steps": step_logs,
    }
    summary_path = config.out / "reports" / "build-matrix-summary.json"
    encoded = builder._canonical(summary) + b"\n"
    with summary_path.open("xb") as stream:
        stream.write(encoded)
    summary["summaryPath"] = str(summary_path)
    summary["summarySha256"] = _sha_bytes(encoded)
    if failed:
        raise ShippingFindingsError(summary)
    return summary


# ---------------------------------------------------------------------------
# Deterministic Matrix Diff Reporter (--compare-dir)
# ---------------------------------------------------------------------------


def _normalize_isolation_finding(finding: dict) -> dict[str, str]:
    return {
        "ruleId": str(finding.get("ruleId", "")),
        "category": str(finding.get("category", "")),
        "location": str(finding.get("location", "")),
        "match": str(finding.get("match", "")),
    }


def _isolation_finding_key(finding: dict[str, str]) -> str:
    return f"{finding['ruleId']}|{finding['location']}|{finding['match']}"


def inspect_matrix_run_dir(
    run_dir: Path,
    *,
    cells_filter: set[tuple[str, str, str]] | None = None,
    package_glob: str = "*",
    extra_paths: Iterable[str] | None = None,
) -> dict:
    """Strictly read-only audit of all Android packages in a matrix run directory.

    Supports both `build_matrix.py` output directories (`<run_dir>/apps/*/receipt.json`)
    and flat package directories (`<run_dir>/*/receipt.json`, e.g. `F:/NovaRuns/LBSHIP04-android/`).
    Fails closed on ambiguous duplicate cells unless narrowed by `package_glob` / `cells_filter`.
    """
    _reject_symlink(run_dir, "run_dir")
    _require(run_dir.is_dir(), f"missing matrix run directory: {run_dir}")
    resolved = run_dir.resolve()

    apps_sub = resolved / "apps"
    if apps_sub.is_dir():
        _reject_symlink(apps_sub, "apps")
        search_root = apps_sub
        layout = "build_matrix"
    else:
        search_root = resolved
        layout = "flat"

    candidates = []
    for child in sorted(search_root.iterdir(), key=lambda p: p.name):
        if not child.is_dir():
            continue
        if not fnmatch(child.name, package_glob):
            continue
        receipt_path = child / "receipt.json"
        apk_path = child / "app" / "NovaGame.apk"
        if receipt_path.is_file() and apk_path.is_file():
            _reject_symlink(child, f"package {child.name}")
            candidates.append(child)

    _require(bool(candidates), f"no Android packages matching {package_glob!r} found under {search_root}")

    cells_map: dict[str, dict] = {}
    for pkg_dir in candidates:
        receipt_path = pkg_dir / "receipt.json"
        receipt_doc, receipt_pin = _load_json_strict(receipt_path, f"{pkg_dir.name}/receipt.json")
        _require(receipt_doc.get("target") == "android",
                 f"non-android package {pkg_dir.name}: target={receipt_doc.get('target')!r}")
        backend = receipt_doc.get("backend")
        profile = receipt_doc.get("profile")
        language = receipt_doc.get("language")
        _require(backend in BACKENDS and profile in PROFILES and language in LANGUAGES,
                 f"invalid variant in {pkg_dir.name}: {backend}/{profile}/{language}")
        cell_tuple = (backend, profile, language)
        if cells_filter is not None and cell_tuple not in cells_filter:
            continue

        ckey = cell_key(cell_tuple)
        if ckey in cells_map:
            raise MatrixBuildError(
                f"duplicate packages for cell {ckey} under {search_root}: "
                f"{cells_map[ckey]['packageName']} and {pkg_dir.name} "
                f"(narrow with --baseline-glob / --candidate-glob)"
            )

        try:
            fp_doc = cmf.audit_package(pkg_dir, receipt_pin, fail_on_findings=False)
        except cmf.ManagedFootprintError as exc:
            raise MatrixBuildError(f"footprint audit failed for {pkg_dir}: {exc}") from exc
        fp_summary = _extract_footprint_summary(fp_doc)

        isolation_summary: dict | None = None
        if profile == "shipping":
            apk_path = pkg_dir / "app" / "NovaGame.apk"
            try:
                iso_doc = csi.audit_android_apk(apk_path, extra_paths=extra_paths)
            except csi.AuditInputError as exc:
                raise MatrixBuildError(f"shipping isolation audit failed for {apk_path}: {exc}") from exc
            norm_findings = sorted(
                (_normalize_isolation_finding(f) for f in iso_doc.get("findings", [])),
                key=lambda f: (f["ruleId"], f["location"], f["match"]),
            )
            rule_counts = dict(sorted(Counter(f["ruleId"] for f in norm_findings).items()))
            isolation_summary = {
                "status": str(iso_doc["status"]),
                "findingCount": len(norm_findings),
                "ruleCounts": rule_counts,
                "findings": norm_findings,
            }

        inputs_obj = receipt_doc.get("inputs") if isinstance(receipt_doc.get("inputs"), dict) else {}
        cells_map[ckey] = {
            "cell": ckey,
            "backend": backend,
            "profile": profile,
            "language": language,
            "packageName": pkg_dir.name,
            "receiptPin": receipt_pin,
            "buildId": str(receipt_doc.get("buildId", "")),
            "kitPin": inputs_obj.get("kit"),
            "apkSha256": fp_doc["apkSha256"],
            "footprint": fp_summary,
            "shippingIsolation": isolation_summary,
        }

    _require(bool(cells_map), f"no Android packages matched selected cells under {search_root}")
    return {
        "dir": resolved.as_posix(),
        "layout": layout,
        "packageGlob": package_glob,
        "cellCount": len(cells_map),
        "cells": {k: cells_map[k] for k in sorted(cells_map)},
    }


def compare_matrix_dirs(
    baseline_dir: Path,
    candidate_dir: Path,
    *,
    cells_spec: str | Iterable[str] | None = None,
    baseline_glob: str = "*",
    candidate_glob: str = "*",
    extra_paths: Iterable[str] | None = None,
) -> dict:
    """Compare APK sizes, footprint findings, and shipping isolation findings between two Android runs."""
    cells_filter = set(parse_cells(cells_spec)) if cells_spec is not None else None
    baseline = inspect_matrix_run_dir(
        baseline_dir, cells_filter=cells_filter, package_glob=baseline_glob, extra_paths=extra_paths,
    )
    candidate = inspect_matrix_run_dir(
        candidate_dir, cells_filter=cells_filter, package_glob=candidate_glob, extra_paths=extra_paths,
    )

    base_cells = baseline["cells"]
    cand_cells = candidate["cells"]
    all_keys = sorted(set(base_cells) | set(cand_cells))

    diff_cells: dict[str, dict] = {}
    compared_count = 0
    added_cells: list[str] = []
    removed_cells: list[str] = []
    regressed_cells: list[str] = []
    improved_cells: list[str] = []

    total_apk_delta = 0
    total_diag_delta = 0
    total_fp_base = 0
    total_fp_cand = 0
    total_iso_base = 0
    total_iso_cand = 0

    for ckey in all_keys:
        b = base_cells.get(ckey)
        c = cand_cells.get(ckey)

        if b is not None:
            total_fp_base += b["footprint"]["findingCount"]
            if b["shippingIsolation"] is not None:
                total_iso_base += b["shippingIsolation"]["findingCount"]
        if c is not None:
            total_fp_cand += c["footprint"]["findingCount"]
            if c["shippingIsolation"] is not None:
                total_iso_cand += c["shippingIsolation"]["findingCount"]

        if b is None:
            added_cells.append(ckey)
            diff_cells[ckey] = {
                "status": "ADDED",
                "baseline": None,
                "candidate": c,
                "delta": None,
            }
            continue

        if c is None:
            removed_cells.append(ckey)
            diff_cells[ckey] = {
                "status": "REMOVED",
                "baseline": b,
                "candidate": None,
                "delta": None,
            }
            continue

        compared_count += 1
        bf = b["footprint"]
        cf = c["footprint"]

        apk_delta = cf["apkFileBytes"] - bf["apkFileBytes"]
        uncomp_delta = cf["uncompressedBytes"] - bf["uncompressedBytes"]
        comp_delta = cf["compressedBytes"] - bf["compressedBytes"]
        host_delta = cf["hostLibraryBytes"] - bf["hostLibraryBytes"]
        clr_delta = cf["coreClrRuntimeBytes"] - bf["coreClrRuntimeBytes"]
        diag_delta = cf["coreClrDiagnosticsBytes"] - bf["coreClrDiagnosticsBytes"]
        diag_comp_delta = cf["coreClrDiagnosticsCompressedBytes"] - bf["coreClrDiagnosticsCompressedBytes"]

        total_apk_delta += apk_delta
        total_diag_delta += diag_delta

        base_fp_codes = set(bf["findingCodes"])
        cand_fp_codes = set(cf["findingCodes"])
        fp_added = sorted(cand_fp_codes - base_fp_codes)
        fp_resolved = sorted(base_fp_codes - cand_fp_codes)
        fp_delta = cf["findingCount"] - bf["findingCount"]

        bi = b["shippingIsolation"]
        ci = c["shippingIsolation"]
        if bi is not None and ci is not None:
            base_iso_keys = {_isolation_finding_key(f) for f in bi["findings"]}
            cand_iso_keys = {_isolation_finding_key(f) for f in ci["findings"]}
            iso_added = sorted(cand_iso_keys - base_iso_keys)
            iso_resolved = sorted(base_iso_keys - cand_iso_keys)
            iso_delta: int | None = ci["findingCount"] - bi["findingCount"]
        else:
            iso_added = []
            iso_resolved = []
            iso_delta = None

        regressed = bool(
            fp_added
            or fp_delta > 0
            or iso_added
            or (iso_delta is not None and iso_delta > 0)
        )
        improved = (not regressed) and bool(
            fp_resolved
            or fp_delta < 0
            or iso_resolved
            or (iso_delta is not None and iso_delta < 0)
            or apk_delta < 0
            or diag_delta < 0
        )

        if regressed:
            regressed_cells.append(ckey)
        elif improved:
            improved_cells.append(ckey)

        diff_cells[ckey] = {
            "status": "COMPARED",
            "baseline": b,
            "candidate": c,
            "delta": {
                "apkSha256Changed": b["apkSha256"] != c["apkSha256"],
                "apkFileBytesDelta": apk_delta,
                "uncompressedBytesDelta": uncomp_delta,
                "compressedBytesDelta": comp_delta,
                "hostLibraryBytesDelta": host_delta,
                "coreClrRuntimeBytesDelta": clr_delta,
                "coreClrDiagnosticsBytesDelta": diag_delta,
                "coreClrDiagnosticsCompressedBytesDelta": diag_comp_delta,
                "footprintFindingsDelta": fp_delta,
                "footprintFindingsAdded": fp_added,
                "footprintFindingsResolved": fp_resolved,
                "isolationFindingsDelta": iso_delta,
                "isolationFindingsAdded": iso_added,
                "isolationFindingsResolved": iso_resolved,
                "regressed": regressed,
                "improved": improved,
            },
        }

    if regressed_cells:
        verdict = "REGRESSION"
    elif improved_cells:
        verdict = "IMPROVED"
    else:
        verdict = "UNCHANGED"

    return {
        "schema": DIFF_SCHEMA,
        "deviceExecution": "not_run",
        "target": "android",
        "verdict": verdict,
        "baseline": {
            "dir": baseline["dir"],
            "layout": baseline["layout"],
            "packageGlob": baseline["packageGlob"],
            "cellCount": baseline["cellCount"],
        },
        "candidate": {
            "dir": candidate["dir"],
            "layout": candidate["layout"],
            "packageGlob": candidate["packageGlob"],
            "cellCount": candidate["cellCount"],
        },
        "summary": {
            "comparedCells": compared_count,
            "addedCells": added_cells,
            "removedCells": removed_cells,
            "regressedCells": regressed_cells,
            "improvedCells": improved_cells,
            "totalApkFileBytesDelta": total_apk_delta,
            "totalCoreClrDiagnosticsBytesDelta": total_diag_delta,
            "totalFootprintFindingsBaseline": total_fp_base,
            "totalFootprintFindingsCandidate": total_fp_cand,
            "totalFootprintFindingsDelta": total_fp_cand - total_fp_base,
            "totalIsolationFindingsBaseline": total_iso_base,
            "totalIsolationFindingsCandidate": total_iso_cand,
            "totalIsolationFindingsDelta": total_iso_cand - total_iso_base,
        },
        "cells": diff_cells,
    }


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, help="fresh out-of-repo output directory (build mode) or diff JSON path (--compare-dir mode)")
    parser.add_argument("--project", type=Path, default=_ROOT / "tests/library/platform/project",
                        help="Nova library project directory (default: tests/library/platform/project)")
    parser.add_argument("--cells", default="all",
                        help="comma-separated cells (<backend>/<profile>/<language>) or 'all' (default: all 8)")
    parser.add_argument("--dry-run", action="store_true",
                        help="validate all inputs/pins and emit deterministic JSON command plan without writing --out")
    parser.add_argument("--plan-out", type=Path,
                        help="optional new JSON file path to save the --dry-run plan")

    cmp_group = parser.add_argument_group("matrix comparison (--compare-dir)")
    cmp_group.add_argument("--compare-dir", nargs=2, type=Path, metavar=("BASELINE_DIR", "CANDIDATE_DIR"),
                           help="compare APK sizes, footprint findings, and shipping isolation findings between two runs (read-only)")
    cmp_group.add_argument("--baseline-glob", default="*",
                           help="optional package directory glob filter for BASELINE_DIR (default: '*')")
    cmp_group.add_argument("--candidate-glob", default="*",
                           help="optional package directory glob filter for CANDIDATE_DIR (default: '*')")
    cmp_group.add_argument("--fail-on-regression", action="store_true",
                           help="exit 1 in --compare-dir mode if candidate introduces new footprint or isolation findings")
    cmp_group.add_argument("--extra-path", action="append", default=[],
                           help="additional local path prefix to reject during --compare-dir shipping isolation scan")

    tc_group = parser.add_argument_group("toolchain")
    tc_group.add_argument("--toolchain-root", type=Path,
                          help="directory matching LBPORT-04-toolchain layout (android-sdk, jdk, dotnet, nugetcache)")
    tc_group.add_argument("--ndk", type=Path, help="Android NDK directory")
    tc_group.add_argument("--android-sdk", type=Path, help="Android SDK directory")
    tc_group.add_argument("--java", type=Path, help="JAVA_HOME directory (JDK 21)")
    tc_group.add_argument("--dotnet", type=Path, help="path to .NET 10 dotnet executable")
    tc_group.add_argument("--nuget-cache", type=Path, help="optional offline NuGet cache directory")
    tc_group.add_argument("--runtime-sources", nargs=2, metavar=("JSON", "SHA256"),
                          help="verify pinned upstream inputs for each managed shipping APK before isolation")
    tc_group.add_argument("--vma", type=Path, help="directory containing vk_mem_alloc.h (required when building SDK)")

    sdk_group = parser.add_argument_group("sdk / kit reuse (optional)")
    sdk_group.add_argument("--sdk", type=Path, help="pre-built Android SDK directory (adjacent to sdk.json)")
    sdk_group.add_argument("--sdk-pin", help="SHA-256 of sdk.json (required with --sdk)")
    sdk_group.add_argument("--kit", type=Path, help="pre-exported Android kit directory (containing kit.json)")
    sdk_group.add_argument("--kit-pin", help="SHA-256 of kit.json (required with --kit)")

    content_group = parser.add_argument_group("V05 p/q content inputs")
    content_group.add_argument("--content-root", type=Path,
                               help="directory containing dev-p, dev-q, ship-p, ship-q with current.json")
    content_group.add_argument("--dev-base", type=Path)
    content_group.add_argument("--dev-base-pin")
    content_group.add_argument("--dev-alt", type=Path)
    content_group.add_argument("--dev-alt-pin")
    content_group.add_argument("--ship-base", type=Path)
    content_group.add_argument("--ship-base-pin")
    content_group.add_argument("--ship-alt", type=Path)
    content_group.add_argument("--ship-alt-pin")

    parser.add_argument("--jobs", type=int, default=4, help="parallel compile jobs (default: 4)")
    parser.add_argument("--archive", action="store_true",
                        help="ask check_android_matrix.py to emit deterministic deployment ZIPs under <out>/archives")
    parser.add_argument("--skip-template-check", action="store_true",
                        help="pass --skip-template-check to kit validation and check_android_matrix.py")
    parser.add_argument("--skip-toolchain-verify", action="store_true",
                        help="run pure-Python APK/matrix checks without apksigner/aapt2/llvm-readelf")
    parser.add_argument("--require-dev-diagnostics", action="store_true",
                        help="pass --require-dev-diagnostics to check_managed_footprint.py on development managed cells")
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    try:
        if args.compare_dir is not None:
            _require(args.runtime_sources is None, "--compare-dir only supports raw APK isolation")
            baseline_dir, candidate_dir = args.compare_dir
            cells_spec = None if args.cells == "all" else args.cells
            diff = compare_matrix_dirs(
                baseline_dir,
                candidate_dir,
                cells_spec=cells_spec,
                baseline_glob=args.baseline_glob,
                candidate_glob=args.candidate_glob,
                extra_paths=args.extra_path or None,
            )
            rendered = builder._canonical(diff) + b"\n"
            if args.out is not None:
                out_path = _validate_output_path(args.out, [baseline_dir.resolve(), candidate_dir.resolve()])
                with out_path.open("xb") as stream:
                    stream.write(rendered)
            sys.stdout.write(rendered.decode("utf-8"))
            if args.fail_on_regression and diff["verdict"] == "REGRESSION":
                return 1
            return 0

        _require(args.out is not None, "--out is required unless --compare-dir is specified")
        config = prepare_config(
            out=args.out,
            project=args.project,
            cells_spec=args.cells,
            toolchain_root=args.toolchain_root,
            ndk=args.ndk,
            android_sdk=args.android_sdk,
            java=args.java,
            dotnet=args.dotnet,
            nuget_cache=args.nuget_cache,
            vma=args.vma,
            sdk_dir=args.sdk,
            sdk_pin=args.sdk_pin,
            kit_dir=args.kit,
            kit_pin=args.kit_pin,
            content_root=args.content_root,
            dev_base=args.dev_base,
            dev_base_pin=args.dev_base_pin,
            dev_alt=args.dev_alt,
            dev_alt_pin=args.dev_alt_pin,
            ship_base=args.ship_base,
            ship_base_pin=args.ship_base_pin,
            ship_alt=args.ship_alt,
            ship_alt_pin=args.ship_alt_pin,
            jobs=args.jobs,
            archive=args.archive,
            skip_template_check=args.skip_template_check,
            skip_toolchain_verify=args.skip_toolchain_verify,
            require_dev_diagnostics=args.require_dev_diagnostics,
            runtime_sources=(Path(args.runtime_sources[0]), args.runtime_sources[1]) if args.runtime_sources else None,
        )
        if args.dry_run:
            plan = build_plan(config)
            rendered = builder._canonical(plan) + b"\n"
            if args.plan_out is not None:
                _reject_drive_relative(args.plan_out, "plan-out")
                _require(not args.plan_out.exists() and args.plan_out.parent.is_dir(),
                         f"expected a new --plan-out path in an existing directory: {args.plan_out}")
                _reject_symlink(args.plan_out.parent, "plan-out.parent")
                with args.plan_out.open("xb") as stream:
                    stream.write(rendered)
            sys.stdout.write(rendered.decode("utf-8"))
            return 0

        _require(args.plan_out is None, "--plan-out is only valid with --dry-run")
        result = execute_matrix_build(config)
        sys.stdout.write((builder._canonical(result) + b"\n").decode("utf-8"))
        return 0
    except ShippingFindingsError as exc:
        sys.stdout.write((builder._canonical(exc.summary) + b"\n").decode("utf-8"))
        print(f"Android matrix build failed: {exc}", file=sys.stderr)
        return 1
    except (MatrixBuildError, cam.AndroidMatrixError, cmf.ManagedFootprintError,
            csi.AuditInputError, OSError, ValueError, KeyError, TypeError) as exc:
        print(f"Android matrix build failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
