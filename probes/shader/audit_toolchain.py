"""Audit the M0 P0-4 / SH-01 shader & Vulkan/WebGL2 toolchain environment.

Probes required and optional shader compilation, validation, Vulkan runtime/SDK,
and local WebGL2 browser capabilities using Python 3.11+ standard library only.
Writes structured JSON and raw logs into a caller-specified directory outside
the repository (never writing into the repository by default).
"""

from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
from dataclasses import dataclass
import datetime
import hashlib
import html
import importlib.util
import json
import math
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import tempfile
from typing import Any, Callable

REPO_ROOT = Path(__file__).resolve().parents[2]
REQUIRED_TOOLS = ("slangc", "spirv-cross", "spirv-val")
OPTIONAL_TOOLS = ("glslangValidator", "glslc")
VALIDATION_LAYER_NAME = "VK_LAYER_KHRONOS_validation"
REQUIRED_ITEMS = (*REQUIRED_TOOLS, VALIDATION_LAYER_NAME)

DEFAULT_COMMAND_TIMEOUT_S = 20
TOOL_VERSION_TIMEOUT_S = 15
VULKANINFO_TIMEOUT_S = 25
BROWSER_PROBE_TIMEOUT_S = 25
OFF_PATH_PROBE_TIMEOUT_S = 10
MAX_MANIFEST_JSON_BYTES = 1024 * 1024

REPARSE_LINK_TAGS = frozenset(
    (
        getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
        getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
    )
)

TOOL_VERSION_ARGS: dict[str, tuple[tuple[str, ...], ...]] = {
    "slangc": (("-v",), ("--version",), ("-version",)),
    "spirv-cross": (("--version",),),
    "spirv-val": (("--version",),),
    "glslangValidator": (("--version",), ("-v",)),
    "glslc": (("--version",),),
}

DEFAULT_BROWSER_CANDIDATES: dict[str, tuple[str, ...]] = {
    "chrome": (
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
    ),
    "msedge": (
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
    ),
}


@dataclass(frozen=True)
class CommandResult:
    returncode: int
    stdout: str
    stderr: str


WhichFn = Callable[[str], str | None]
RunCmdFn = Callable[[list[str], int], CommandResult]


def _reject_duplicate_json_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"Invalid non-finite JSON constant: {token!r}")


def _parse_strict_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"Invalid non-finite JSON float: {token!r}")
    return value


def loads_strict_json(text: str) -> Any:
    if not isinstance(text, str):
        raise ValueError("JSON payload must be a string")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_parse_strict_float,
    )


def dumps_strict_json(data: Any) -> str:
    return (
        json.dumps(
            data,
            indent=2,
            ensure_ascii=False,
            allow_nan=False,
            sort_keys=True,
        )
        + "\n"
    )


def _validate_timeout(timeout: int | float) -> float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)):
        raise ValueError(f"timeout must be a positive finite number, got {timeout!r}")
    if not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_command(command: list[str] | tuple[str, ...]) -> list[str]:
    if not isinstance(command, (list, tuple)) or not command:
        raise ValueError("command must be a non-empty list or tuple of strings")
    validated: list[str] = []
    for idx, arg in enumerate(command):
        if not isinstance(arg, str) or "\x00" in arg:
            raise ValueError(f"Invalid command argument at index {idx}: {arg!r}")
        if idx == 0 and not arg.strip():
            raise ValueError("Command executable must be a non-empty string")
        validated.append(arg)
    return validated


