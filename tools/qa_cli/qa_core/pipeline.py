"""QA-01 local build orchestration: asset_baker + project_builder + headless runner."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import stat
import sys
import tempfile
from contextlib import suppress
from typing import Any

sys.dont_write_bytecode = True

from .runner import (
    audit_link_map,
    audit_wasm_imports,
    build_toolchain_env,
    run_argv,
)

REPO_ROOT = Path(__file__).resolve().parents[3]
BAKER_CLI = REPO_ROOT / "tools" / "asset_baker" / "baker.py"
BUILDER_CLI = REPO_ROOT / "tools" / "project_builder" / "nova_build.py"
AUTHORING_CMAKE_DIR = REPO_ROOT / "tests" / "authoring"
EM_TOOLCHAIN = Path("F:/emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake")

# Reuse the exporter's policy and cooked bundle reader, including its migration errors.
if str(BUILDER_CLI.parent) not in sys.path:
    sys.path.insert(0, str(BUILDER_CLI.parent))
from nova_builder.baker_bridge import BakerBridgeError, verify_cooked_bundle_dir
from nova_builder.locale_graph import (
    FIXED_LOCALES,
    audit_locale_tables,
    parse_locale_csv,
)
from nova_builder.path_safety import PathTraversalError, safe_join
from nova_builder.pipeline import install_staged_directory
from nova_builder.profiles import ResolveError, resolve_feature_profile
from nova_builder.shader_inspect import (
    ShaderInspectError,
    inspect_shader_package_file,
)


_EXPECTED_SHADER_POLICY: dict[str, dict[str, Any]] = {
    "WebGL2": {"formatVersion": 1, "nvshBackend": "WebGL2", "payloadFormat": "GlslEs300"},
    "GLES3": {"formatVersion": 1, "nvshBackend": "WebGL2", "payloadFormat": "GlslEs300"},
    "Vulkan": {"formatVersion": 1, "nvshBackend": "Vulkan", "payloadFormat": "Spirv13"},
    "D3D12": {"formatVersion": 1, "nvshBackend": "D3D12", "payloadFormat": "Dxil"},
    "Metal": {"formatVersion": 2, "nvshBackend": "Metal", "payloadFormat": "MetalLibrary"},
}


class QaBuildError(RuntimeError):
    def __init__(self, step: str, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(f"[{step}] {code}: {message}")
        self.step = step
        self.code = code
        self.message = message
        self.details = details or {}


def _resolve_export(
    project: Path, target: str, profile: str, backend: str | None, cook_profile: str | None,
) -> tuple[dict[str, Any], str]:
    try:
        config = json.loads((project / "nova.project.json").read_text(encoding="utf-8"))
        if not isinstance(config, dict):
            raise ValueError("nova.project.json root must be an object")
        caps = resolve_feature_profile(target, profile, config, backend=backend)["capabilityTable"]
    except ResolveError as exc:
        raise QaBuildError("00_preflight", exc.code, exc.message, exc.details) from exc
    except (OSError, ValueError, TypeError) as exc:
        raise QaBuildError("00_preflight", "invalid_project_config", str(exc)) from exc
    if target not in ("web", "android", "windows", "ios"):
        raise QaBuildError("00_preflight", "unsupported_cook_target", f"No QA asset profile for {target}")
    expected = f"{target}_{caps['gpuBackend'].lower()}"
    if cook_profile is not None and cook_profile != expected:
        raise QaBuildError(
            "00_preflight", "cook_profile_mismatch",
            f"{target}/{caps['gpuBackend']} requires cook profile '{expected}', got '{cook_profile}'",
            {"expected": expected, "actual": cook_profile},
        )
    return caps, expected


def _check_export_identity(manifest: dict[str, Any], report: dict[str, Any], caps: dict[str, Any]) -> None:
    expected = {"target": caps["target"], "profile": caps["profile"]}
    build_id = manifest.get("buildId")
    if (not build_id or report.get("buildId") != build_id or report.get("ok") is not True
            or report.get("backend") != caps["gpuBackend"]
            or any(obj.get(key) != value for obj in (manifest, report) for key, value in expected.items())
            or manifest.get("capabilityTable") != caps):
        raise QaBuildError(
            "03_project_validate", "export_identity_mismatch",
            "Exported package, build report and requested target policy disagree",
            {"expected": caps, "actual": manifest.get("capabilityTable"), "buildId": build_id,
             "reportedBuildId": report.get("buildId"), "reportedBackend": report.get("backend")},
        )


def _failed_shader_package_record(
    rel_path: str,
    integrity_status: str,
    cpp_status: str,
) -> dict[str, Any]:
    return {
        "path": rel_path,
        "ok": False,
        "integrityStatus": integrity_status,
        "cppIntegrityStatus": cpp_status,
        "formatVersion": 0,
        "bundleBackend": "Null",
        "payloadFormats": [],
        "stageMask": [],
        "variantCount": 0,
        "compiledVariantCount": 0,
        "totalBytes": 0,
        "totalPayloadBytes": 0,
        "fileSha256": "",
        "bundleSha256": "",
    }


def audit_exported_shaders(
    export_dir: Path,
    capability_table: dict[str, Any],
    *,
    manifest: dict[str, Any] | None = None,
    require_shaders: bool = False,
) -> dict[str, Any]:
    """Discover and inspect exported .nvsh shader packages via Wave 12 shader_inspect.

    Returns a deterministic shaderAudit report (`ok`, `packageCount`, `validCount`,
    `backends`, `payloadFormats`, `packages`, `errors`). Never follows symlinks.
    """
    export_root = Path(export_dir)
    target = str(capability_table.get("target", ""))
    gpu_backend = str(capability_table.get("gpuBackend", ""))
    expected_policy = _EXPECTED_SHADER_POLICY.get(gpu_backend)

    discovered_nvsh: dict[str, Path] = {}
    prewarm_files_found: list[str] = []
    errors: list[dict[str, Any]] = []

    if gpu_backend and gpu_backend != "None" and expected_policy is None:
        errors.append({
            "path": "",
            "code": "unsupported_shader_backend",
            "integrityStatus": "corrupt_table",
            "cppIntegrityStatus": "InvalidBackend",
            "failedIndex": 0,
            "message": f"Unsupported target GPU backend '{gpu_backend}' for shader audit",
        })

    if export_root.is_dir():
        def _on_walk_error(exc: OSError) -> None:
            raise exc

        try:
            for dirpath, dirnames, filenames in os.walk(export_root, followlinks=False, onerror=_on_walk_error):
                dirnames.sort()
                filenames.sort()
                base = Path(dirpath)
                for fname in filenames:
                    full = base / fname
                    rel = full.relative_to(export_root).as_posix()
                    low = fname.lower()
                    if low.endswith(".nvsh"):
                        discovered_nvsh[rel] = full
                    elif low == "pso_prewarm.json":
                        prewarm_files_found.append(rel)
        except OSError as exc:
            errors.append({
                "path": "",
                "code": "export_dir_unreadable",
                "integrityStatus": "corrupt_table",
                "cppIntegrityStatus": "IoError",
                "failedIndex": 0,
                "message": f"Failed to scan exported package for .nvsh files: {exc}",
            })
    else:
        errors.append({
            "path": "",
            "code": "missing_export_dir",
            "integrityStatus": "truncated",
            "cppIntegrityStatus": "MissingDirectory",
            "failedIndex": 0,
            "message": f"Export directory does not exist: {export_root}",
        })

    manifest_nvsh_sha: dict[str, str | None] = {}
    manifest_prewarm_declared = False
    if isinstance(manifest, dict):
        if isinstance(manifest.get("prewarmManifest"), dict) and manifest["prewarmManifest"]:
            manifest_prewarm_declared = True
        artifacts = manifest.get("artifacts")
        if isinstance(artifacts, list):
            for entry in artifacts:
                if not isinstance(entry, dict):
                    continue
                art_path = entry.get("path")
                if isinstance(art_path, str) and art_path.lower().endswith(".nvsh"):
                    sha_val = entry.get("sha256")
                    manifest_nvsh_sha[art_path] = sha_val if isinstance(sha_val, str) else None

    all_rel_paths = sorted(set(discovered_nvsh) | set(manifest_nvsh_sha))
    shaders_expected = require_shaders or manifest_prewarm_declared or bool(prewarm_files_found)

    packages: list[dict[str, Any]] = []
    valid_count = 0
    seen_backends: set[str] = set()
    seen_payload_formats: set[str] = set()

    if not all_rel_paths and not errors and shaders_expected:
        errors.append({
            "path": "",
            "code": "missing_shader_packages",
            "integrityStatus": "truncated",
            "cppIntegrityStatus": "EmptyInput",
            "failedIndex": 0,
            "message": (
                f"Export for target={target}/{gpu_backend} declares shader prewarm "
                "metadata but contains no .nvsh shader packages"
            ),
        })

    for rel_path in all_rel_paths:
        if rel_path in discovered_nvsh:
            nvsh_path = discovered_nvsh[rel_path]
        else:
            try:
                nvsh_path = safe_join(export_root, rel_path, label="shader package artifact")
            except PathTraversalError as exc:
                errors.append({
                    "path": rel_path,
                    "code": "unsafe_shader_path",
                    "integrityStatus": "corrupt_table",
                    "cppIntegrityStatus": "InvalidPath",
                    "failedIndex": 0,
                    "message": str(exc),
                })
                packages.append(_failed_shader_package_record(rel_path, "corrupt_table", "InvalidPath"))
                continue
            if not nvsh_path.exists():
                errors.append({
                    "path": rel_path,
                    "code": "missing_shader_package",
                    "integrityStatus": "truncated",
                    "cppIntegrityStatus": "MissingFile",
                    "failedIndex": 0,
                    "message": f"Manifest-declared shader package '{rel_path}' is missing on disk",
                })
                packages.append(_failed_shader_package_record(rel_path, "truncated", "MissingFile"))
                continue

        if nvsh_path.is_symlink() or not nvsh_path.is_file():
            code = "symlink_rejected" if nvsh_path.is_symlink() else "not_a_file"
            errors.append({
                "path": rel_path,
                "code": code,
                "integrityStatus": "corrupt_table",
                "cppIntegrityStatus": "InvalidFile",
                "failedIndex": 0,
                "message": f"Shader package '{rel_path}' must be an ordinary regular file",
            })
            packages.append(_failed_shader_package_record(rel_path, "corrupt_table", "InvalidFile"))
            continue

        try:
            report = inspect_shader_package_file(
                nvsh_path,
                verify_checksums=True,
                validate_payloads=True,
                allow_legacy_auto_backend=True,
            )
        except ShaderInspectError as exc:
            errors.append({
                "path": rel_path,
                "code": exc.code,
                "integrityStatus": "corrupt_table",
                "cppIntegrityStatus": "InspectError",
                "failedIndex": 0,
                "message": exc.message,
            })
            packages.append(_failed_shader_package_record(rel_path, "corrupt_table", "InspectError"))
            continue

        pkg_errors: list[dict[str, Any]] = []
        if not report.get("ok") or report.get("integrityStatus") != "ok":
            pkg_errors.append({
                "path": rel_path,
                "code": f"nvsh_{report.get('integrityStatus', 'invalid')}",
                "integrityStatus": str(report.get("integrityStatus", "corrupt_table")),
                "cppIntegrityStatus": str(report.get("cppIntegrityStatus", "Invalid")),
                "failedIndex": int(report.get("failedIndex", 0)),
                "message": str(report.get("error") or "NVSH package failed integrity inspection"),
            })
        else:
            if report["variantCount"] <= 0 or report["compiledVariantCount"] <= 0:
                pkg_errors.append({
                    "path": rel_path,
                    "code": "empty_shader_variants",
                    "integrityStatus": "corrupt_table",
                    "cppIntegrityStatus": "EmptyVariants",
                    "failedIndex": 0,
                    "message": (
                        f"Shader package '{rel_path}' contains no compiled shader variants "
                        f"(variants={report['variantCount']}, compiled={report['compiledVariantCount']})"
                    ),
                })
            elif report["uncompiledVariantCount"] > 0:
                pkg_errors.append({
                    "path": rel_path,
                    "code": "uncompiled_shader_variants",
                    "integrityStatus": "corrupt_table",
                    "cppIntegrityStatus": "UncompiledVariants",
                    "failedIndex": 0,
                    "message": (
                        f"Shader package '{rel_path}' contains {report['uncompiledVariantCount']} "
                        "uncompiled variant(s)"
                    ),
                })

            if expected_policy is not None:
                exp_ver = expected_policy["formatVersion"]
                exp_backend = expected_policy["nvshBackend"]
                exp_fmt = expected_policy["payloadFormat"]
                if report["formatVersion"] != exp_ver:
                    pkg_errors.append({
                        "path": rel_path,
                        "code": "shader_version_mismatch",
                        "integrityStatus": "unsupported_version",
                        "cppIntegrityStatus": "VersionMismatch",
                        "failedIndex": 0,
                        "message": (
                            f"Shader package '{rel_path}' has NVSH v{report['formatVersion']} "
                            f"but target {target}/{gpu_backend} requires NVSH v{exp_ver}"
                        ),
                    })
                allowed_backends = {exp_backend}
                if exp_ver == 1:
                    allowed_backends.add("Auto")
                if report["bundleBackend"] not in allowed_backends:
                    pkg_errors.append({
                        "path": rel_path,
                        "code": "shader_backend_mismatch",
                        "integrityStatus": "corrupt_table",
                        "cppIntegrityStatus": "InvalidBackend",
                        "failedIndex": 0,
                        "message": (
                            f"Shader package '{rel_path}' has backend '{report['bundleBackend']}' "
                            f"but target {target}/{gpu_backend} requires '{exp_backend}'"
                        ),
                    })
                if exp_fmt not in report["payloadFormats"]:
                    pkg_errors.append({
                        "path": rel_path,
                        "code": "shader_payload_format_mismatch",
                        "integrityStatus": "corrupt_table",
                        "cppIntegrityStatus": "InvalidPayloadFormat",
                        "failedIndex": 0,
                        "message": (
                            f"Shader package '{rel_path}' is missing expected payload format "
                            f"'{exp_fmt}' for target {target}/{gpu_backend} "
                            f"(found: {report['payloadFormats']})"
                        ),
                    })

            expected_sha = manifest_nvsh_sha.get(rel_path)
            if expected_sha is not None and report["fileSha256"] != expected_sha:
                pkg_errors.append({
                    "path": rel_path,
                    "code": "manifest_sha256_mismatch",
                    "integrityStatus": "corrupt_table",
                    "cppIntegrityStatus": "ChecksumMismatch",
                    "failedIndex": 0,
                    "message": (
                        f"Shader package '{rel_path}' SHA-256 '{report['fileSha256']}' "
                        f"disagrees with build-manifest.json '{expected_sha}'"
                    ),
                })

        pkg_ok = len(pkg_errors) == 0
        if pkg_ok:
            valid_count += 1
            seen_backends.add(str(report["bundleBackend"]))
            for fmt in report["payloadFormats"]:
                seen_payload_formats.add(str(fmt))
        else:
            errors.extend(pkg_errors)

        packages.append({
            "path": rel_path,
            "ok": pkg_ok,
            "integrityStatus": str(report.get("integrityStatus", "corrupt_table")),
            "cppIntegrityStatus": str(report.get("cppIntegrityStatus", "Invalid")),
            "formatVersion": int(report.get("formatVersion", 0)),
            "bundleBackend": str(report.get("bundleBackend", "Null")),
            "payloadFormats": list(report.get("payloadFormats", [])),
            "stageMask": list(report.get("stageMask", [])),
            "variantCount": int(report.get("variantCount", 0)),
            "compiledVariantCount": int(report.get("compiledVariantCount", 0)),
            "totalBytes": int(report.get("totalBytes", 0)),
            "totalPayloadBytes": int(report.get("totalPayloadBytes", 0)),
            "fileSha256": str(report.get("fileSha256", "")),
            "bundleSha256": str(report.get("bundleSha256", "")),
        })

    return {
        "ok": len(errors) == 0,
        "expectedTarget": target,
        "expectedBackend": gpu_backend,
        "expectedPayloadFormat": expected_policy["payloadFormat"] if expected_policy is not None else None,
        "packageCount": len(packages),
        "validCount": valid_count,
        "backends": sorted(seen_backends),
        "payloadFormats": sorted(seen_payload_formats),
        "packages": packages,
        "errors": errors,
    }


def validate_exported_shaders(
    export_dir: Path,
    capability_table: dict[str, Any],
    *,
    manifest: dict[str, Any] | None = None,
    require_shaders: bool = False,
) -> dict[str, Any]:
    """Run fail-closed post-export shader package audit, raising QaBuildError on any violation."""
    audit = audit_exported_shaders(
        export_dir,
        capability_table,
        manifest=manifest,
        require_shaders=require_shaders,
    )
    if not audit["ok"]:
        first_err = audit["errors"][0]["message"] if audit["errors"] else "shader package audit failed"
        raise QaBuildError(
            "03_shader_audit",
            "shader_package_invalid",
            f"Exported shader package validation failed ({len(audit['errors'])} error(s)): {first_err}",
            {"shaderAudit": audit},
        )
    return audit


def _qa_paths_overlap(out: Path, source: Path) -> bool:
    if out.is_relative_to(source) or source.is_relative_to(out):
        return True
    if os.name != "nt":
        return False

    # Windows extended and ordinary names may have different Path anchors
    # for the same directory. Compare existing ancestors without changing
    # which path convention the caller supplied for actual I/O.
    def contains(root: Path, path: Path) -> bool:
        try:
            identity = root.lstat()
        except FileNotFoundError:
            return False
        for parent in (path, *path.parents):
            try:
                if os.path.samestat(identity, parent.lstat()):
                    return True
            except FileNotFoundError:
                continue
        return False

    return contains(source, out) or contains(out, source)


def _qa_output_identity(out: Path) -> os.stat_result | None:
    """Allow creation, an empty directory, or an earlier QA publication at this path."""
    try:
        info = out.lstat()
    except FileNotFoundError:
        return None
    if not stat.S_ISDIR(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise QaBuildError("00_preflight", "invalid_output", f"Expected an ordinary directory: {out}")
    if any(out.iterdir()):
        manifest = out / "qa-build-manifest.json"
        try:
            data = json.loads(manifest.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            data = None
        if (manifest.is_symlink() or not isinstance(data, dict) or data.get("ok") is not True
                or not isinstance(data.get("runners"), dict) or not isinstance(data.get("publishedDir"), str)
                or Path(data["publishedDir"]) != out):
            raise QaBuildError("00_preflight", "unrelated_output", f"Not a previous QA publication: {out}")
    return info


def _check_published_paths(staging: Path, out: Path) -> None:
    """A short staging path does not guarantee a readable Windows publication."""
    if os.name != "nt":
        return

    def units(path: Path) -> int:
        return len(str(path).encode("utf-16-le", errors="surrogatepass")) // 2

    def fail_walk(exc: OSError) -> None:
        raise exc

    # Include the wildcard used by directory enumeration. os.walk must not
    # silently skip an unreadable subtree of the candidate.
    longest, public = 0, out
    try:
        for directory, _, files in os.walk(staging, onerror=fail_walk):
            parent = out / Path(directory).relative_to(staging)
            for name in ("*", *files):
                path = parent / name
                length = units(path)
                if length > longest:
                    longest, public = length, path
    except OSError as exc:
        raise QaBuildError("08_publish", "candidate_unreadable", str(exc)) from exc
    if longest < 260:
        return

    # Measure the actual interpreter and path convention, not registry
    # settings. Keep the trial private and below the component name limit.
    try:
        with tempfile.TemporaryDirectory(prefix=".p", dir=staging.parent) as directory:
            parent = Path(directory)
            remaining = longest - units(parent) - 1
            while remaining > 240:
                parent = parent / ("p" * 120)
                parent.mkdir()
                remaining -= 121
            probe = parent / ("p" * max(1, remaining))
            probe.write_bytes(b"1")
            if probe.read_bytes() != b"1":
                raise OSError("Path probe readback failed")
    except OSError as exc:
        raise QaBuildError("08_publish", "output_path_unusable",
                           f"Cannot use a Windows publication path of {longest} UTF-16 units: {public}",
                           {"path": str(public), "utf16Units": longest, "error": str(exc)}) from exc


def _install_qa(staging: Path, out: Path, original: os.stat_result | None) -> None:
    _check_published_paths(staging, out)
    current = _qa_output_identity(out)
    if ((original is None) != (current is None)
            or (original is not None and current is not None and not os.path.samestat(original, current))):
        raise QaBuildError("08_publish", "output_changed", f"Output changed during the build: {out}")
    backup = staging.parent / "previous"
    try:
        install_staged_directory(staging, out, backup)
    except OSError as exc:
        if backup.is_dir():
            raise QaBuildError("08_publish", "restore_failed", f"Previous QA output retained at {backup}",
                               {"previous": str(backup), "output": str(out), "error": str(exc)}) from exc
        raise QaBuildError("08_publish", "install_failed", str(exc)) from exc
    if original is not None:
        shutil.rmtree(backup, ignore_errors=True)


def _parse_builder_json(stdout: str, stderr: str) -> dict[str, Any] | None:
    for text in (stdout, stderr):
        raw = text.strip()
        if not raw:
            continue
        try:
            parsed = json.loads(raw)
        except ValueError:
            continue
        if isinstance(parsed, dict):
            return parsed
    return None


def _collect_check_diagnostics(
    check_payload: dict[str, Any] | None,
    rc: int,
    stdout: str,
    stderr: str,
) -> list[dict[str, Any]]:
    diagnostics: list[dict[str, Any]] = []
    if isinstance(check_payload, dict):
        raw_diags = check_payload.get("diagnostics")
        if isinstance(raw_diags, list):
            for item in raw_diags:
                if isinstance(item, dict):
                    diagnostics.append({"source": "check", **item})
        elif check_payload.get("ok") is False:
            diagnostics.append({
                "source": "check",
                "severity": "error",
                "category": check_payload.get("stage", "check"),
                "code": check_payload.get("code", "check_failed"),
                "message": check_payload.get("message", "nova_build check failed"),
            })
    elif rc != 0:
        diagnostics.append({
            "source": "check",
            "severity": "error",
            "category": "check",
            "code": "check_unparseable_output",
            "message": (stderr.strip() or stdout.strip() or f"nova_build check exited with {rc}")[-1000:],
        })
    return diagnostics


def _collect_vfx_diagnostics(
    vfx_payload: dict[str, Any] | None,
    rc: int,
    stdout: str,
    stderr: str,
) -> list[dict[str, Any]]:
    diagnostics: list[dict[str, Any]] = []
    if isinstance(vfx_payload, dict):
        effects = vfx_payload.get("effects")
        if isinstance(effects, list):
            for eff in effects:
                if not isinstance(eff, dict):
                    continue
                eff_path = eff.get("path")
                for sev, field in (("error", "errors"), ("warning", "warnings")):
                    entries = eff.get(field)
                    if not isinstance(entries, list):
                        continue
                    for item in entries:
                        if isinstance(item, dict):
                            diagnostics.append({
                                "source": "vfx-preflight",
                                "severity": sev,
                                "category": "vfx",
                                "file": eff_path,
                                **item,
                            })
                        elif isinstance(item, str):
                            diagnostics.append({
                                "source": "vfx-preflight",
                                "severity": sev,
                                "category": "vfx",
                                "file": eff_path,
                                "code": "vfx_preflight_issue",
                                "message": item,
                            })
        if vfx_payload.get("ok") is False and not any(d.get("severity") == "error" for d in diagnostics):
            diagnostics.append({
                "source": "vfx-preflight",
                "severity": "error",
                "category": vfx_payload.get("stage", "vfx"),
                "code": vfx_payload.get("code", "vfx_preflight_failed"),
                "message": vfx_payload.get("message", "nova_build vfx-preflight failed"),
            })
    elif rc != 0:
        diagnostics.append({
            "source": "vfx-preflight",
            "severity": "error",
            "category": "vfx",
            "code": "vfx_preflight_unparseable_output",
            "message": (stderr.strip() or stdout.strip() or f"nova_build vfx-preflight exited with {rc}")[-1000:],
        })
    return diagnostics


def _run_project_locale_audit(
    project: Path,
    check_diags: list[dict[str, Any]],
) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    """Run structured i18n coverage & placeholder parity audit for QA preflight reports."""
    check_locale_errors = [
        d for d in check_diags
        if d.get("category") == "locales" and d.get("severity") == "error"
    ]
    check_locale_warnings = [
        d for d in check_diags
        if d.get("category") == "locales" and d.get("severity") == "warning"
    ]

    locale_parsed_tables: dict[str, tuple[str, dict[str, dict[str, Any]]]] = {}
    parse_errors: list[dict[str, Any]] = []
    validated_deps: dict[str, Path] = {}
    audit_base: str | None = None

    cfg_path = project / "nova.project.json"
    if cfg_path.is_file() and not cfg_path.is_symlink():
        try:
            project_cfg = json.loads(cfg_path.read_text(encoding="utf-8-sig"))
        except (OSError, ValueError):
            project_cfg = None

        if isinstance(project_cfg, dict):
            req_files = project_cfg.get("requiredProjectFiles")
            if isinstance(req_files, list):
                for rel in req_files:
                    if not isinstance(rel, str) or not rel.strip():
                        continue
                    try:
                        resolved = safe_join(project, rel)
                    except PathTraversalError:
                        continue
                    if resolved.is_file() and not resolved.is_symlink():
                        validated_deps[rel] = resolved

            r2d_raw = project_cfg.get("runtime2d")
            if not isinstance(r2d_raw, dict):
                r2d_raw = {}

            loc_cfg = project_cfg.get("locales")
            locale_files: dict[str, str] = {}
            if isinstance(loc_cfg, dict):
                for tag, loc_rel in loc_cfg.items():
                    if isinstance(tag, str) and isinstance(loc_rel, str):
                        locale_files[tag] = loc_rel
                for tag in FIXED_LOCALES.values():
                    if tag not in locale_files:
                        matches = [
                            p for p in validated_deps
                            if p.rsplit("/", 1)[-1].lower() == tag.lower() + ".csv"
                        ]
                        if len(matches) == 1:
                            locale_files[tag] = matches[0]

            for tag, loc_rel in sorted(locale_files.items()):
                if loc_rel not in validated_deps:
                    continue
                try:
                    entries = parse_locale_csv(validated_deps[loc_rel].read_bytes())
                except (OSError, ValueError) as exc:
                    parse_errors.append({
                        "locale": tag,
                        "file": loc_rel,
                        "message": str(exc),
                    })
                    continue
                locale_parsed_tables[tag] = (loc_rel, entries)

            graph_rel = r2d_raw.get("localeFallbackGraphJson")
            if isinstance(graph_rel, str) and graph_rel in validated_deps:
                try:
                    graph_obj = json.loads(validated_deps[graph_rel].read_text(encoding="utf-8-sig"))
                except (OSError, ValueError):
                    graph_obj = None
                if isinstance(graph_obj, dict):
                    cand_default = graph_obj.get("defaultLocale")
                    if isinstance(cand_default, str) and cand_default in locale_parsed_tables:
                        audit_base = cand_default
            if audit_base is None:
                cand_initial = r2d_raw.get("initialLocale")
                if isinstance(cand_initial, str) and cand_initial in locale_parsed_tables:
                    audit_base = cand_initial

    locales_summary: dict[str, dict[str, Any]] = {}
    placeholder_errors: list[dict[str, Any]] = []
    missing_key_warnings: list[dict[str, Any]] = []
    base_locale: str | None = None
    base_key_count = 0
    audited = False

    if locale_parsed_tables:
        source_texts: dict[str, str] = {}
        for dep_rel, dep_path in sorted(validated_deps.items()):
            if dep_rel.lower().endswith((".rml", ".das")) and dep_path.is_file():
                try:
                    source_texts[dep_rel] = dep_path.read_text(encoding="utf-8", errors="replace")
                except OSError:
                    pass

        audit_res = audit_locale_tables(
            {tag: entries for tag, (_, entries) in locale_parsed_tables.items()},
            base_locale=audit_base,
            source_files=source_texts,
        )
        audited = True
        base_locale = audit_res["baseLocale"]
        base_key_count = audit_res["baseKeyCount"]

        for tag, stats in sorted(audit_res["locales"].items()):
            loc_rel, entries = locale_parsed_tables[tag]
            locales_summary[tag] = {
                "file": loc_rel,
                **stats,
            }
            if stats["missingKeys"]:
                sample = ", ".join(stats["missingKeys"][:5])
                suffix = f" (+{len(stats['missingKeys']) - 5} more)" if len(stats["missingKeys"]) > 5 else ""
                missing_key_warnings.append({
                    "kind": "missing_keys",
                    "code": "locale_missing_keys",
                    "locale": tag,
                    "file": loc_rel,
                    "line": 1,
                    "keys": list(stats["missingKeys"]),
                    "count": len(stats["missingKeys"]),
                    "message": (
                        f"Locale '{tag}' is missing {len(stats['missingKeys'])} key(s) "
                        f"from base '{base_locale}': {sample}{suffix}"
                    ),
                })
            for empty_key in stats["emptyKeys"]:
                missing_key_warnings.append({
                    "kind": "empty_translation",
                    "code": "locale_empty_translation",
                    "locale": tag,
                    "file": loc_rel,
                    "line": entries[empty_key].get("line") or 1,
                    "key": empty_key,
                    "message": f"Locale '{tag}' key '{empty_key}' has an empty translation",
                })

        for issue in audit_res["placeholderIssues"]:
            tag = issue["locale"]
            loc_rel = locale_parsed_tables[tag][0]
            diag_code = (
                "locale_malformed_placeholder"
                if issue["kind"] == "malformed_placeholder"
                else "locale_placeholder_mismatch"
            )
            placeholder_errors.append({
                "locale": tag,
                "key": issue["key"],
                "file": loc_rel,
                "line": issue.get("line") or 1,
                "kind": issue["kind"],
                "code": diag_code,
                "missing": list(issue.get("missing", [])),
                "extra": list(issue.get("extra", [])),
                "typeMismatches": dict(issue.get("typeMismatches", {})),
                "syntaxErrors": list(issue.get("syntaxErrors", [])),
                "message": issue["message"],
            })

        for ref in audit_res["missingReferencedKeys"]:
            missing_key_warnings.append({
                "kind": "missing_referenced_key",
                "code": "locale_missing_referenced_key",
                "key": ref["key"],
                "file": ref["file"],
                "line": ref["line"],
                "refKind": ref["kind"],
                "message": f"Referenced locale key '{ref['key']}' ({ref['kind']}) is not defined in any locale table",
            })

    # Merge any placeholder errors or coverage warnings reported by `nova_build check`
    # that were not already captured by the direct table audit (e.g., keys missing in base).
    seen_ph_keys = {
        (e["code"], e.get("file"), e.get("line"), e.get("message"))
        for e in placeholder_errors
    }
    for diag in check_locale_errors:
        code = diag.get("code")
        if code in ("locale_placeholder_mismatch", "locale_malformed_placeholder"):
            sig = (code, diag.get("file"), diag.get("line") or 1, diag.get("message"))
            if sig not in seen_ph_keys:
                seen_ph_keys.add(sig)
                placeholder_errors.append({
                    "locale": None,
                    "key": None,
                    "file": diag.get("file"),
                    "line": diag.get("line") or 1,
                    "kind": "malformed_placeholder" if code == "locale_malformed_placeholder" else "placeholder_mismatch",
                    "code": code,
                    "missing": [],
                    "extra": [],
                    "typeMismatches": {},
                    "syntaxErrors": [],
                    "message": diag.get("message", ""),
                })

    seen_warn_keys = {
        (w["code"], w.get("file"), w.get("line"))
        for w in missing_key_warnings
    }
    for diag in check_locale_warnings:
        code = diag.get("code")
        if code in ("locale_missing_keys", "locale_empty_translation", "locale_missing_referenced_key"):
            sig = (code, diag.get("file"), diag.get("line") or 1)
            if sig not in seen_warn_keys:
                seen_warn_keys.add(sig)
                missing_key_warnings.append({
                    "kind": code.removeprefix("locale_"),
                    "code": code,
                    "file": diag.get("file"),
                    "line": diag.get("line") or 1,
                    "message": diag.get("message", ""),
                })

    # Emit extra diagnostics only for placeholder parity failures not already present in check_diags.
    existing_error_sigs = {
        (d.get("code"), d.get("file"), d.get("line") or 1, d.get("message"))
        for d in check_locale_errors
    }
    extra_diags: list[dict[str, Any]] = []
    for err in placeholder_errors:
        sig = (err["code"], err.get("file"), err.get("line") or 1, err.get("message"))
        if sig not in existing_error_sigs:
            existing_error_sigs.add(sig)
            extra_diags.append({
                "source": "locale-audit",
                "severity": "error",
                "category": "locales",
                "code": err["code"],
                "file": err.get("file"),
                "line": err.get("line") or 1,
                "message": err["message"],
            })

    total_locale_errors = len(check_locale_errors) + len(extra_diags)
    locale_ok = (
        len(placeholder_errors) == 0
        and len(parse_errors) == 0
        and total_locale_errors == 0
    )

    summary: dict[str, Any] = {
        "ok": locale_ok,
        "audited": audited,
        "baseLocale": base_locale,
        "baseKeyCount": base_key_count,
        "localeCount": len(locales_summary),
        "locales": locales_summary,
        "placeholderErrorCount": len(placeholder_errors),
        "placeholderErrors": placeholder_errors,
        "missingKeyWarningCount": len(missing_key_warnings),
        "missingKeyWarnings": missing_key_warnings,
        "parseErrorCount": len(parse_errors),
        "parseErrors": parse_errors,
        "errorCount": total_locale_errors,
        "warningCount": len(missing_key_warnings),
    }
    return summary, extra_diags


def run_project_preflight(
    *,
    project_dir: Path,
    tier: int = 0,
    runner: Path | None = None,
    effect_compiler: Path | None = None,
    out_dir: Path | None = None,
    timeout: int = 120,
) -> tuple[int, dict[str, Any]]:
    """Invoke nova_builder's fast `check` and `vfx-preflight` on an external project directory.

    Surfaces structured pass/fail diagnostics for manifest, asset paths, scripts, locales, and
    Schema-2 VFX before runtime QA execution. All subprocess invocations are strictly parameterized.
    """
    if tier not in (0, 1, 2, 3):
        raise QaBuildError(
            "00_preflight",
            "invalid_vfx_tier",
            f"VFX preflight tier must be 0..3, got {tier!r}",
            {"tier": tier},
        )
    project = project_dir.resolve()
    if not project.is_dir():
        raise QaBuildError(
            "00_preflight",
            "missing_project_dir",
            f"Project directory does not exist: {project}",
            {"project": str(project)},
        )

    out_path: Path | None = None
    if out_dir is not None:
        requested = Path(os.path.abspath(out_dir))
        out_path = requested.parent.resolve() / requested.name
        if _qa_paths_overlap(out_path, REPO_ROOT):
            raise QaBuildError("00_preflight", "in_repo_output", "output directory must be outside repository")

    check_argv = [
        sys.executable, "-B", str(BUILDER_CLI), "check",
        "--project", str(project),
        "--json",
    ]
    if runner is not None:
        check_argv.extend(["--runner", str(runner)])
    if effect_compiler is not None:
        check_argv.extend(["--effect-compiler", str(effect_compiler)])

    vfx_argv = [
        sys.executable, "-B", str(BUILDER_CLI), "vfx-preflight",
        "--project", str(project),
        "--tier", str(tier),
        "--json",
    ]
    if effect_compiler is not None:
        vfx_argv.extend(["--effect-compiler", str(effect_compiler)])

    with tempfile.TemporaryDirectory(prefix="nova_qa_preflight_") as tmp_str:
        env = build_toolchain_env(Path(tmp_str).resolve())
        check_rc, check_out, check_err = run_argv(check_argv, cwd=REPO_ROOT, env=env, timeout=timeout)
        vfx_rc, vfx_out, vfx_err = run_argv(vfx_argv, cwd=REPO_ROOT, env=env, timeout=timeout)

    check_payload = _parse_builder_json(check_out, check_err)
    vfx_payload = _parse_builder_json(vfx_out, vfx_err)

    check_ok = check_rc == 0 and isinstance(check_payload, dict) and check_payload.get("ok") is True
    vfx_ok = vfx_rc == 0 and isinstance(vfx_payload, dict) and vfx_payload.get("ok") is True

    check_diags = _collect_check_diagnostics(check_payload, check_rc, check_out, check_err)
    vfx_diags = _collect_vfx_diagnostics(vfx_payload, vfx_rc, vfx_out, vfx_err)
    locale_audit, extra_locale_diags = _run_project_locale_audit(project, check_diags)
    locale_ok = bool(locale_audit["ok"])

    check_errors = (
        int(check_payload.get("errorCount", 0))
        if isinstance(check_payload, dict) and isinstance(check_payload.get("errorCount"), int)
        else sum(1 for d in check_diags if d.get("severity") == "error")
    )
    if not check_ok and check_errors == 0:
        check_errors = 1
    check_warnings = (
        int(check_payload.get("warningCount", 0))
        if isinstance(check_payload, dict) and isinstance(check_payload.get("warningCount"), int)
        else sum(1 for d in check_diags if d.get("severity") == "warning")
    )

    vfx_errors = (
        int(vfx_payload.get("errorCount", 0))
        if isinstance(vfx_payload, dict) and isinstance(vfx_payload.get("errorCount"), int)
        else sum(1 for d in vfx_diags if d.get("severity") == "error")
    )
    if not vfx_ok and vfx_errors == 0:
        vfx_errors = 1
    vfx_warnings = (
        int(vfx_payload.get("warningCount", 0))
        if isinstance(vfx_payload, dict) and isinstance(vfx_payload.get("warningCount"), int)
        else sum(1 for d in vfx_diags if d.get("severity") == "warning")
    )

    extra_locale_errors = sum(1 for d in extra_locale_diags if d.get("severity") == "error")
    extra_locale_warnings = sum(1 for d in extra_locale_diags if d.get("severity") == "warning")

    failed_stages: list[str] = []
    if not check_ok:
        failed_stages.append("check")
    if not vfx_ok:
        failed_stages.append("vfx-preflight")
    if not locale_ok:
        failed_stages.append("locale-audit")

    overall_ok = check_ok and vfx_ok and locale_ok
    report: dict[str, Any] = {
        "ok": overall_ok,
        "mode": "preflight",
        "step": "00_preflight",
        "project": str(project),
        "tier": tier,
        "errorCount": check_errors + vfx_errors + extra_locale_errors,
        "warningCount": check_warnings + vfx_warnings + extra_locale_warnings,
        "failedStages": failed_stages,
        "localeAudit": locale_audit,
        "checks": {
            "projectCheck": {
                "ok": check_ok,
                "exitCode": check_rc,
                "errorCount": check_errors,
                "warningCount": check_warnings,
                "checks": check_payload.get("checks", {}) if isinstance(check_payload, dict) else {},
                "diagnostics": check_diags,
            },
            "vfxPreflight": {
                "ok": vfx_ok,
                "exitCode": vfx_rc,
                "analyzer": vfx_payload.get("analyzer") if isinstance(vfx_payload, dict) else None,
                "tier": vfx_payload.get("tier", tier) if isinstance(vfx_payload, dict) else tier,
                "tierName": vfx_payload.get("tierName") if isinstance(vfx_payload, dict) else None,
                "effectCount": vfx_payload.get("effectCount", 0) if isinstance(vfx_payload, dict) else 0,
                "passedCount": vfx_payload.get("passedCount", 0) if isinstance(vfx_payload, dict) else 0,
                "failedCount": vfx_payload.get("failedCount", 0) if isinstance(vfx_payload, dict) else 0,
                "errorCount": vfx_errors,
                "warningCount": vfx_warnings,
                "totals": vfx_payload.get("totals", {}) if isinstance(vfx_payload, dict) else {},
                "effects": vfx_payload.get("effects", []) if isinstance(vfx_payload, dict) else [],
                "diagnostics": vfx_diags,
            },
            "localeAudit": locale_audit,
        },
        "diagnostics": [*check_diags, *vfx_diags, *extra_locale_diags],
    }

    if out_path is not None:
        out_path.mkdir(parents=True, exist_ok=True)
        report_file = out_path / "preflight_report.json"
        report["reportPath"] = str(report_file)
        report_file.write_text(
            json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n",
            encoding="utf-8",
            newline="\n",
        )

    if overall_ok:
        return 0, report
    if check_rc == 2 or vfx_rc == 2 or check_payload is None or vfx_payload is None:
        return 2, report
    return 1, report


def run_headless_build(
    *,
    project_dir: Path,
    out_dir: Path,
    targets: tuple[str, ...] = ("wasm",),
    export_target: str = "web",
    export_profile: str = "release-2d-web-static",
    backend: str | None = None,
    cook_profile: str | None = None,
    fail_cook: bool = False,
    fail_export_stage: str | None = None,
    run_preflight: bool = False,
    vfx_tier: int = 0,
    effect_compiler: Path | None = None,
) -> dict[str, Any]:
    """Run clean local QA-01 build pipeline with a private candidate and rollback on install failure.

    If ANY step (asset cook, project export/validate, headless runner build, or link/import audit)
    fails, QaBuildError is raised and out_dir is NOT published.
    """
    # Validate the runner list independently of the package's graphics target.
    if "native" in targets:
        raise QaBuildError("00_preflight", "retired_target_adr0021",
                           "Legacy native runner retired under ADR-0021. Use --targets wasm.",
                           {"targets": list(targets)})
    if not targets:
        raise QaBuildError("00_preflight", "empty_targets", "At least one headless runner is required")
    for abi in targets:
        if abi != "wasm":
            raise QaBuildError("00_preflight", "unsupported_target", f"Unsupported runner target: {abi}")
    if len(set(targets)) != len(targets):
        raise QaBuildError("00_preflight", "duplicate_target", "Runner targets must be unique",
                           {"targets": list(targets)})

    project = project_dir.resolve()
    # Resolve the parent only. Never follow an output link and replace its target.
    requested = Path(os.path.abspath(out_dir))
    out = requested.parent.resolve() / requested.name
    if _qa_paths_overlap(out, REPO_ROOT):
        raise QaBuildError("00_preflight", "in_repo_output", "output directory must be outside repository")
    if _qa_paths_overlap(out, project):
        raise QaBuildError("00_preflight", "project_overlap", "output and project directories must be disjoint")
    caps, cook_profile = _resolve_export(project, export_target, export_profile, backend, cook_profile)
    original = _qa_output_identity(out)

    # Keep nested baker paths short on Windows. Only this invocation owns work.
    out.parent.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=".q", dir=out.parent))
    staging = work / "new"
    logs_dir = staging / "logs"

    def logged(
        step: str,
        argv: list[str],
        cwd: Path,
        *,
        extra_env: dict[str, str | None] | None = None,
    ) -> tuple[int, str, str]:
        step_env = env
        if extra_env:
            step_env = dict(env)
            for key, value in extra_env.items():
                if value is None:
                    step_env.pop(key, None)
                else:
                    step_env[key] = value
        rc, stdout, stderr = run_argv(argv, cwd=cwd, env=step_env, timeout=360)
        (logs_dir / f"{step}.log").write_text(
            f"argv: {json.dumps(argv)}\nexit: {rc}\n--- stdout ---\n{stdout}\n--- stderr ---\n{stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        return rc, stdout, stderr

    try:
        logs_dir.mkdir(parents=True)
        env = build_toolchain_env(staging / "tmp")
        (staging / "tmp").mkdir(exist_ok=True)
        preflight_report: dict[str, Any] | None = None
        if run_preflight:
            pf_rc, preflight_report = run_project_preflight(
                project_dir=project,
                tier=vfx_tier,
                effect_compiler=effect_compiler,
            )
            (logs_dir / "00_project_preflight.log").write_text(
                json.dumps(preflight_report, indent=2, sort_keys=True, ensure_ascii=False) + "\n",
                encoding="utf-8",
                newline="\n",
            )
            if pf_rc != 0 or not preflight_report.get("ok"):
                raise QaBuildError(
                    "00_preflight",
                    "project_preflight_failed",
                    "Project preflight (nova_build check + vfx-preflight) failed",
                    preflight_report,
                )
        # Step 1: Cook assets via tools/asset_baker/baker.py.
        assets_src = project / "assets_src"
        if not assets_src.is_dir():
            raise QaBuildError("01_asset_cook", "missing_assets_src", f"missing {assets_src}")
        cooked_dir = staging / "cooked_assets"
        cache_dir = staging / "baker_cache"
        cook_argv = [
            sys.executable, "-B", str(BAKER_CLI), "cook", str(assets_src),
            "--output", str(cooked_dir),
            "--cache", str(cache_dir),
            "--profile", cook_profile,
        ]
        cook_env = {"NOVA_BAKER_TEST_FAIL_LAST": "1" if fail_cook else None}
        rc, out_txt, err_txt = logged("01_asset_cook", cook_argv, REPO_ROOT, extra_env=cook_env)
        if rc != 0:
            raise QaBuildError(
                "01_asset_cook",
                "asset_cook_failed",
                "tools/asset_baker/baker.py returned non-zero",
                {"exitCode": rc, "stderr": err_txt.strip()[-1000:], "stdout": out_txt.strip()[-1000:]},
            )
        cook_report = json.loads(out_txt.strip().splitlines()[-1])
        try:
            verify_cooked_bundle_dir(cooked_dir, expected_profile=cook_profile, expected_tree=cook_report["tree"])
        except BakerBridgeError as exc:
            raise QaBuildError("01_asset_cook", exc.code, exc.message, exc.details) from exc

        # Step 2: Export & validate package via tools/project_builder/nova_build.py.
        export_dir = staging / "e"
        exp_argv = [
            sys.executable, "-B", str(BUILDER_CLI), "export",
            "--project", str(project),
            "--target", export_target,
            "--backend", caps["gpuBackend"],
            "--profile", export_profile,
            "--out", str(export_dir),
        ]
        if export_target == "web" and export_profile == "release-2d-web-static":
            exp_argv.extend(["--web-script-profile", "nano-aot"])
        if fail_export_stage:
            exp_argv.extend(["--fail-at-stage", fail_export_stage])
        rc, out_txt, err_txt = logged("02_project_export", exp_argv, REPO_ROOT)
        if rc != 0:
            raise QaBuildError(
                "02_project_export",
                "project_export_failed",
                "tools/project_builder/nova_build.py export returned non-zero",
                {"exitCode": rc, "stderr": err_txt.strip()[-1000:]},
            )
        export_report = json.loads(out_txt)
        manifest_path = export_dir / "build-manifest.json"

        val_argv = [
            sys.executable, "-B", str(BUILDER_CLI), "validate",
            "--manifest", str(manifest_path),
            "--strict-licenses",
        ]
        rc, out_txt, err_txt = logged("03_project_validate", val_argv, REPO_ROOT)
        if rc != 0:
            raise QaBuildError(
                "03_project_validate",
                "manifest_validate_failed",
                "build-manifest.json failed validation",
                {"exitCode": rc, "stderr": err_txt.strip()[-1000:], "stdout": out_txt.strip()[-1000:]},
            )
        validate_report = json.loads(out_txt)
        if validate_report.get("ok") is not True:
            raise QaBuildError("03_project_validate", "manifest_validate_failed", "Missing validation success")
        manifest_data = json.loads(manifest_path.read_text(encoding="utf-8"))
        _check_export_identity(manifest_data, export_report, caps)

        shader_audit = audit_exported_shaders(export_dir, caps, manifest=manifest_data)
        (logs_dir / "03_shader_audit.log").write_text(
            json.dumps(shader_audit, indent=2, sort_keys=True, ensure_ascii=False) + "\n",
            encoding="utf-8",
            newline="\n",
        )
        if not shader_audit["ok"]:
            first_err = shader_audit["errors"][0]["message"] if shader_audit["errors"] else "shader audit failed"
            raise QaBuildError(
                "03_shader_audit",
                "shader_package_invalid",
                f"Exported shader package validation failed ({len(shader_audit['errors'])} error(s)): {first_err}",
                {"shaderAudit": shader_audit},
            )

        export_dir.rename(staging / "exported_package")

        # Step 3: Build headless nova_qa_runner & nova_qa_purity_probe for requested targets + link/import audit.
        runner_results: dict[str, Any] = {}
        for abi in targets:
            bdir = staging / f"runner_{abi}"
            cfg_argv = ["cmake", "-G", "Ninja", "-S", str(AUTHORING_CMAKE_DIR), "-B", str(bdir),
                        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
            tc_root_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
            tc_em_cmake = (
                Path(tc_root_raw) / "emsdk" / "install" / "emscripten" / "cmake" / "Modules" / "Platform" / "Emscripten.cmake"
                if tc_root_raw else None
            )
            if tc_em_cmake is not None and tc_em_cmake.is_file():
                cfg_argv.append(f"-DCMAKE_TOOLCHAIN_FILE={tc_em_cmake.as_posix()}")
            elif EM_TOOLCHAIN.is_file():
                cfg_argv.append(f"-DCMAKE_TOOLCHAIN_FILE={EM_TOOLCHAIN.as_posix()}")
            else:
                cfg_argv = ["emcmake", *cfg_argv]

            rc, out_txt, err_txt = logged(f"04_cmake_cfg_{abi}", cfg_argv, staging)
            if rc != 0:
                raise QaBuildError(f"04_cmake_cfg_{abi}", "cmake_configure_failed",
                                   f"cmake configure failed for {abi}", {"stderr": (err_txt + out_txt)[-1500:]})

            build_argv = [
                "cmake", "--build", str(bdir),
                "--target", "nova_qa_runner", "nova_qa_purity_probe",
                "--parallel", "6",
            ]
            rc, out_txt, err_txt = logged(f"05_cmake_build_{abi}", build_argv, staging)
            if rc != 0:
                raise QaBuildError(f"05_cmake_build_{abi}", "cmake_build_failed",
                                   f"cmake build failed for {abi}", {"stderr": (err_txt + out_txt)[-1500:]})

            runner_bin = bdir / "bin" / "nova_qa_runner.js"
            purity_bin = bdir / "bin" / "nova_qa_purity_probe.js"
            map_audit = audit_link_map(bdir / "nova_qa_runner.map")
            if not map_audit["ok"]:
                raise QaBuildError(
                    f"06_link_audit_{abi}",
                    "forbidden_graphics_link",
                    f"nova_qa_runner linked forbidden libraries: {map_audit['forbiddenMatches']}",
                    map_audit,
                )

            imp_audit = audit_wasm_imports(bdir / "bin" / "nova_qa_runner.wasm", cwd=staging, env=env)
            if not imp_audit["ok"]:
                raise QaBuildError(
                    "06_wasm_import_audit",
                    "unexpected_wasm_imports",
                    f"wasm nova_qa_runner imports violated allowlist: {imp_audit}",
                    imp_audit,
                )
            purity_rc, purity_out, purity_err = logged("07_purity_wasm", ["node", str(purity_bin)], staging)

            if purity_rc != 0 or "NOVA_QA_PURITY ok leaks=0" not in purity_out:
                raise QaBuildError(
                    f"07_purity_{abi}",
                    "purity_probe_failed",
                    f"purity probe failed on {abi}",
                    {"exitCode": purity_rc, "stdout": purity_out, "stderr": purity_err},
                )

            # Copy final runnable artifacts to a clean published bin/<abi>/ directory inside staging.
            pub_bin_dir = staging / "bin" / abi
            pub_bin_dir.mkdir(parents=True, exist_ok=True)
            shutil.copy2(runner_bin, pub_bin_dir / runner_bin.name)
            shutil.copy2(purity_bin, pub_bin_dir / purity_bin.name)
            shutil.copy2(bdir / "nova_qa_runner.map", pub_bin_dir / "nova_qa_runner.map")
            shutil.copy2(bdir / "bin" / "nova_qa_runner.wasm", pub_bin_dir / "nova_qa_runner.wasm")
            shutil.copy2(bdir / "bin" / "nova_qa_purity_probe.wasm", pub_bin_dir / "nova_qa_purity_probe.wasm")

            # Only the parent has been resolved. A previous publication may
            # contain aliases that will disappear when we install the candidate.
            published_bin = out / "bin" / abi
            runner_results[abi] = {
                "runnerPath": str(published_bin / runner_bin.name),
                "purityPath": str(published_bin / purity_bin.name),
                "linkMapAudit": {**map_audit, "mapPath": str(published_bin / "nova_qa_runner.map")},
                "importAudit": imp_audit,
                "purityOutput": purity_out.strip(),
            }

        proj_cfg = json.loads((project / "nova.project.json").read_text(encoding="utf-8"))
        summary = {
            "ok": True,
            "projectName": proj_cfg.get("projectName", project.name),
            "buildIdentity": proj_cfg.get("buildIdentity", export_report.get("buildId", "unknown")),
            "cookReport": cook_report,
            "exportReport": {
                "target": export_target,
                "profile": export_profile,
                "backend": caps["gpuBackend"],
                "abis": caps["abis"],
                "cookProfile": cook_profile,
                "stagesCompleted": export_report.get("stagesCompleted"),
                "buildId": export_report.get("buildId"),
            },
            "validateReport": {"ok": validate_report.get("ok"), "warningCount": len(validate_report.get("warnings", []))},
            "shaderAudit": shader_audit,
            "runners": runner_results,
            "publishedDir": str(out),
        }
        if preflight_report is not None:
            summary["preflightReport"] = preflight_report
        (staging / "qa-build-manifest.json").write_text(
            json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n"
        )

        _install_qa(staging, out, original)
        return summary
    finally:
        # Never recursively discard work. It can hold the only previous copy.
        if staging.is_dir():
            shutil.rmtree(staging, ignore_errors=True)
        with suppress(OSError):
            work.rmdir()
