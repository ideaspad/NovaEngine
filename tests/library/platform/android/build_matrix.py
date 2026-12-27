"""Pure-Python 8-cell Android arm64 matrix build & verify orchestrator (SPEC-010 LBSHIP-04).

Orchestrates the full Android arm64-v8a build and offline verification matrix:
  {gles3, vulkan} x {development, shipping} x {native, managed}

Drives:
  1. tests/library/platform/android/build_sdk.py            (when building a fresh SDK)
  2. tools/project_builder/nova_platform.py export          (when exporting a fresh kit)
  3. <kit>/nova_platform.py build                           (once per selected cell)
  4. tests/library/platform/android/verify_apk.py           (once per selected cell)
  5. tests/library/audit/check_shipping_isolation.py        (once per shipping cell)
  6. tests/library/platform/android/check_android_matrix.py (when all 8 cells are selected)

Supports `--dry-run` (strict read-only validation & deterministic command plan),
`--cells` (all 8 cells or a validated subset), `--out` (fresh out-of-repo output
directory), and strict SHA-256 pin verification for SDK, kit, V05 p/q content,
receipts, and final matrix reports. Never executes APKs on device
(`deviceExecution: "not_run"`).
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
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
for _path in (_BUILDER_ROOT, _HERE):
    _text = str(_path)
    if _text not in sys.path:
        sys.path.insert(0, _text)

from nova_builder import platform as builder
import check_android_matrix as cam

SCHEMA = "nova.platform.android.matrix_build.v1"
BACKENDS = cam.BACKENDS
PROFILES = cam.PROFILES
LANGUAGES = cam.LANGUAGES
ALL_CELLS: tuple[tuple[str, str, str], ...] = cam.REQUIRED_VARIANTS

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_DRIVE_REL = re.compile(r"^[A-Za-z]:(?![\\/])")
_PROJECT_FILES = {"project.h", "project.cpp", "native.cpp", "Game.cs"}

_BUILD_SDK_SCRIPT = _HERE / "build_sdk.py"
_NOVA_PLATFORM_SCRIPT = _ROOT / "tools/project_builder/nova_platform.py"
_VERIFY_APK_SCRIPT = _HERE / "verify_apk.py"
_CHECK_MATRIX_SCRIPT = _HERE / "check_android_matrix.py"
_CHECK_ISOLATION_SCRIPT = _ROOT / "tests/library/audit/check_shipping_isolation.py"


class MatrixBuildError(ValueError):
    """Raised when Android matrix build planning, pin checks, or execution fails."""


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

    def unique_pairs(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise MatrixBuildError(f"duplicate JSON key {k!r} in {path}")
            obj[k] = v
        return obj

    try:
        doc = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise MatrixBuildError(f"invalid JSON in {path}: {exc}") from exc
    _require(isinstance(doc, dict), f"expected JSON object in {path}")
    return doc, actual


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


def _resolve_slot_from_content_root(root: Path, slot_name: str, explicit_dir: Path | None,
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
    python_exe: str = sys.executable


def _validate_output_path(out: Path, input_roots: list[Path]) -> Path:
    _reject_drive_relative(out, "out")
    if out.exists():
        _reject_symlink(out, "out")
        raise MatrixBuildError(f"output directory already exists (must be fresh): {out}")
    parent = out.parent
    _require(parent.is_dir(), f"output parent directory does not exist: {parent}")
    _reject_symlink(parent, "out.parent")
    resolved = parent.resolve() / out.name
    for root in (_ROOT, *input_roots):
        root_res = root.resolve()
        _require(
            not resolved.is_relative_to(root_res),
            f"output directory {resolved} must not reside inside input/repo directory {root_res}",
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
    python_exe: str = sys.executable,
) -> MatrixBuildConfig:
    """Validate all inputs, pins, paths, and produce an immutable MatrixBuildConfig (strictly read-only)."""
    _require(isinstance(jobs, int) and not isinstance(jobs, bool) and jobs > 0, f"invalid --jobs: {jobs!r}")
    cells = parse_cells(cells_spec)
    _require(not (sdk_dir is not None and kit_dir is not None), "specify at most one of --sdk or --kit")

    _reject_symlink(project, "project")
    _require(project.is_dir(), f"missing --project directory: {project}")
    project_res = project.resolve()
    project_files = builder._files(project_res)
    _require(
        set(project_files.keys()) == _PROJECT_FILES,
        f"project directory {project_res} must contain exact files {sorted(_PROJECT_FILES)}, got {sorted(project_files)}",
    )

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

        if profile == "shipping":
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
                    "--quiet",
                ],
                "expectedOutputs": [str(iso_out)],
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
    try:
        doc = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise MatrixBuildError(f"step {step_id} produced invalid JSON stdout: {exc}") from exc
    _require(isinstance(doc, dict), f"step {step_id} JSON stdout must be an object")
    return doc


def _substitute_tokens(argv: list[str], replacements: dict[str, str]) -> list[str]:
    return [replacements.get(item, item) for item in argv]


def execute_matrix_build(
    config: MatrixBuildConfig,
    *,
    runner: Callable[[list[str], Path], subprocess.CompletedProcess[str]] = _default_runner,
    verify_disk_outputs: bool = True,
) -> dict:
    """Execute the full Android matrix build & verification pipeline into a fresh output dir."""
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
        if proc.returncode != 0:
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
                "shippingIsolation": None,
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
                "apkSha256": out_doc.get("apk", {}).get("apkSha256"),
            }
            record["status"] = out_doc["status"]

        elif stage == "check_shipping_isolation":
            iso_path = Path(step["expectedOutputs"][0])
            if verify_disk_outputs:
                iso_doc, iso_sha = _load_json_strict(iso_path, f"isolation report for {cell}")
                _require(iso_doc.get("status") == "PASSED" and not iso_doc.get("findings"),
                         f"{cell} shipping isolation failed: {iso_doc.get('findings')}")
                cell_results[cell]["shippingIsolation"] = {
                    "status": iso_doc["status"],
                    "findings": len(iso_doc.get("findings", [])),
                    "reportSha256": iso_sha,
                }
            else:
                cell_results[cell]["shippingIsolation"] = {"status": "PASSED", "findings": 0}
            record["status"] = "PASSED"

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
    summary = {
        "schema": SCHEMA,
        "mode": "execute",
        "status": "PASSED_OFFLINE_ONLY" if full_matrix else "PASSED_PARTIAL_OFFLINE_ONLY",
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
    return summary


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True, help="fresh out-of-repo output directory")
    parser.add_argument("--project", type=Path, default=_ROOT / "tests/library/platform/project",
                        help="Nova library project directory (default: tests/library/platform/project)")
    parser.add_argument("--cells", default="all",
                        help="comma-separated cells (<backend>/<profile>/<language>) or 'all' (default: all 8)")
    parser.add_argument("--dry-run", action="store_true",
                        help="validate all inputs/pins and emit deterministic JSON command plan without writing --out")
    parser.add_argument("--plan-out", type=Path,
                        help="optional new JSON file path to save the --dry-run plan")

    tc_group = parser.add_argument_group("toolchain")
    tc_group.add_argument("--toolchain-root", type=Path,
                          help="directory matching LBPORT-04-toolchain layout (android-sdk, jdk, dotnet, nugetcache)")
    tc_group.add_argument("--ndk", type=Path, help="Android NDK directory")
    tc_group.add_argument("--android-sdk", type=Path, help="Android SDK directory")
    tc_group.add_argument("--java", type=Path, help="JAVA_HOME directory (JDK 21)")
    tc_group.add_argument("--dotnet", type=Path, help="path to .NET 10 dotnet executable")
    tc_group.add_argument("--nuget-cache", type=Path, help="optional offline NuGet cache directory")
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
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    try:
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
    except (MatrixBuildError, cam.AndroidMatrixError, OSError, ValueError, KeyError, TypeError) as exc:
        print(f"Android matrix build failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