def _is_link_or_reparse(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None:
        try:
            if is_junction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    return stat.S_ISLNK(st.st_mode) or getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS


def _lexical_abs_path(raw: str | os.PathLike[str], label: str) -> Path:
    try:
        text = os.fspath(raw)
    except TypeError as exc:
        raise ValueError(f"Invalid {label} path: {raw!r}") from exc
    if not isinstance(text, str) or not text.strip() or "\x00" in text:
        raise ValueError(f"Invalid {label} path: {raw!r}")
    if text.startswith(("\\\\", "//")):
        raise ValueError(f"UNC or device path not allowed in {label} path: {text!r}")
    candidate = Path(text).expanduser()
    if str(candidate).startswith(("\\\\", "//")):
        raise ValueError(f"UNC or device path not allowed in {label} path: {text!r}")
    if candidate.drive and not candidate.root:
        raise ValueError(f"Drive-relative path not allowed in {label} path: {text!r}")
    if ".." in candidate.parts:
        raise ValueError(f"Path traversal not allowed in {label} path: {text!r}")
    non_anchor_parts = candidate.parts[1:] if candidate.anchor else candidate.parts
    if any(":" in part for part in non_anchor_parts):
        raise ValueError(f"Alternate data stream or colon not allowed in {label} path: {text!r}")
    return Path(os.path.normpath(os.path.abspath(str(candidate))))


def _assert_no_link_ancestors(lexical: Path, label: str) -> None:
    for ancestor in reversed((lexical, *lexical.parents)):
        if ancestor == ancestor.parent:
            continue
        if _is_link_or_reparse(ancestor):
            raise ValueError(
                f"Symlink or NTFS junction not allowed in {label} path: {ancestor}"
            )


def _assert_outside_repo(lexical: Path, resolved: Path) -> None:
    repo_lexical = Path(os.path.normpath(os.path.abspath(str(REPO_ROOT))))
    repo_resolved = REPO_ROOT.resolve()
    if (
        lexical.is_relative_to(repo_lexical)
        or resolved.is_relative_to(repo_resolved)
        or lexical.is_relative_to(repo_resolved)
        or resolved.is_relative_to(repo_lexical)
    ):
        raise ValueError(
            f"Refusing to write audit output inside repository root: {lexical}"
        )
    if repo_lexical.is_relative_to(lexical) or repo_resolved.is_relative_to(resolved):
        raise ValueError(
            f"Refusing to use repository ancestor as audit output directory: {lexical}"
        )


def _validate_existing_output_dir(out_dir: str | os.PathLike[str]) -> tuple[Path, Path]:
    lexical = _lexical_abs_path(out_dir, "output")
    _assert_no_link_ancestors(lexical, "output")
    try:
        st = os.lstat(lexical)
    except OSError as exc:
        raise ValueError(f"Output directory does not exist or is unreadable: {lexical}") from exc
    if _is_link_or_reparse(lexical):
        raise ValueError(f"Symlink or NTFS junction not allowed in output path: {lexical}")
    if not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"Output path is not a directory: {lexical}")
    resolved = lexical.resolve(strict=True)
    _assert_outside_repo(lexical, resolved)
    return lexical, resolved


def _write_contained_bytes(out_dir: Path, resolved_out: Path, filename: str, data: bytes) -> Path:
    if (
        not isinstance(filename, str)
        or not filename
        or filename in (".", "..")
        or "/" in filename
        or "\\" in filename
        or ":" in filename
        or "\x00" in filename
        or Path(filename).name != filename
    ):
        raise ValueError(f"Invalid artifact filename: {filename!r}")
    target = out_dir / filename
    if _is_link_or_reparse(target):
        raise ValueError(f"Symlink or NTFS junction not allowed for artifact: {target}")
    try:
        st = os.lstat(target)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISREG(st.st_mode):
        raise ValueError(f"Artifact path exists and is not a regular file: {target}")
    resolved_target = target.resolve(strict=False)
    if not resolved_target.is_relative_to(resolved_out):
        raise ValueError(f"Artifact path escapes output directory: {target}")
    target.write_bytes(data)
    return target


def default_run_cmd(command: list[str], timeout: int = DEFAULT_COMMAND_TIMEOUT_S) -> CommandResult:
    validated_cmd = _validate_command(command)
    validated_timeout = _validate_timeout(timeout)
    child_env = dict(os.environ)
    child_env["PYTHONDONTWRITEBYTECODE"] = "1"
    try:
        proc = subprocess.run(
            validated_cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            stdin=subprocess.DEVNULL,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=validated_timeout,
            check=False,
            shell=False,
            env=child_env,
        )
        return CommandResult(proc.returncode, proc.stdout, proc.stderr)
    except FileNotFoundError as exc:
        return CommandResult(127, "", str(exc))
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout if isinstance(exc.stdout, str) else ""
        err = exc.stderr if isinstance(exc.stderr, str) else ""
        return CommandResult(124, out, f"Timed out after {validated_timeout:g}s. {err}".strip())
    except OSError as exc:
        return CommandResult(126, "", str(exc))


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def first_meaningful_line(text: str) -> str | None:
    for line in text.splitlines():
        stripped = line.strip()
        if stripped:
            return stripped
    return None


def log_command(log_lines: list[str], command: list[str], result: CommandResult) -> None:
    log_lines.append(f"> {subprocess.list2cmdline(command)}")
    log_lines.append(f"exit={result.returncode}")
    if result.stdout.strip():
        log_lines.append(result.stdout.rstrip())
    if result.stderr.strip():
        log_lines.append(f"[stderr] {result.stderr.rstrip()}")
    log_lines.append("")


def probe_cli_tool(
    name: str,
    *,
    required: bool,
    which_fn: WhichFn,
    run_fn: RunCmdFn,
    log_lines: list[str],
) -> dict[str, Any]:
    resolved = which_fn(name)
    if not isinstance(resolved, str) or not resolved.strip() or "\x00" in resolved:
        return {
            "name": name,
            "required": required,
            "status": "Missing",
            "path": None,
            "version": None,
            "version_command": None,
            "raw_output": None,
        }

    version_text: str | None = None
    used_cmd: list[str] | None = None
    raw_output = ""
    last_rc: int | None = None
    usable = False

    for args in TOOL_VERSION_ARGS.get(name, (("--version",),)):
        cmd = [resolved, *args]
        res = run_fn(cmd, TOOL_VERSION_TIMEOUT_S)
        log_command(log_lines, cmd, res)
        last_rc = res.returncode
        combined = "\n".join(part for part in (res.stdout.strip(), res.stderr.strip()) if part)
        line = first_meaningful_line(combined)
        used_cmd = cmd
        raw_output = combined
        # Some shader CLIs (notably spirv-cross --version) print version/commit and exit 0,
        # while slangc -v may write to stderr or exit 0. Accept first clean version line on rc==0.
        if res.returncode == 0:
            usable = True
            if line:
                version_text = line
                break
        elif res.returncode not in (124, 126, 127) and line:
            usable = True
            if version_text is None:
                version_text = line

    return {
        "name": name,
        "required": required,
        "status": "Present" if usable else "Error",
        "path": resolved,
        "version": version_text or f"Unknown (exit={last_rc})",
        "version_command": used_cmd,
        "raw_output": raw_output[:2000] if raw_output else None,
    }


def _gpu_sort_key(device: dict[str, str]) -> tuple[int, str]:
    gpu_id = device.get("gpu_id", "")
    match = re.fullmatch(r"GPU(\d+)", gpu_id)
    if match:
        return (int(match.group(1)), gpu_id)
    return (10**9, gpu_id)


def parse_vulkaninfo_summary(text: str) -> dict[str, Any]:
    instance_version: str | None = None
    loader_warnings: list[str] = []
    instance_layers: list[dict[str, str]] = []
    devices: list[dict[str, str]] = []

    section: str | None = None
    current_gpu: dict[str, str] | None = None

    layer_re = re.compile(
        r"^(\S+)\s+(.+?)\s+(\d+\.\d+\.\d+)\s+version\s+(\d+)\s*$"
    )
    kv_re = re.compile(r"^\s*([A-Za-z0-9_]+)\s*=\s*(.+?)\s*$")

    for raw_line in text.splitlines():
        line = raw_line.rstrip("\r\n")
        stripped = line.strip()

        if stripped.startswith("WARNING:") or stripped.startswith("ERROR:"):
            loader_warnings.append(stripped)
            continue

        ver_match = re.match(r"^Vulkan Instance Version:\s*(.+?)\s*$", stripped)
        if ver_match:
            instance_version = ver_match.group(1)
            continue

        if stripped.startswith("Instance Layers:"):
            section = "layers"
            current_gpu = None
            continue
        if stripped.startswith("Instance Extensions:"):
            section = "extensions"
            current_gpu = None
            continue
        if stripped == "Devices:":
            section = "devices"
            current_gpu = None
            continue

        if section == "layers":
            if not stripped:
                section = None
                continue
            if set(stripped) <= {"-", "="}:
                continue
            m = layer_re.match(stripped)
            if m:
                instance_layers.append(
                    {
                        "name": m.group(1),
                        "description": m.group(2).strip(),
                        "vulkan_version": m.group(3),
                        "layer_version": m.group(4),
                    }
                )
            elif stripped.startswith("VK_LAYER_"):
                parts = stripped.split(None, 1)
                instance_layers.append(
                    {
                        "name": parts[0],
                        "description": parts[1].strip() if len(parts) > 1 else "",
                        "vulkan_version": "unknown",
                        "layer_version": "unknown",
                    }
                )
        elif section == "devices":
            if not stripped or set(stripped) <= {"=", "-"}:
                continue
            gpu_match = re.match(r"^(GPU\d+):$", stripped)
            if gpu_match:
                current_gpu = {"gpu_id": gpu_match.group(1)}
                devices.append(current_gpu)
                continue
            if current_gpu is not None:
                kv = kv_re.match(line)
                if kv:
                    current_gpu[kv.group(1)] = kv.group(2)

    instance_layers.sort(
        key=lambda layer: (
            layer["name"],
            layer["vulkan_version"],
            layer["layer_version"],
            layer["description"],
        )
    )
    devices.sort(key=_gpu_sort_key)

    matched_validation = next(
        (layer for layer in instance_layers if layer["name"] == VALIDATION_LAYER_NAME),
        None,
    )

    return {
        "instance_version": instance_version,
        "loader_warnings": loader_warnings,
        "instance_layers": instance_layers,
        "validation_layer": {
            "name": VALIDATION_LAYER_NAME,
            "present": matched_validation is not None,
            "status": "Present" if matched_validation is not None else "Missing",
            "detail": matched_validation,
        },
        "devices": devices,
    }


def probe_vulkan_sdk(env: dict[str, str], is_windows: bool | None = None) -> dict[str, Any]:
    windows = (os.name == "nt") if is_windows is None else is_windows
    vulkan_sdk_env = env.get("VULKAN_SDK") or None
    vk_layer_path_env = env.get("VK_LAYER_PATH") or None
    vk_add_layer_path_env = env.get("VK_ADD_LAYER_PATH") or None

    header_candidates: list[Path] = []
    lib_candidates: list[Path] = []

    if vulkan_sdk_env:
        sdk_root = Path(vulkan_sdk_env)
        header_candidates.append(sdk_root / "Include" / "vulkan" / "vulkan.h")
        header_candidates.append(sdk_root / "include" / "vulkan" / "vulkan.h")
        if windows:
            lib_candidates.append(sdk_root / "Lib" / "vulkan-1.lib")
        else:
            lib_candidates.append(sdk_root / "lib" / "libvulkan.so")

    if windows:
        for drive in ("C:", "D:", "E:", "F:"):
            base = Path(f"{drive}\\VulkanSDK")
            if base.is_dir() and not _is_link_or_reparse(base):
                for child in sorted(base.iterdir()):
                    if child.is_dir() and not _is_link_or_reparse(child):
                        header_candidates.append(child / "Include" / "vulkan" / "vulkan.h")
                        lib_candidates.append(child / "Lib" / "vulkan-1.lib")
        loader_path = Path(r"C:\Windows\System32\vulkan-1.dll")
    else:
        header_candidates.extend(
            [Path("/usr/include/vulkan/vulkan.h"), Path("/usr/local/include/vulkan/vulkan.h")]
        )
        loader_path = Path("/usr/lib/x86_64-linux-gnu/libvulkan.so.1")

    found_headers = sorted(
        {str(p) for p in header_candidates if p.is_file() and not _is_link_or_reparse(p)}
    )
    found_libs = sorted(
        {str(p) for p in lib_candidates if p.is_file() and not _is_link_or_reparse(p)}
    )
    loader_exists = loader_path.is_file() and not _is_link_or_reparse(loader_path)
    loader_info = {
        "available": loader_exists,
        "path": str(loader_path) if loader_exists else None,
        "size_bytes": loader_path.stat().st_size if loader_exists else None,
    }

    if vulkan_sdk_env and found_headers and found_libs:
        sdk_status = "Present"
    elif found_headers and found_libs:
        sdk_status = "FoundOffEnv"
    elif loader_exists:
        sdk_status = "RuntimeLoaderOnly"
    else:
        sdk_status = "Missing"

    return {
        "status": sdk_status,
        "vulkan_sdk_env": vulkan_sdk_env,
        "vk_layer_path_env": vk_layer_path_env,
        "vk_add_layer_path_env": vk_add_layer_path_env,
        "headers_available": bool(found_headers),
        "header_paths": found_headers,
        "import_lib_available": bool(found_libs),
        "import_lib_paths": found_libs,
        "runtime_loader": loader_info,
    }


def probe_vulkan(
    *,
    which_fn: WhichFn,
    run_fn: RunCmdFn,
    env: dict[str, str],
    log_lines: list[str],
    sdk_probe_fn: Callable[[dict[str, str]], dict[str, Any]] | None = None,
) -> tuple[dict[str, Any], str | None]:
    vulkaninfo_path = which_fn("vulkaninfo")
    sdk = (sdk_probe_fn or probe_vulkan_sdk)(env)

    if (
        not isinstance(vulkaninfo_path, str)
        or not vulkaninfo_path.strip()
        or "\x00" in vulkaninfo_path
    ):
        return (
            {
                "vulkaninfo": {
                    "status": "Missing",
                    "path": None,
                    "returncode": None,
                },
                "instance_version": None,
                "loader_warnings": [],
                "instance_layers": [],
                "validation_layer": {
                    "name": VALIDATION_LAYER_NAME,
                    "present": False,
                    "status": "Missing",
                    "detail": None,
                },
                "devices": [],
                "sdk": sdk,
            },
            None,
        )

    cmd = [vulkaninfo_path, "--summary"]
    res = run_fn(cmd, VULKANINFO_TIMEOUT_S)
    log_command(log_lines, cmd, res)
    combined = "\n".join(part for part in (res.stderr.strip(), res.stdout.strip()) if part)
    parsed = parse_vulkaninfo_summary(combined)

    info = {
        "vulkaninfo": {
            "status": "Present" if res.returncode == 0 else "Error",
            "path": vulkaninfo_path,
            "returncode": res.returncode,
        },
        **parsed,
        "sdk": sdk,
    }
    return info, combined


def _probe_chromium_webgl2(
    browser_path: str,
    *,
    run_fn: RunCmdFn,
    log_lines: list[str],
) -> dict[str, Any]:
    probe_html = (
        "<!doctype html><html><body><canvas id='c'></canvas><script>"
        "const gl = document.getElementById('c').getContext('webgl2');"
        "if (!gl) { document.title = JSON.stringify({ok: false, reason: 'getContext(webgl2) returned null'}); }"
        "else {"
        "  const ext = gl.getExtension('WEBGL_debug_renderer_info');"
        "  document.title = JSON.stringify({"
        "    ok: true,"
        "    version: gl.getParameter(gl.VERSION),"
        "    shadingLanguageVersion: gl.getParameter(gl.SHADING_LANGUAGE_VERSION),"
        "    renderer: gl.getParameter(gl.RENDERER),"
        "    unmaskedVendor: ext ? gl.getParameter(ext.UNMASKED_VENDOR_WEBGL) : null,"
        "    unmaskedRenderer: ext ? gl.getParameter(ext.UNMASKED_RENDERER_WEBGL) : null,"
        "    maxTextureImageUnits: gl.getParameter(gl.MAX_TEXTURE_IMAGE_UNITS),"
        "    maxCombinedTextureImageUnits: gl.getParameter(gl.MAX_COMBINED_TEXTURE_IMAGE_UNITS),"
        "    maxUniformBufferBindings: gl.getParameter(gl.MAX_UNIFORM_BUFFER_BINDINGS)"
        "  });"
        "}"
        "</script></body></html>"
    )
    with tempfile.TemporaryDirectory(prefix="nova-webgl2-") as tmpdir:
        tmp_path = Path(tmpdir)
        html_path = tmp_path / "webgl2_probe.html"
        html_path.write_text(probe_html, encoding="utf-8")
        uri = html_path.resolve().as_uri()
        cmd = [
            browser_path,
            "--headless=new",
            "--no-first-run",
            "--no-default-browser-check",
            "--dump-dom",
            uri,
        ]
        res = run_fn(cmd, BROWSER_PROBE_TIMEOUT_S)
        log_command(log_lines, cmd, res)

    title_match = re.search(r"<title>(.*?)</title>", res.stdout, re.DOTALL | re.IGNORECASE)
    if not title_match:
        return {
            "ok": False,
            "returncode": res.returncode,
            "reason": "No <title> JSON payload captured from --dump-dom",
        }

    payload_text = html.unescape(title_match.group(1)).strip()
    try:
        payload = loads_strict_json(payload_text)
    except (json.JSONDecodeError, ValueError) as exc:
        return {
            "ok": False,
            "returncode": res.returncode,
            "reason": f"Failed to parse WebGL2 probe JSON: {exc}",
            "raw_title": payload_text[:500],
        }
    if not isinstance(payload, dict):
        return {
            "ok": False,
            "returncode": res.returncode,
            "reason": "WebGL2 probe JSON payload must be an object",
            "raw_title": payload_text[:500],
        }
    payload["returncode"] = res.returncode
    return payload


def probe_browser_webgl2(
    *,
    which_fn: WhichFn,
    run_fn: RunCmdFn,
    env: dict[str, str],
    log_lines: list[str],
    skip_probe: bool = False,
) -> dict[str, Any]:
    local_app_data = env.get("LOCALAPPDATA", "")
    extra_candidates: dict[str, list[str]] = {
        "chrome": list(DEFAULT_BROWSER_CANDIDATES["chrome"]),
        "msedge": list(DEFAULT_BROWSER_CANDIDATES["msedge"]),
    }
    if local_app_data:
        extra_candidates["chrome"].append(
            str(Path(local_app_data) / "Google" / "Chrome" / "Application" / "chrome.exe")
        )

    browsers: dict[str, dict[str, Any]] = {}
    for name in ("chrome", "msedge"):
        found = which_fn(name)
        if not isinstance(found, str) or not found.strip() or "\x00" in found:
            found = None
        if not found:
            for candidate in extra_candidates[name]:
                candidate_path = Path(candidate)
                if candidate_path.is_file() and not _is_link_or_reparse(candidate_path):
                    found = candidate
                    break
        browsers[name] = {
            "status": "Present" if found else "Missing",
            "path": found,
        }

    playwright_py = importlib.util.find_spec("playwright") is not None
    playwright_cli = which_fn("playwright")
    playwright_info = {
        "python_package": playwright_py,
        "cli_path": playwright_cli,
        "status": "Present" if (playwright_py or playwright_cli) else "Missing",
    }

    probe_results: dict[str, Any] = {}
    webgl2_available = False
    if skip_probe:
        probe_status = "Skipped"
    else:
        for name in sorted(browsers):
            info = browsers[name]
            if info["path"]:
                result = _probe_chromium_webgl2(info["path"], run_fn=run_fn, log_lines=log_lines)
                probe_results[name] = result
                if result.get("ok") is True:
                    webgl2_available = True
        probe_status = "Available" if webgl2_available else "Unavailable"

    return {
        "status": probe_status,
        "webgl2_available": webgl2_available,
        "browsers": browsers,
        "playwright": playwright_info,
        "headless_probes": probe_results,
    }


def _read_strict_json_file(path: Path, max_bytes: int = MAX_MANIFEST_JSON_BYTES) -> Any:
    if _is_link_or_reparse(path):
        raise ValueError(f"Symlink or NTFS junction not allowed for JSON file: {path}")
    st = os.lstat(path)
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"JSON path is not a regular file: {path}")
    if st.st_size <= 0 or st.st_size > max_bytes:
        raise ValueError(f"JSON file size out of bounds ({st.st_size} bytes): {path}")
    raw = path.read_bytes()
    if len(raw) > max_bytes or b"\x00" in raw:
        raise ValueError(f"Invalid JSON file bytes: {path}")
    return loads_strict_json(raw.decode("utf-8"))


def probe_off_path_environment(
    *,
    which_fn: WhichFn,
    run_fn: RunCmdFn,
    log_lines: list[str],
) -> dict[str, Any]:
    package_managers = {
        name: {
            "status": "Present" if (path := which_fn(name)) else "Missing",
            "path": path,
        }
        for name in ("choco", "scoop", "winget")
    }

    discoveries: list[dict[str, Any]] = []

    def inspect_exe(path: Path, category: str, origin: str, version_args: tuple[str, ...]) -> None:
        if not path.is_file() or _is_link_or_reparse(path):
            return
        res = run_fn([str(path), *version_args], OFF_PATH_PROBE_TIMEOUT_S)
        log_command(log_lines, [str(path), *version_args], res)
        combined = "\n".join(part for part in (res.stdout.strip(), res.stderr.strip()) if part)
        discoveries.append(
            {
                "tool": path.stem,
                "category": category,
                "origin": origin,
                "path": str(path),
                "version": first_meaningful_line(combined),
            }
        )

    # Known non-PATH third-party installations checked read-only (never counted as PASS).
    renderdoc_spirv = Path(r"C:\Program Files\RenderDoc\plugins\spirv")
    inspect_exe(renderdoc_spirv / "spirv-cross.exe", "shader_transpiler", "RenderDoc bundled plugin", ("--version",))
    inspect_exe(renderdoc_spirv / "glslangValidator.exe", "glsl_baseline", "RenderDoc bundled plugin", ("--version",))

    ndk_root = Path(r"D:\Android\Sdk\ndk")
    if ndk_root.is_dir() and not _is_link_or_reparse(ndk_root):
        ndk_versions = sorted(
            (p for p in ndk_root.iterdir() if p.is_dir() and not _is_link_or_reparse(p)),
            reverse=True,
        )
        for ndk_dir in ndk_versions[:1]:
            st = ndk_dir / "shader-tools" / "windows-x86_64"
            inspect_exe(st / "spirv-val.exe", "spirv_validator", f"Android NDK {ndk_dir.name}", ("--version",))
            inspect_exe(st / "glslc.exe", "glsl_baseline", f"Android NDK {ndk_dir.name}", ("--version",))

    ue_vk_dir = Path(r"D:\UE_5.7\Engine\Binaries\ThirdParty\Vulkan\Win64")
    ue_layer_json = ue_vk_dir / "VkLayer_khronos_validation.json"
    ue_layer_dll = ue_vk_dir / "VkLayer_khronos_validation.dll"
    if (
        ue_layer_json.is_file()
        and not _is_link_or_reparse(ue_layer_json)
        and ue_layer_dll.is_file()
        and not _is_link_or_reparse(ue_layer_dll)
    ):
        api_ver = None
        try:
            layer_doc = _read_strict_json_file(ue_layer_json)
            if isinstance(layer_doc, dict) and isinstance(layer_doc.get("layer"), dict):
                raw_api = layer_doc["layer"].get("api_version")
                if isinstance(raw_api, str) and raw_api.strip():
                    api_ver = raw_api.strip()
        except (OSError, UnicodeDecodeError, ValueError):
            api_ver = None
        discoveries.append(
            {
                "tool": VALIDATION_LAYER_NAME,
                "category": "vulkan_validation_layer",
                "origin": "Unreal Engine 5.7 bundled ThirdParty/Vulkan (unregistered, UE-bundled)",
                "path": str(ue_layer_json),
                "version": f"api_version={api_ver}" if api_ver else None,
            }
        )

    ue_vk_header = Path(r"D:\UE_5.7\Engine\Source\ThirdParty\Vulkan\Include\vulkan\vulkan.h")
    if ue_vk_header.is_file() and not _is_link_or_reparse(ue_vk_header):
        discoveries.append(
            {
                "tool": "vulkan.h",
                "category": "vulkan_headers",
                "origin": "Unreal Engine 5.7 bundled ThirdParty/Vulkan (not standalone Vulkan SDK)",
                "path": str(ue_vk_header),
                "version": None,
            }
        )

    discoveries.sort(key=lambda item: (item["category"], item["tool"], item["path"]))

    return {
        "counts_toward_required_gate": False,
        "note": (
            "Off-PATH or third-party-app-bundled copies are recorded for visibility only "
            "and do NOT satisfy SH-01 clean toolchain readiness."
        ),
        "package_managers": package_managers,
        "off_path_discoveries": discoveries,
    }


def evaluate_audit(
    *,
    which_fn: WhichFn = shutil.which,
    run_fn: RunCmdFn = default_run_cmd,
    env: dict[str, str] | None = None,
    record_only: bool = False,
    skip_browser_webgl2: bool = False,
    scan_off_path: bool = True,
    browser_probe_fn: Callable[..., dict[str, Any]] | None = None,
    sdk_probe_fn: Callable[[dict[str, str]], dict[str, Any]] | None = None,
    off_path_probe_fn: Callable[..., dict[str, Any]] | None = None,
) -> tuple[dict[str, Any], str | None, list[str]]:
    effective_env = dict(os.environ) if env is None else dict(env)
    log_lines: list[str] = []

    required_tools = {
        name: probe_cli_tool(name, required=True, which_fn=which_fn, run_fn=run_fn, log_lines=log_lines)
        for name in REQUIRED_TOOLS
    }
    optional_tools = {
        name: probe_cli_tool(name, required=False, which_fn=which_fn, run_fn=run_fn, log_lines=log_lines)
        for name in OPTIONAL_TOOLS
    }

    vulkan_info, raw_vulkaninfo = probe_vulkan(
        which_fn=which_fn,
        run_fn=run_fn,
        env=effective_env,
        log_lines=log_lines,
        sdk_probe_fn=sdk_probe_fn,
    )

    browser_info = (browser_probe_fn or probe_browser_webgl2)(
        which_fn=which_fn,
        run_fn=run_fn,
        env=effective_env,
        log_lines=log_lines,
        skip_probe=skip_browser_webgl2,
    )

    if scan_off_path:
        env_notes = (off_path_probe_fn or probe_off_path_environment)(
            which_fn=which_fn,
            run_fn=run_fn,
            log_lines=log_lines,
        )
    else:
        env_notes = {
            "counts_toward_required_gate": False,
            "note": "Off-PATH discovery skipped.",
            "package_managers": {},
            "off_path_discoveries": [],
        }

    missing_required: list[str] = []
    for name in REQUIRED_TOOLS:
        if required_tools[name]["status"] != "Present":
            missing_required.append(name)
    if not vulkan_info["validation_layer"]["present"]:
        missing_required.append(VALIDATION_LAYER_NAME)

    ready = len(missing_required) == 0
    gate_status = "PASS" if ready else "BLOCKED"
    exit_code = 0 if (ready or record_only) else 2

    report: dict[str, Any] = {
        "schema": 1,
        "task": "TASK-001-04",
        "subtask": "SH-01",
        "requirement": "FR-001-04",
        "test_id": "TEST-001-04",
        "experiment": "P0-4",
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "host": {
            "platform": platform.platform(),
            "system": platform.system(),
            "machine": platform.machine(),
            "python": platform.python_version(),
        },
        "required_items": list(REQUIRED_ITEMS),
        "missing_required": missing_required,
        "ready_for_sh02_to_sh05": ready,
        "status": gate_status,
        "record_only": record_only,
        "exit_code": exit_code,
        "tools": {
            "required": required_tools,
            "optional": optional_tools,
        },
        "vulkan": vulkan_info,
        "browser_webgl2": browser_info,
        "environment_notes": env_notes,
    }
    return report, raw_vulkaninfo, log_lines


def resolve_output_dir(output_arg: str | None) -> Path:
    if output_arg is not None:
        lexical = _lexical_abs_path(output_arg, "output")
        _assert_no_link_ancestors(lexical, "output")
        resolved = lexical.resolve(strict=False)
        _assert_outside_repo(lexical, resolved)
        try:
            st = os.lstat(lexical)
        except FileNotFoundError:
            st = None
        if st is not None and not stat.S_ISDIR(st.st_mode):
            raise ValueError(f"Output path exists and is not a directory: {lexical}")
        lexical.mkdir(parents=True, exist_ok=True)
        _assert_no_link_ancestors(lexical, "output")
        final_resolved = lexical.resolve(strict=True)
        _assert_outside_repo(lexical, final_resolved)
        return final_resolved

    created = Path(tempfile.mkdtemp(prefix="nova-sh01-"))
    lexical = _lexical_abs_path(created, "output")
    _assert_no_link_ancestors(lexical, "output")
    final_resolved = lexical.resolve(strict=True)
    _assert_outside_repo(lexical, final_resolved)
    return final_resolved


def write_outputs(
    out_dir: Path,
    report: dict[str, Any],
    raw_vulkaninfo: str | None,
    log_lines: list[str],
) -> dict[str, Any]:
    lexical_dir, resolved_dir = _validate_existing_output_dir(out_dir)
    artifacts: dict[str, dict[str, Any]] = {}

    if raw_vulkaninfo is not None:
        vk_bytes = (raw_vulkaninfo.rstrip() + "\n").encode("utf-8")
        _write_contained_bytes(lexical_dir, resolved_dir, "vulkaninfo_summary.txt", vk_bytes)
        artifacts["vulkaninfo_summary.txt"] = {
            "bytes": len(vk_bytes),
            "sha256": sha256_bytes(vk_bytes),
        }

    log_bytes = ("\n".join(log_lines).rstrip() + "\n").encode("utf-8")
    _write_contained_bytes(lexical_dir, resolved_dir, "commands.log", log_bytes)
    artifacts["commands.log"] = {
        "bytes": len(log_bytes),
        "sha256": sha256_bytes(log_bytes),
    }

    sorted_artifacts = {key: artifacts[key] for key in sorted(artifacts)}
    report["output_dir"] = str(resolved_dir)
    report["artifacts"] = sorted_artifacts

    report_bytes = dumps_strict_json(report).encode("utf-8")
    report_path = _write_contained_bytes(
        lexical_dir, resolved_dir, "toolchain_audit.json", report_bytes
    )
    return {
        "report_path": str(report_path),
        "report_sha256": sha256_bytes(report_bytes),
        "artifacts": sorted_artifacts,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="SH-01 shader & Vulkan/WebGL2 toolchain audit (NovaEngine TASK-001-04)."
    )
    parser.add_argument(
        "--output",
        default=None,
        help="Output directory outside the repository (default: a fresh temp directory).",
    )
    parser.add_argument(
        "--record-only",
        action="store_true",
        help=(
            "Exit 0 after writing audit JSON even when required items are missing; "
            "still marks status=BLOCKED and ready_for_sh02_to_sh05=false."
        ),
    )
    parser.add_argument(
        "--skip-browser-webgl2",
        action="store_true",
        help="Skip headless browser WebGL2 execution probe.",
    )
    parser.add_argument(
        "--no-off-path-scan",
        action="store_true",
        help="Skip informational scan of known off-PATH directories.",
    )
    args = parser.parse_args(argv)

    out_dir = resolve_output_dir(args.output)
    report, raw_vulkaninfo, log_lines = evaluate_audit(
        record_only=args.record_only,
        skip_browser_webgl2=args.skip_browser_webgl2,
        scan_off_path=not args.no_off_path_scan,
    )
    written = write_outputs(out_dir, report, raw_vulkaninfo, log_lines)

    print(f"Evidence: {written['report_path']}")
    print(f"Report SHA-256: {written['report_sha256']}")
    print(f"Status: {report['status']} (ready_for_sh02_to_sh05={report['ready_for_sh02_to_sh05']})")
    if report["missing_required"]:
        print("Missing required items:")
        for item in report["missing_required"]:
            print(f"  - {item}")
    else:
        print("All required SH-01 toolchain items are present.")
    return int(report["exit_code"])


if __name__ == "__main__":
    raise SystemExit(main())
