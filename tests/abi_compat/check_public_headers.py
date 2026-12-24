#!/usr/bin/env python3
"""CORE-19 Public Header Isolation, Minimal Consumer Link & Negative STL Verification.

Runs out-of-tree under MSVC x64 (/W4 /WX /GR- /EHs-c- /std:c++20 /permissive- /utf-8)
and verifies:
  1. Standalone single-header compilation + transitive /sourceDependencies audit across
     all 12 core modules (foundation, kernel, platform, scene, rendering/rhi,
     rendering/core, rendering/renderer_2d, rendering/shader, ui, vfx, diagnostics,
     runtime_2d) with ZERO vendor include paths (no RmlUi/daScript/Spine/VMA/Vulkan).
  2. Minimal external consumer link & headless isolation checks (PE DLL import table via
     dumpbin /dependents, MSVC /MAP archive/object audit, Foundation link checker, and
     existing core purity probes).
  3. Negative STL detection & header-leak live controls verifying scripts/check_docs.py,
     cmake/check_foundation_links.py, and MSVC /sourceDependencies genuinely reject
     synthetic STL/vendor leaks while accepting ADR-0012 permitted primitives.
  4. Own-target / private-bridge / public-header / third-party provenance boundary checks.

Run from an MSVC x64 Developer Prompt (vcvars64.bat) at repository root:
    python -B tests/abi_compat/check_public_headers.py --output %TEMP%\\nova-core-19\\public_headers
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova-core-19" / "public_headers"
DEFAULT_SUBPROCESS_TIMEOUT_SEC = 120
BUILD_SUBPROCESS_TIMEOUT_SEC = 300
SHORT_SUBPROCESS_TIMEOUT_SEC = 60
PROBE_VERSION_TIMEOUT_SEC = 30

PRIVATE_OWN_HEADER_NAMES = frozenset({
    "rmlui_bridge_private.h",
    "presentation_rmlui_element.h",
    "runtime_app_internal.hpp",
})

# ADR-0012 forbidden competing STL headers (checked on lowercased filename/stem).
FORBIDDEN_STL_HEADERS = set("""
algorithm any array bitset deque execution expected filesystem flat_map flat_set
format forward_list fstream functional generator hive inplace_vector iomanip ios
iosfwd iostream istream iterator list map mdspan memory memory_resource numeric
optional ostream print queue random ranges ratio regex scoped_allocator set
span spanstream sstream stack stacktrace string string_view strstream syncstream
tuple typeindex unordered_map unordered_set valarray variant vector
xstring xtree xhash xmemory xfunctional xutility_algo
""".split())

# Forbidden vendor / OS / graphics headers that must never leak into public headers.
FORBIDDEN_VENDOR_OR_OS_RE = re.compile(
    r"(?:^|[/\\])(?:"
    r"rmlui[/\\].*|dascript[/\\].*|spine-cpp[/\\].*|spine[/\\]spine\.h|"
    r"spine[/\\](?:skeleton|animation|atlas|extension|spineobject)[^/\\]*\.h|"
    r"vk_mem_alloc\.h|"
    r"vulkan[^/\\]*\.h|d3d1[12][^/\\]*\.h|dxgi[^/\\]*\.h|windows\.h|"
    r"winuser\.h|wingdi\.h|gl\.h|gl2\.h|gl3\.h|gles[^/\\]*\.h|"
    r"glfw3?\.h|sdl[^/\\]*\.h|slang[^/\\]*\.h|metal[^/\\]*\.h|"
    r"bits[/\\]stl_\w+\.h|bits[/\\]basic_string\.h|bits[/\\]stdc\+\+\.h"
    r")$",
    re.IGNORECASE,
)

# Forbidden libraries/archives in minimal headless & pure core consumers.
FORBIDDEN_LINK_TOKENS = (
    "rmlui", "dascript", "nova_das", "spine", "vulkan", "vma", "slang",
    "d3d12", "d3d11", "dxgi", "opengl32", "user32", "gdi32", "xaudio2",
    "glfw", "sdl2", "sdl3", "freetype", "harfbuzz",
)

ALLOWED_WINDOWS_CRT_RE = re.compile(
    r"^(?:kernel32|ntdll|msvcrt|ucrtbase[d]?|api-ms-win-crt-[a-z0-9-]+|"
    r"(?:vcruntime|msvcp|concrt)\d+(?:_[a-z0-9]+)?d?)\.dll$",
    re.IGNORECASE,
)


def is_reparse_or_symlink(path: Path) -> bool:
    """Return True if path is a symlink, NTFS junction, or Windows reparse point."""
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    isjunction = getattr(os.path, "isjunction", None)
    if isjunction is not None:
        try:
            if isjunction(path):
                return True
        except OSError:
            return True
    if os.name == "nt":
        try:
            st = os.lstat(path)
        except FileNotFoundError:
            return False
        except OSError:
            return True
        attrs = getattr(st, "st_file_attributes", 0)
        if attrs & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400):
            return True
    return False


def _is_same_or_within(child: Path, parent: Path) -> bool:
    c = os.path.normcase(os.path.normpath(str(child)))
    p = os.path.normcase(os.path.normpath(str(parent)))
    try:
        return os.path.commonpath([c, p]) == p
    except ValueError:
        return False


def _is_strictly_within(child: Path, parent: Path) -> bool:
    c = os.path.normcase(os.path.normpath(str(child)))
    p = os.path.normcase(os.path.normpath(str(parent)))
    return _is_same_or_within(child, parent) and c != p


def _deepest_existing_ancestor(path: Path) -> Path | None:
    cur = path
    while True:
        if cur.exists() or is_reparse_or_symlink(cur):
            return cur
        if cur.parent == cur:
            return None
        cur = cur.parent


def validate_output_dir(raw_output: Path, repo_root: Path) -> Path:
    """Validate that an out-of-tree output directory is safe and free of symlink/junction escapes."""
    raw_str = str(raw_output)
    if not raw_str.strip() or "\x00" in raw_str:
        raise ValueError(f"Invalid output directory path: {raw_output!r}")

    raw_abs = Path(os.path.abspath(raw_str))
    repo_abs = Path(os.path.abspath(str(repo_root)))
    repo_resolved = repo_root.resolve()

    if is_reparse_or_symlink(raw_abs):
        raise ValueError(f"Output directory must not be a symlink or junction: {raw_abs}")
    existing_ancestor = _deepest_existing_ancestor(raw_abs)
    if existing_ancestor is not None and is_reparse_or_symlink(existing_ancestor):
        raise ValueError(f"Output directory ancestor must not be a symlink or junction: {existing_ancestor}")
    if raw_abs.exists() and not raw_abs.is_dir():
        raise ValueError(f"Output path exists and is not a directory: {raw_abs}")

    out_resolved = raw_abs.resolve(strict=False)
    if out_resolved == out_resolved.parent:
        raise ValueError(f"Output directory must not be a filesystem root: {out_resolved}")
    if _is_same_or_within(raw_abs, repo_abs) or _is_same_or_within(out_resolved, repo_resolved):
        raise ValueError(f"Output directory must be outside the repository: {out_resolved}")
    if _is_same_or_within(repo_abs, raw_abs) or _is_same_or_within(repo_resolved, out_resolved):
        raise ValueError(f"Output directory must not be an ancestor of the repository: {out_resolved}")
    return out_resolved


def _validate_child_name(name: str) -> None:
    if not name or name in (".", "..") or "/" in name or "\\" in name or "\x00" in name:
        raise ValueError(f"Invalid child directory name: {name!r}")


def _assert_tree_free_of_reparse_points(root_dir: Path) -> None:
    if is_reparse_or_symlink(root_dir):
        raise RuntimeError(f"Refusing to operate on symlink/junction: {root_dir}")
    for dirpath, dirnames, filenames in os.walk(root_dir, topdown=True, followlinks=False):
        cur = Path(dirpath)
        for entry in (*dirnames, *filenames):
            p = cur / entry
            if is_reparse_or_symlink(p):
                raise RuntimeError(f"Refusing to traverse/delete symlink or junction: {p}")


def safe_reset_dir(parent: Path, name: str) -> Path:
    """Safely clear and recreate a managed child directory without following symlinks/junctions."""
    _validate_child_name(name)
    if not parent.is_dir() or is_reparse_or_symlink(parent):
        raise RuntimeError(f"Unsafe parent directory: {parent}")
    parent_resolved = parent.resolve()
    target = parent / name
    if is_reparse_or_symlink(target):
        raise RuntimeError(f"Refusing to delete symlink/junction: {target}")
    if target.exists():
        if not target.is_dir():
            raise RuntimeError(f"Expected directory, found non-directory: {target}")
        target_resolved = target.resolve()
        if not _is_strictly_within(target_resolved, parent_resolved):
            raise RuntimeError(f"Directory escapes parent root: {target_resolved} (parent {parent_resolved})")
        _assert_tree_free_of_reparse_points(target)
        shutil.rmtree(target)
    target.mkdir(parents=True, exist_ok=True)
    if is_reparse_or_symlink(target) or not _is_strictly_within(target.resolve(), parent_resolved):
        raise RuntimeError(f"Created directory failed containment check: {target}")
    return target


def safe_ensure_dir(parent: Path, name: str) -> Path:
    """Safely create or reuse a managed child directory without following symlinks/junctions."""
    _validate_child_name(name)
    if not parent.is_dir() or is_reparse_or_symlink(parent):
        raise RuntimeError(f"Unsafe parent directory: {parent}")
    parent_resolved = parent.resolve()
    target = parent / name
    if is_reparse_or_symlink(target):
        raise RuntimeError(f"Refusing to use symlink/junction directory: {target}")
    if target.exists() and not target.is_dir():
        raise RuntimeError(f"Expected directory, found non-directory: {target}")
    target.mkdir(parents=True, exist_ok=True)
    if is_reparse_or_symlink(target) or not _is_strictly_within(target.resolve(), parent_resolved):
        raise RuntimeError(f"Managed directory failed containment check: {target}")
    return target


def safe_write_text(path: Path, content: str, *, encoding: str = "utf-8", newline: str = "\n") -> None:
    """Write UTF-8 text while refusing symlinks, junctions, or directory targets."""
    if is_reparse_or_symlink(path):
        raise RuntimeError(f"Refusing to write through symlink/junction: {path}")
    if path.exists() and path.is_dir():
        raise RuntimeError(f"Refusing to overwrite directory: {path}")
    path.write_text(content, encoding=encoding, newline=newline)


def run_command_safe(
    cmd: list[str],
    *,
    cwd: Path | None = None,
    timeout: float = DEFAULT_SUBPROCESS_TIMEOUT_SEC,
    env: dict[str, str] | None = None,
) -> dict:
    """Execute a subprocess with shell=False, bounded timeout, and PYTHONDONTWRITEBYTECODE=1."""
    if not cmd or any(not isinstance(arg, str) or "\x00" in arg for arg in cmd):
        raise ValueError(f"Invalid subprocess command arguments: {cmd!r}")
    if timeout <= 0:
        raise ValueError(f"Subprocess timeout must be positive: {timeout}")
    proc_env = dict(os.environ if env is None else env)
    proc_env["PYTHONDONTWRITEBYTECODE"] = "1"
    try:
        res = subprocess.run(
            cmd,
            cwd=str(cwd) if cwd is not None else None,
            env=proc_env,
            shell=False,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
        )
        return {
            "returncode": res.returncode,
            "stdout": res.stdout or "",
            "stderr": res.stderr or "",
            "timed_out": False,
            "error": "",
        }
    except subprocess.TimeoutExpired as exc:
        out_text = exc.stdout if isinstance(exc.stdout, str) else (exc.stdout.decode("utf-8", errors="replace") if exc.stdout else "")
        err_text = exc.stderr if isinstance(exc.stderr, str) else (exc.stderr.decode("utf-8", errors="replace") if exc.stderr else "")
        return {
            "returncode": -1,
            "stdout": out_text,
            "stderr": err_text,
            "timed_out": True,
            "error": f"command timed out after {timeout}s",
        }
    except OSError as exc:
        return {
            "returncode": -1,
            "stdout": "",
            "stderr": "",
            "timed_out": False,
            "error": str(exc),
        }


def sha256_file(path: Path) -> str:
    if is_reparse_or_symlink(path) or not path.is_file():
        raise RuntimeError(f"Refusing to hash non-regular or symlink/junction file: {path}")
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while chunk := fh.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def load_module(name: str, path: Path):
    sys.dont_write_bytecode = True
    if is_reparse_or_symlink(path) or not path.is_file():
        raise RuntimeError(f"Refusing to load non-regular or symlink/junction module: {path}")
    resolved = path.resolve()
    if not _is_strictly_within(resolved, REPO_ROOT.resolve()):
        raise RuntimeError(f"Refusing to load module outside repository: {resolved}")
    spec = importlib.util.spec_from_file_location(name, resolved)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load module {name} from {resolved}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def module_specs(root: Path) -> list[dict]:
    """Return the 14 public-header modules (12 core + daScript/Spine), filters, and public-only include dirs."""
    e = root / "engine"
    foundation_inc = [e / "foundation"]
    platform_inc = [e / "platform/core", *foundation_inc]
    kernel_inc = [e / "kernel/core", e / "kernel/jobs", *platform_inc]
    scene_inc = [e / "scene", *foundation_inc]
    rhi_inc = [e / "rendering/rhi", *foundation_inc]
    render_core_inc = [e / "rendering", *rhi_inc, *kernel_inc]
    renderer_2d_inc = [
        e / "rendering/renderer_2d",
        e / "rendering/renderer_2d/geometry",
        e / "camera/2d",
        *render_core_inc,
    ]
    shader_inc = [e / "rendering", e / "rendering/shader", *rhi_inc]
    ui_inc = [e / "ui", e / "ui/window_stack", *renderer_2d_inc]
    vfx_inc = [
        e / "vfx",
        e / "vfx/data",
        e / "vfx/analytic",
        e / "vfx/compute",
        *renderer_2d_inc,
    ]
    diag_inc = [e / "diagnostics", *foundation_inc]
    runtime_2d_inc = [
        e / "runtime_2d",
        e / "runtime_2d/scene_extract",
        e / "runtime_2d/presentation/assembly",
        e / "runtime_2d/presentation/contract",
        e / "runtime_2d/presentation/material_override",
        e / "runtime_2d/presentation/property",
        e / "runtime_2d/presentation/quality",
        e / "runtime_2d/presentation/spine",
        e / "runtime_2d/presentation/sprites",
        e / "runtime_2d/presentation/targets",
        e / "runtime_2d/presentation/time",
        e / "runtime_2d/presentation/vfx",
        e / "input",
        e / "localization",
        e / "asset",
        e / "asset/cook",
        e / "presentation/tween",
        e / "extension/spine",
        *scene_inc,
        *shader_inc,
        *ui_inc,
        *vfx_inc,
        *diag_inc,
    ]

    def dedup(paths: list[Path]) -> list[Path]:
        seen = set()
        out = []
        for p in paths:
            r = p.resolve()
            if r not in seen:
                seen.add(r)
                out.append(r)
        return out

    return [
        {
            "name": "foundation",
            "dir": e / "foundation",
            "includes": dedup(foundation_inc),
            "exclude_parts": {"tests", "upstream"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "kernel",
            "dir": e / "kernel",
            "includes": dedup(kernel_inc),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "platform",
            "dir": e / "platform",
            "includes": dedup([e / "platform/core", e / "platform/gles3", e / "platform/vulkan_android", *rhi_inc]),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "scene",
            "dir": e / "scene",
            "includes": dedup(scene_inc),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "rendering/rhi",
            "dir": e / "rendering/rhi",
            "includes": dedup(rhi_inc),
            "exclude_parts": {"tests", "backends"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "rendering/core",
            "dir": e / "rendering/core",
            "includes": dedup(render_core_inc),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "rendering/renderer_2d",
            "dir": e / "rendering/renderer_2d",
            "includes": dedup(renderer_2d_inc),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "rendering/shader",
            "dir": e / "rendering/shader",
            "includes": dedup(shader_inc),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "ui",
            "dir": e / "ui",
            "includes": dedup(ui_inc),
            "exclude_parts": {"tests", "internal"},
            "private_files": {"rmlui_bridge_private.h", "presentation_rmlui_element.h"},
            "suffixes": {".hpp"},
        },
        {
            "name": "vfx",
            "dir": e / "vfx",
            "includes": dedup(vfx_inc),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "diagnostics",
            "dir": e / "diagnostics",
            "includes": dedup(diag_inc),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "runtime_2d",
            "dir": e / "runtime_2d",
            "includes": dedup(runtime_2d_inc),
            "exclude_parts": {"tests", "internal", "ui_slot", "generated"},
            "private_files": {"runtime_app_internal.hpp"},
            "suffixes": {".hpp"},
        },
        {
            "name": "modules/dascript",
            "dir": e / "modules/dascript",
            "includes": dedup([e / "modules/dascript", e / "scripting", e / "scripting/reload", e / "extension", e / "reflection", *scene_inc]),
            "exclude_parts": {"tests"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
        {
            "name": "extension/spine",
            "dir": e / "extension/spine",
            "includes": dedup([e / "extension/spine", *foundation_inc]),
            "exclude_parts": {"tests", "private"},
            "private_files": set(),
            "suffixes": {".hpp"},
        },
    ]


def collect_module_headers(root: Path, spec: dict) -> tuple[list[Path], list[str]]:
    root_resolved = root.resolve()
    base: Path = spec["dir"]
    if is_reparse_or_symlink(base) or not base.is_dir():
        raise RuntimeError(f"Unsafe or missing module directory: {base}")
    base_resolved = base.resolve()
    if not _is_same_or_within(base_resolved, root_resolved):
        raise RuntimeError(f"Module directory escapes repository root: {base_resolved}")

    public_headers: list[Path] = []
    private_headers: list[str] = []
    for dirpath, dirnames, filenames in os.walk(base, topdown=True, followlinks=False):
        cur_dir = Path(dirpath)
        dirnames.sort(key=lambda s: (s.lower(), s))
        filenames.sort(key=lambda s: (s.lower(), s))
        for d in dirnames:
            dpath = cur_dir / d
            if is_reparse_or_symlink(dpath):
                raise RuntimeError(f"Refusing to traverse symlink/junction inside module tree: {dpath}")
        for fname in filenames:
            path = cur_dir / fname
            if path.suffix.lower() not in {".hpp", ".h"}:
                continue
            if is_reparse_or_symlink(path):
                raise RuntimeError(f"Refusing symlink/junction header inside module tree: {path}")
            if not path.is_file():
                continue
            path_resolved = path.resolve()
            if not _is_strictly_within(path_resolved, base_resolved) or not _is_strictly_within(path_resolved, root_resolved):
                raise RuntimeError(f"Header resolves outside module/repository root: {path} -> {path_resolved}")
            rel_mod = path.relative_to(base)
            rel_repo = path.relative_to(root).as_posix()
            if "tests" in rel_mod.parts or "test" in rel_mod.parts or "upstream" in rel_mod.parts:
                continue
            if (
                any(part in spec["exclude_parts"] for part in rel_mod.parts)
                or path.name in spec["private_files"]
                or path.suffix.lower() not in spec["suffixes"]
            ):
                private_headers.append(rel_repo)
                continue
            public_headers.append(path)
    public_headers.sort(key=lambda p: p.relative_to(root).as_posix())
    private_headers.sort()
    return public_headers, private_headers


def inspect_transitive_deps(deps: list[str], root: Path) -> list[str]:
    """Return sorted, deduplicated forbidden STL, vendor, or OS/graphics headers in /sourceDependencies."""
    root_resolved = root.resolve()
    leaks: list[str] = []
    for raw in deps:
        raw_str = str(raw).strip()
        if not raw_str:
            continue
        norm = raw_str.replace("\\", "/").rstrip("/")
        lower = norm.lower()
        base_name = lower.rsplit("/", 1)[-1]
        if base_name in FORBIDDEN_STL_HEADERS:
            leaks.append(f"STL:{base_name} ({raw_str})")
            continue

        resolved_path: Path | None = None
        resolved_lower = ""
        resolved_base = ""
        try:
            cand = Path(raw_str)
            resolved_path = cand.resolve()
            resolved_lower = resolved_path.as_posix().lower()
            resolved_base = resolved_lower.rsplit("/", 1)[-1]
        except OSError:
            resolved_path = None

        if resolved_base and resolved_base in FORBIDDEN_STL_HEADERS:
            leaks.append(f"STL:{resolved_base} ({raw_str})")
            continue

        # Distinguish Nova's own zero-vendor public headers inside engine/modules/dascript/
        # from external/vendor daScript SDK headers (e.g. include/daScript/daScript.h).
        in_own_repo = False
        rel = ""
        if resolved_path is not None and _is_same_or_within(resolved_path, root_resolved):
            in_own_repo = True
            rel = resolved_path.relative_to(root_resolved).as_posix().lower()

        if in_own_repo:
            if rel == "engine/rendering/rhi/backends/null/null_device.hpp":
                continue
            rel_base = rel.rsplit("/", 1)[-1]
            if (
                rel.startswith("third_party/")
                or "/backends/" in rel
                or "/private/" in rel
                or "/internal/" in rel
                or "/ui_slot/" in rel
                or rel_base in PRIVATE_OWN_HEADER_NAMES
            ):
                leaks.append(f"PRIVATE_OR_VENDOR_TREE:{rel}")
                continue
            if rel.startswith("engine/"):
                continue

        if FORBIDDEN_VENDOR_OR_OS_RE.search(lower) or (resolved_lower and FORBIDDEN_VENDOR_OR_OS_RE.search(resolved_lower)):
            leaks.append(f"VENDOR_OR_OS:{raw_str}")
            continue
    return sorted(set(leaks))


def compile_single_header_msvc(
    cl_exe: str,
    root: Path,
    module_name: str,
    header: Path,
    include_dirs: list[Path],
    work_dir: Path,
    index: int,
) -> dict:
    rel_repo = header.relative_to(root).as_posix()
    safe_tag = re.sub(r"[^A-Za-z0-9_.-]+", "_", f"{index:03d}_{module_name.replace('/', '_')}_{header.stem}")
    probe_cpp = work_dir / f"{safe_tag}.cpp"
    obj_path = work_dir / f"{safe_tag}.obj"
    dep_json = work_dir / f"{safe_tag}.deps.json"
    header_posix = header.as_posix()
    if '"' in header_posix or "\n" in header_posix or "\r" in header_posix:
        raise ValueError(f"Unsafe header path for #include directive: {header_posix!r}")

    cmd = [
        cl_exe,
        "/nologo",
        "/std:c++20",
        "/permissive-",
        "/utf-8",
        "/W4",
        "/WX",
        "/GR-",
        "/EHs-c-",
        "/fp:precise",
        "/Zc:__cplusplus",
        "/c",
        *(f"/I{inc}" for inc in include_dirs),
        f"/Fo{obj_path}",
        "/sourceDependencies",
        str(dep_json),
        str(probe_cpp),
    ]
    leaks: list[str] = []
    dep_count = 0
    res = {"returncode": -1, "stdout": "", "stderr": "", "timed_out": False, "error": ""}
    try:
        safe_write_text(probe_cpp, f'#include "{header_posix}"\n')
        res = run_command_safe(cmd, timeout=DEFAULT_SUBPROCESS_TIMEOUT_SEC)
        if res["timed_out"]:
            leaks.append("COMPILE_TIMEOUT")
        elif res["returncode"] == 0 and dep_json.is_file() and not is_reparse_or_symlink(dep_json):
            try:
                data = json.loads(dep_json.read_text(encoding="utf-8-sig"))
                includes = data.get("Data", {}).get("Includes", [])
                if not isinstance(includes, list):
                    leaks.append("INVALID_SOURCE_DEPENDENCIES_JSON")
                    includes = []
            except (OSError, json.JSONDecodeError):
                leaks.append("INVALID_SOURCE_DEPENDENCIES_JSON")
                includes = []
            dep_count = len(includes)
            resolved_target = os.path.normcase(str(header.resolve()))
            header_seen = False
            for inc_path in includes:
                try:
                    if os.path.exists(inc_path) and os.path.normcase(str(Path(inc_path).resolve())) == resolved_target:
                        header_seen = True
                        break
                except OSError:
                    continue
            leaks.extend(inspect_transitive_deps(includes, root))
            if not header_seen:
                leaks.append("MISSING_SELF_DEPENDENCY")
        elif res["returncode"] == 0:
            leaks.append("MISSING_SOURCE_DEPENDENCIES_JSON")
    finally:
        probe_cpp.unlink(missing_ok=True)
        obj_path.unlink(missing_ok=True)
        dep_json.unlink(missing_ok=True)

    leaks = sorted(set(leaks))
    ok = res["returncode"] == 0 and not res["timed_out"] and not leaks
    combined_out = "\n".join(part for part in (res["error"], res["stdout"], res["stderr"]) if part).strip()
    return {
        "module": module_name,
        "header": rel_repo,
        "exit_code": res["returncode"],
        "ok": ok,
        "transitive_includes": dep_count,
        "leaks": leaks,
        "output": combined_out if not ok else "",
    }


def run_pillar1_standalone_headers(root: Path, out: Path, cl_exe: str, jobs: int) -> dict:
    work_dir = safe_reset_dir(out, "standalone_headers")

    tasks: list[tuple[str, Path, list[Path], int]] = []
    module_summary: dict[str, dict] = {}
    idx = 0
    for spec in module_specs(root):
        pub, priv = collect_module_headers(root, spec)
        module_summary[spec["name"]] = {
            "public_count": len(pub),
            "passed": 0,
            "failed": 0,
            "leaks": 0,
            "private_excluded": sorted(priv),
            "failures": [],
        }
        for hdr in pub:
            idx += 1
            tasks.append((spec["name"], hdr, spec["includes"], idx))

    started = time.monotonic()
    results: list[dict] = []
    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        futs = [
            pool.submit(compile_single_header_msvc, cl_exe, root, mod, hdr, incs, work_dir, n)
            for mod, hdr, incs, n in tasks
        ]
        for fut in as_completed(futs):
            rec = fut.result()
            results.append(rec)
            ms = module_summary[rec["module"]]
            if rec["ok"]:
                ms["passed"] += 1
            else:
                ms["failed"] += 1
                ms["leaks"] += len(rec["leaks"])
                ms["failures"].append(rec)

    for ms in module_summary.values():
        ms["failures"].sort(key=lambda r: r["header"])
    results.sort(key=lambda r: (r["module"], r["header"]))

    # Also verify rhi.hpp under NOVA_SHIPPING=1 excludes null_device.hpp completely and has zero leaks.
    rhi_hdr = root / "engine/rendering/rhi/rhi.hpp"
    ship_probe = work_dir / "rhi_shipping_probe.cpp"
    ship_obj = work_dir / "rhi_shipping_probe.obj"
    ship_dep = work_dir / "rhi_shipping_probe.deps.json"
    ship_null_leaked = True
    ship_header_seen = False
    ship_leaks: list[str] = []
    ship_res = {"returncode": -1, "stdout": "", "stderr": "", "timed_out": False, "error": ""}
    try:
        safe_write_text(ship_probe, f'#include "{rhi_hdr.as_posix()}"\n')
        ship_res = run_command_safe(
            [
                cl_exe, "/nologo", "/std:c++20", "/permissive-", "/utf-8", "/W4", "/WX",
                "/GR-", "/EHs-c-", "/fp:precise", "/Zc:__cplusplus", "/DNOVA_SHIPPING=1",
                "/c", f"/I{root / 'engine/rendering/rhi'}", f"/I{root / 'engine/foundation'}",
                f"/Fo{ship_obj}", "/sourceDependencies", str(ship_dep), str(ship_probe),
            ],
            timeout=DEFAULT_SUBPROCESS_TIMEOUT_SEC,
        )
        if ship_res["returncode"] == 0 and not ship_res["timed_out"] and ship_dep.is_file() and not is_reparse_or_symlink(ship_dep):
            try:
                ship_incs = json.loads(ship_dep.read_text(encoding="utf-8-sig")).get("Data", {}).get("Includes", [])
                if isinstance(ship_incs, list):
                    ship_null_leaked = any("null_device.hpp" in str(p).replace("\\", "/").lower() for p in ship_incs)
                    rhi_resolved = os.path.normcase(str(rhi_hdr.resolve()))
                    ship_header_seen = any(
                        os.path.exists(p) and os.path.normcase(str(Path(p).resolve())) == rhi_resolved
                        for p in ship_incs
                    )
                    ship_leaks = inspect_transitive_deps(ship_incs, root)
            except (OSError, json.JSONDecodeError):
                ship_leaks = ["INVALID_SOURCE_DEPENDENCIES_JSON"]
    finally:
        ship_probe.unlink(missing_ok=True)
        ship_obj.unlink(missing_ok=True)
        ship_dep.unlink(missing_ok=True)
    shipping_rhi_check = {
        "exit_code": ship_res["returncode"],
        "null_device_excluded": (
            ship_res["returncode"] == 0
            and not ship_res["timed_out"]
            and not ship_null_leaked
            and ship_header_seen
            and not ship_leaks
        ),
        "leaks": ship_leaks,
    }

    total = len(results)
    passed = sum(1 for r in results if r["ok"])
    failed = total - passed
    total_leaks = sum(len(r["leaks"]) for r in results)
    all_ok = (failed == 0 and total > 0 and shipping_rhi_check["null_device_excluded"])
    return {
        "status": "PASS" if all_ok else "FAIL",
        "compiler": cl_exe,
        "flags": "/std:c++20 /permissive- /utf-8 /W4 /WX /GR- /EHs-c- /fp:precise /Zc:__cplusplus",
        "seconds": round(time.monotonic() - started, 3),
        "total_public_headers": total,
        "passed": passed,
        "failed": failed,
        "total_leaks": total_leaks,
        "rhi_shipping_null_excluded": shipping_rhi_check,
        "modules": module_summary,
        "failures": [r for r in results if not r["ok"]],
    }


def dumpbin_dependents(dumpbin_exe: str, binary: Path) -> list[str]:
    if is_reparse_or_symlink(binary) or not binary.is_file():
        raise RuntimeError(f"Refusing to run dumpbin on non-regular or symlink/junction binary: {binary}")
    res = run_command_safe(
        [dumpbin_exe, "/nologo", "/dependents", str(binary)],
        timeout=SHORT_SUBPROCESS_TIMEOUT_SEC,
    )
    if res["returncode"] != 0 or res["timed_out"]:
        raise RuntimeError(f"dumpbin failed on {binary}: {res['error']}\n{res['stdout']}\n{res['stderr']}")
    return sorted({
        line.strip()
        for line in res["stdout"].splitlines()
        if line[:1].isspace() and line.strip().lower().endswith(".dll")
    })


def audit_msvc_map(map_path: Path, extra_forbidden: tuple[str, ...] = ()) -> dict:
    if is_reparse_or_symlink(map_path) or not map_path.is_file():
        raise RuntimeError(f"Refusing to read non-regular or symlink/junction map file: {map_path}")
    text = map_path.read_text(encoding="utf-8", errors="replace")
    lower = text.lower()
    archives = sorted({
        m.group(1) if m.group(1).endswith(".lib") else m.group(1) + ".lib"
        for m in re.finditer(r"(?:^|\s)([\w.+-]+):\S+\.obj\b", lower)
    })
    forbidden = (*FORBIDDEN_LINK_TOKENS, *extra_forbidden)
    hits = sorted({
        f"{tok} in {arc}"
        for arc in archives
        for tok in forbidden
        if tok in arc
    })
    return {
        "map": str(map_path),
        "bytes": len(text),
        "archives": archives,
        "forbidden_hits": hits,
    }


def run_pillar2_consumers_and_headless(
    root: Path, out: Path, cl_exe: str, dumpbin_exe: str, cmake_exe: str, jobs: int
) -> dict:
    build_dir = safe_reset_dir(out, "msvc_core_build")
    logs = safe_ensure_dir(out, "logs")

    def run_step(name: str, cmd: list[str], cwd: Path = root) -> dict:
        t0 = time.monotonic()
        res = run_command_safe(cmd, cwd=cwd, timeout=BUILD_SUBPROCESS_TIMEOUT_SEC)
        safe_write_text(
            logs / f"{name}.log",
            f"cmd: {' '.join(cmd)}\nexit: {res['returncode']}\ntimed_out: {res['timed_out']}\n"
            f"error: {res['error']}\n--- stdout ---\n{res['stdout']}\n--- stderr ---\n{res['stderr']}\n",
        )
        return {
            "name": name,
            "exit_code": res["returncode"],
            "timed_out": res["timed_out"],
            "seconds": round(time.monotonic() - t0, 3),
            "stdout_tail": res["stdout"].strip().splitlines()[-4:] if res["stdout"].strip() else [],
            "stderr_tail": res["stderr"].strip().splitlines()[-4:] if res["stderr"].strip() else [],
        }

    cfg_cmd = [
        cmake_exe,
        "-S", str(root),
        "-B", str(build_dir),
        "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DNOVA_BUILD_HEADLESS=ON",
        "-DNOVA_BUILD_RENDERING=ON",
        "-DNOVA_BUILD_UI=OFF",
        "-DNOVA_BUILD_DASCRIPT=OFF",
        "-DNOVA_ENABLE_SPINE=OFF",
        "-DNOVA_BUILD_RHI_BACKENDS=OFF",
        "-DBUILD_TESTING=ON",
        "-DNOVA_BUILD_FOUNDATION_TESTS=ON",
        "-DNOVA_BUILD_DIAGNOSTICS_TESTS=OFF",
        "-DNOVA_BUILD_VFX_TESTS=OFF",
    ]
    steps = [run_step("msvc_configure", cfg_cmd)]
    if steps[-1]["exit_code"] != 0:
        return {"status": "FAIL", "steps": steps}

    targets = [
        "nova_foundation",
        "nova_foundation_tests",
        "nova_platform_core",
        "nova_jobs",
        "nova_kernel",
        "nova_scene",
        "nova_diagnostics",
        "nova_headless_driver",
        "nova_headless",
        "nova_headless_tests",
        "nova_rhi",
        "nova_render_core",
        "nova_camera_2d",
        "nova_renderer_2d",
        "nova_vfx",
        "nova_rhi_purity_probe",
        "nova_render_core_purity_probe",
        "nova_renderer_2d_purity_probe",
    ]
    steps.append(run_step("msvc_build", [cmake_exe, "--build", str(build_dir), "--parallel", str(jobs), "--target", *targets]))
    if steps[-1]["exit_code"] != 0:
        return {"status": "FAIL", "steps": steps}

    # Run built purity probes + foundation/headless tests.
    probe_exes = [
        ("nova_foundation_tests", build_dir / "bin/nova_foundation_tests.exe"),
        ("nova_headless_tests", build_dir / "shells/headless/nova_headless_tests.exe"),
        ("nova_rhi_purity_probe", build_dir / "bin/nova_rhi_purity_probe.exe"),
        ("nova_render_core_purity_probe", build_dir / "bin/nova_render_core_purity_probe.exe"),
        ("nova_renderer_2d_purity_probe", build_dir / "bin/nova_renderer_2d_purity_probe.exe"),
    ]
    probe_results: dict[str, dict] = {}
    for pname, ppath in probe_exes:
        probe_results[pname] = run_step(f"run_{pname}", [str(ppath)], cwd=build_dir)

    # Run official cmake/check_foundation_links.py --platform windows.
    fl_work = safe_reset_dir(out, "foundation_links_work")
    fl_res = run_step(
        "check_foundation_links",
        [
            sys.executable, "-B", str(root / "cmake/check_foundation_links.py"),
            "--root", str(root),
            "--platform", "windows",
            "--compiler", cl_exe,
            "--map", str(build_dir / "nova_foundation_tests.map"),
            "--binary", str(build_dir / "bin/nova_foundation_tests.exe"),
            "--work-dir", str(fl_work),
        ],
    )

    # Build and link two independent external minimal consumers (zero STL, /W4 /WX /GR- /EHs-c-).
    cons_dir = safe_reset_dir(out, "minimal_consumers")

    headless_cpp = cons_dir / "minimal_headless_consumer.cpp"
    safe_write_text(
        headless_cpp,
        '#include "foundation.hpp"\n'
        '#include "host.hpp"\n'
        '#include "kernel.hpp"\n'
        '#include "world/world.hpp"\n'
        '#include "diagnostics.hpp"\n'
        '#include <stdio.h>\n'
        'int main() {\n'
        '    nova::HeapAllocator heap;\n'
        '    const char* tag = nova::FoundationVersionTag();\n'
        '    nova::SceneWorld world(UINT64_C(1), heap.Context(), 16u);\n'
        '    const auto initRes = world.Initialize();\n'
        '    const char* lvl = nova::diag::LogLevelName(nova::diag::LogLevel::Info);\n'
        '    char buf[64]{};\n'
        '    const size_t n = nova::diag::RedactText(nova::StringView("token=secret"), buf, sizeof(buf));\n'
        '    const bool ok = (tag != nullptr) && initRes.IsOk() && (world.Key() == 1u) && (lvl != nullptr) && (n > 0u);\n'
        '    printf("MINIMAL_HEADLESS_CONSUMER %s key=%llu\\n", ok ? "PASS" : "FAIL", static_cast<unsigned long long>(world.Key()));\n'
        '    return ok ? 0 : 1;\n'
        '}\n',
    )

    core2d_cpp = cons_dir / "minimal_core2d_consumer.cpp"
    safe_write_text(
        core2d_cpp,
        '#include "foundation.hpp"\n'
        '#include "rhi.hpp"\n'
        '#include "core/core.hpp"\n'
        '#include "renderer2d.hpp"\n'
        '#include "shader/shader.hpp"\n'
        '#include "vfx.hpp"\n'
        '#include "diagnostics.hpp"\n'
        '#include <stdio.h>\n'
        'int main() {\n'
        '    nova::HeapAllocator heap;\n'
        '    const nova::AllocatorContext alloc = heap.Context();\n'
        '    nova::rhi::DeviceDesc desc{};\n'
        '    auto devRes = nova::rhi::NullDevice::Create(alloc, desc);\n'
        '    if (devRes.IsErr()) return 2;\n'
        '    nova::vfx::VfxSystem vfx;\n'
        '    const auto vfxInit = vfx.Initialize(alloc, nova::rhi::NullDevice::NullCaps(), 8u);\n'
        '    nova::shader::ShaderLibrary shaders;\n'
        '    nova::shader::ShaderLibraryConfig scfg{};\n'
        '    const auto shInit = shaders.Initialize(alloc, *devRes.Value(), scfg);\n'
        '    nova::render::Graphics2D g2d;\n'
        '    const bool ok = (nova::FoundationVersionTag() != nullptr) && vfxInit.IsOk() && vfx.IsInitialized() && shInit.IsOk();\n'
        '    vfx.Shutdown();\n'
        '    shaders.Shutdown();\n'
        '    devRes.Value().Reset();\n'
        '    const bool zeroLeaks = (heap.ActiveBytes() == 0u);\n'
        '    printf("MINIMAL_CORE2D_CONSUMER %s activeBytes=%llu\\n", (ok && zeroLeaks) ? "PASS" : "FAIL", static_cast<unsigned long long>(heap.ActiveBytes()));\n'
        '    return (ok && zeroLeaks) ? 0 : 1;\n'
        '}\n',
    )

    build_dir_resolved = build_dir.resolve()

    def find_lib(name: str) -> Path:
        matches: list[Path] = []
        for dirpath, dirnames, filenames in os.walk(build_dir, topdown=True, followlinks=False):
            cur = Path(dirpath)
            dirnames.sort(key=lambda s: (s.lower(), s))
            for d in list(dirnames):
                if is_reparse_or_symlink(cur / d):
                    dirnames.remove(d)
            for fname in sorted(filenames, key=lambda s: (s.lower(), s)):
                if fname.lower() == f"{name.lower()}.lib":
                    cand = cur / fname
                    if not is_reparse_or_symlink(cand) and _is_strictly_within(cand.resolve(), build_dir_resolved):
                        matches.append(cand)
        if not matches:
            raise RuntimeError(f"built static library not found: {name}.lib in {build_dir}")
        matches.sort(key=lambda p: p.as_posix().lower())
        return matches[0]

    e = root / "engine"
    headless_exe = cons_dir / "minimal_headless_consumer.exe"
    headless_map = cons_dir / "minimal_headless_consumer.map"
    headless_libs = [find_lib(n) for n in ("nova_headless_driver", "nova_kernel", "nova_jobs", "nova_platform_core", "nova_scene", "nova_diagnostics", "nova_foundation")]
    headless_build = run_step(
        "build_minimal_headless_consumer",
        [
            cl_exe, "/nologo", "/std:c++20", "/permissive-", "/utf-8", "/W4", "/WX",
            "/GR-", "/EHs-c-", "/fp:precise", "/Zc:__cplusplus", "/O2", "/MD",
            f"/I{e / 'foundation'}", f"/I{e / 'platform/core'}",
            f"/I{e / 'kernel/core'}", f"/I{e / 'kernel/jobs'}",
            f"/I{e / 'scene'}", f"/I{e / 'diagnostics'}",
            str(headless_cpp),
            f"/Fo{cons_dir / 'minimal_headless_consumer.obj'}",
            f"/Fe{headless_exe}",
            "/link",
            f"/MAP:{headless_map}",
            *(str(lib) for lib in headless_libs),
        ],
        cwd=cons_dir,
    )
    headless_run = run_step("run_minimal_headless_consumer", [str(headless_exe)], cwd=cons_dir) if headless_build["exit_code"] == 0 else {"exit_code": -1}

    core2d_exe = cons_dir / "minimal_core2d_consumer.exe"
    core2d_map = cons_dir / "minimal_core2d_consumer.map"
    # Build nova_shader_runtime from engine/rendering/shader sources directly into an external static lib
    # (since root CMakeLists adds engine/rendering/shader via Runtime2D).
    shader_srcs = [
        e / "rendering/shader/shader_digest.cpp",
        e / "rendering/shader/shader_artifact.cpp",
        e / "rendering/shader/shader_inspector.cpp",
        e / "rendering/shader/warmup_manifest.cpp",
        e / "rendering/shader/shader_package.cpp",
        e / "rendering/shader/shader_pipeline_contract.cpp",
        e / "rendering/shader/material_binding.cpp",
        e / "rendering/shader/shader_runtime.cpp",
    ]
    core2d_libs = [find_lib(n) for n in ("nova_vfx", "nova_renderer_2d", "nova_camera_2d", "nova_render_core", "nova_rhi", "nova_diagnostics", "nova_kernel", "nova_jobs", "nova_platform_core", "nova_foundation")]
    core2d_build = run_step(
        "build_minimal_core2d_consumer",
        [
            cl_exe, "/nologo", "/std:c++20", "/permissive-", "/utf-8", "/W4", "/WX",
            "/GR-", "/EHs-c-", "/fp:precise", "/Zc:__cplusplus", "/O2", "/MD",
            f"/I{e / 'foundation'}", f"/I{e / 'platform/core'}",
            f"/I{e / 'kernel/core'}", f"/I{e / 'kernel/jobs'}",
            f"/I{e / 'rendering'}", f"/I{e / 'rendering/rhi'}",
            f"/I{e / 'rendering/renderer_2d'}", f"/I{e / 'camera/2d'}",
            f"/I{e / 'vfx'}", f"/I{e / 'vfx/data'}", f"/I{e / 'diagnostics'}",
            str(core2d_cpp),
            *(str(s) for s in shader_srcs),
            f"/Fo{cons_dir}\\",
            f"/Fe{core2d_exe}",
            "/link",
            f"/MAP:{core2d_map}",
            *(str(lib) for lib in core2d_libs),
        ],
        cwd=cons_dir,
    )
    core2d_run = run_step("run_minimal_core2d_consumer", [str(core2d_exe)], cwd=cons_dir) if core2d_build["exit_code"] == 0 else {"exit_code": -1}

    # Inspect PE DLL imports and link maps for headless shell & both minimal consumers.
    binary_audits = {}
    audit_targets = [
        ("nova_headless", build_dir / "shells/headless/nova_headless.exe", build_dir / "shells/headless/nova_headless.map", ("nova_rhi", "nova_renderer_2d", "nova_ui", "nova_vfx")),
        ("minimal_headless_consumer", headless_exe, headless_map, ("nova_rhi", "nova_renderer_2d", "nova_ui", "nova_vfx")),
        ("minimal_core2d_consumer", core2d_exe, core2d_map, ("nova_ui",)),
    ]
    all_audits_ok = True
    for label, exe_path, map_path, extra_forbid in audit_targets:
        if not exe_path.is_file() or not map_path.is_file():
            binary_audits[label] = {"status": "FAIL", "error": "missing exe or map"}
            all_audits_ok = False
            continue
        dlls = dumpbin_dependents(dumpbin_exe, exe_path)
        unexpected_dlls = [d for d in dlls if not ALLOWED_WINDOWS_CRT_RE.match(d)]
        map_audit = audit_msvc_map(map_path, extra_forbidden=extra_forbid)
        ok = (len(unexpected_dlls) == 0) and (len(map_audit["forbidden_hits"]) == 0) and (len(dlls) > 0)
        if not ok:
            all_audits_ok = False
        binary_audits[label] = {
            "status": "PASS" if ok else "FAIL",
            "binary": str(exe_path),
            "sha256": sha256_file(exe_path),
            "dll_imports": dlls,
            "unexpected_dlls": unexpected_dlls,
            "map_audit": map_audit,
        }

    all_ok = (
        all(s["exit_code"] == 0 for s in steps)
        and all(p["exit_code"] == 0 for p in probe_results.values())
        and fl_res["exit_code"] == 0
        and headless_build["exit_code"] == 0
        and headless_run["exit_code"] == 0
        and core2d_build["exit_code"] == 0
        and core2d_run["exit_code"] == 0
        and all_audits_ok
    )
    return {
        "status": "PASS" if all_ok else "FAIL",
        "steps": steps,
        "probes": probe_results,
        "check_foundation_links": fl_res,
        "minimal_headless_consumer": {"build": headless_build, "run": headless_run},
        "minimal_core2d_consumer": {"build": core2d_build, "run": core2d_run},
        "binary_audits": binary_audits,
    }


def run_pillar3_negative_stl_controls(root: Path, out: Path, cl_exe: str) -> dict:
    neg_dir = safe_reset_dir(out, "neg_stl_control")

    check_docs_mod = load_module("nova_check_docs_core19", root / "scripts/check_docs.py")
    check_fl_mod = load_module("nova_check_fl_core19", root / "cmake/check_foundation_links.py")

    cases: list[dict] = []

    def record(name: str, expected_reject: bool, violations: list[str], note: str = ""):
        sorted_viols = sorted(str(v) for v in violations)
        rejected = len(sorted_viols) > 0
        ok = (rejected == expected_reject)
        cases.append({
            "case": name,
            "expected_reject": expected_reject,
            "actual_rejected": rejected,
            "ok": ok,
            "violations": sorted_viols,
            "note": note,
        })

    # 1. Synthetic .hpp containing #include <vector> + std::vector
    syn_hpp = neg_dir / "bad_vector.hpp"
    safe_write_text(syn_hpp, "#pragma once\n#include <vector>\nstruct Bad { std::vector<int> items; };\n")
    record("check_docs_synthetic_hpp_vector", True, list(check_docs_mod.cpp_violations("engine/synthetic/bad_vector.hpp", syn_hpp.read_text(encoding="utf-8"))))

    # 2. Synthetic .cpp containing #include <string> + std::string + alias
    syn_cpp = neg_dir / "bad_string.cpp"
    safe_write_text(syn_cpp, "#include <string>\nusing AliasStr = std::string;\nAliasStr MakeName() { return {}; }\n")
    record("check_docs_synthetic_cpp_string", True, list(check_docs_mod.cpp_violations("engine/synthetic/bad_string.cpp", syn_cpp.read_text(encoding="utf-8"))))

    # 3. Synthetic .cpp containing using namespace std + std::unique_ptr
    syn_ns = neg_dir / "bad_ns_smartptr.cpp"
    safe_write_text(syn_ns, "#include <memory>\nusing namespace std;\nstd::unique_ptr<int> p;\n")
    record("check_docs_synthetic_ns_unique_ptr", True, list(check_docs_mod.cpp_violations("engine/synthetic/bad_ns_smartptr.cpp", syn_ns.read_text(encoding="utf-8"))))

    # 4. Positive control: ADR-0012 allowed language & thread primitives must PASS
    pos_hpp = neg_dir / "good_primitives.hpp"
    safe_write_text(
        pos_hpp,
        "#pragma once\n#include <atomic>\n#include <cstdint>\n#include <type_traits>\n#include <utility>\n"
        "#include <initializer_list>\n"
        "struct Good { std::atomic<uint32_t> n{0u}; void Set(uint32_t v) { n.store(std::move(v), std::memory_order_release); } };\n"
        "static_assert(std::is_trivially_copyable_v<uint32_t>);\n",
    )
    record("check_docs_positive_adr0012_primitives", False, list(check_docs_mod.cpp_violations("engine/synthetic/good_primitives.hpp", pos_hpp.read_text(encoding="utf-8"))))

    # 5. Full check_cpp tree scan: root third_party/<pkg>/ exempted, nested engine/third_party/ rejected, private bridge using std::vector rejected
    tree = neg_dir / "fake_repo"
    (tree / "third_party/FakeVendor/include").mkdir(parents=True)
    safe_write_text(tree / "third_party/FakeVendor/include/vendor.h", "#pragma once\n#include <vector>\nstruct V { std::vector<int> x; };\n")
    (tree / "engine/ui/private").mkdir(parents=True)
    safe_write_text(tree / "engine/ui/private/clean_bridge.cpp", '#include <FakeVendor/include/vendor.h>\nint OkBridge() { return 1; }\n')
    clean_viols = list(check_docs_mod.check_cpp(tree, {}))
    record("check_docs_tree_vendor_exempt_and_clean_bridge", False, clean_viols)

    safe_write_text(tree / "engine/ui/private/leaky_bridge.cpp", '#include <FakeVendor/include/vendor.h>\nstd::string BadLocal() { return {}; }\n')
    (tree / "engine/third_party/sneaky").mkdir(parents=True)
    safe_write_text(tree / "engine/third_party/sneaky/bypass.hpp", "#pragma once\n#include <vector>\n")
    dirty_viols = list(check_docs_mod.check_cpp(tree, {}))
    both_caught = any("leaky_bridge.cpp" in v for v in dirty_viols) and any("engine/third_party/sneaky/bypass.hpp" in v for v in dirty_viols)
    record("check_docs_tree_leaky_bridge_and_nested_third_party", True, dirty_viols if both_caught else [], note="both leaky private bridge and nested third_party bypass must be caught")

    # 6. cmake/check_foundation_links.py live self-test (transitive <vector> + godot::Object)
    fl_errs: list[str] = []
    fl_notes: list[str] = []
    check_fl_mod.run_checker_self_test(fl_errs, fl_notes)
    record("check_foundation_links_self_test", False, fl_errs, note="; ".join(fl_notes))

    # 7. Compiler-level MSVC /sourceDependencies negative controls (STL <vector> and OS <windows.h>)
    comp_neg = safe_reset_dir(neg_dir, "compiler_neg")
    for label, code in (
        ("msvc_deps_reject_stl_vector", "#pragma once\n#include <vector>\nstruct BadVec { int x; };\n"),
        ("msvc_deps_reject_os_windows_h", "#pragma once\n#include <windows.h>\nstruct BadWin { int x; };\n"),
    ):
        hdr = comp_neg / f"{label}.hpp"
        probe = comp_neg / f"{label}.cpp"
        obj = comp_neg / f"{label}.obj"
        dep = comp_neg / f"{label}.deps.json"
        safe_write_text(hdr, code)
        safe_write_text(probe, f'#include "{hdr.as_posix()}"\n')
        # Note: omit /WX on windows.h/STL synthetic negative control so the compiler completes and emits /sourceDependencies
        res = run_command_safe(
            [cl_exe, "/nologo", "/std:c++20", "/c", f"/Fo{obj}", "/sourceDependencies", str(dep), str(probe)],
            timeout=SHORT_SUBPROCESS_TIMEOUT_SEC,
        )
        leaks: list[str] = []
        if res["returncode"] == 0 and not res["timed_out"] and dep.is_file() and not is_reparse_or_symlink(dep):
            try:
                includes = json.loads(dep.read_text(encoding="utf-8-sig")).get("Data", {}).get("Includes", [])
                if isinstance(includes, list):
                    leaks = inspect_transitive_deps(includes, root)
            except (OSError, json.JSONDecodeError):
                leaks = []
        record(label, True, leaks[:5], note=f"cl_exit={res['returncode']}, leak_count={len(leaks)}")

    all_ok = all(c["ok"] for c in cases)
    return {
        "status": "PASS" if all_ok else "FAIL",
        "cases_total": len(cases),
        "cases_passed": sum(1 for c in cases if c["ok"]),
        "cases": cases,
    }


def run_pillar4_bridge_and_provenance_audit(root: Path) -> dict:
    """Audit own targets vs private bridges vs third-party provenance files."""
    root_resolved = root.resolve()
    checks: list[dict] = []

    def read_repo_text(rel_path: str) -> str:
        p = root / rel_path
        if is_reparse_or_symlink(p) or not p.is_file():
            return ""
        try:
            if not _is_strictly_within(p.resolve(), root_resolved):
                return ""
            return p.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""

    def read_repo_json(rel_path: str) -> dict:
        raw = read_repo_text(rel_path)
        if not raw:
            return {}
        try:
            parsed = json.loads(raw)
            return parsed if isinstance(parsed, dict) else {}
        except json.JSONDecodeError:
            return {}

    def check_pattern(label: str, rel_path: str, pattern: str):
        text = read_repo_text(rel_path)
        ok = bool(re.search(pattern, text, re.S))
        checks.append({"check": label, "file": rel_path, "ok": ok})

    check_pattern("nova_ui links rmlui_core strictly PRIVATE", "engine/ui/CMakeLists.txt",
                  r"target_link_libraries\s*\(\s*nova_ui\b.*?PRIVATE\s+rmlui_core")
    check_pattern("nova_dascript links daScript strictly PRIVATE LINK_ONLY", "engine/modules/dascript/CMakeLists.txt",
                  r"\$<LINK_ONLY:nova_das_full")
    check_pattern("nova_spine_bridge links nova_spine_vendor_42 strictly PRIVATE", "engine/extension/spine/CMakeLists.txt",
                  r"target_link_libraries\s*\(\s*nova_spine_bridge\s+PRIVATE\s+nova_spine_vendor_42")
    check_pattern("nova_spine_gate defaults NOVA_ENABLE_SPINE OFF", "engine/extension/spine/CMakeLists.txt",
                  r'option\s*\(\s*NOVA_ENABLE_SPINE\b.*?\bOFF\s*\)')
    check_pattern("nova_rhi_vulkan isolates VMA include SYSTEM PRIVATE", "engine/rendering/rhi/backends/vulkan/CMakeLists.txt",
                  r'target_include_directories\s*\(\s*nova_rhi_vulkan\s+SYSTEM\s+PRIVATE\s+"\$\{NOVA_VMA_INCLUDE\}"')
    check_pattern("nova_rhi_d3d12 links d3d12/dxgi/user32 strictly PRIVATE", "engine/rendering/rhi/backends/d3d12/CMakeLists.txt",
                  r"target_link_libraries\s*\(\s*nova_rhi_d3d12\s+PUBLIC\s+nova_rhi\s+PRIVATE\s+d3d12\s+dxgi\s+user32")

    # Verify third-party provenance ledgers exist and parse.
    notices_text = read_repo_text("THIRD_PARTY_NOTICES.md")
    for vendor in ("Godot Engine", "PCG32", "daScript", "RmlUi", "Vulkan Memory Allocator", "Slang", "PixiJS", "Spine Runtimes"):
        checks.append({
            "check": f"THIRD_PARTY_NOTICES traces {vendor}",
            "file": "THIRD_PARTY_NOTICES.md",
            "ok": vendor in notices_text,
        })
    sdata = read_repo_json("engine/foundation/upstream/sources.json")
    ldata = read_repo_json("probes/common/baseline.lock.json")
    checks.append({
        "check": "Godot commit pinned in engine/foundation/upstream/sources.json",
        "file": "engine/foundation/upstream/sources.json",
        "ok": sdata.get("godot", {}).get("commit") == "f62fdbde15035c5576dad93e586201f4d41ef0cb",
    })
    checks.append({
        "check": "daScript and RmlUi commits pinned in probes/common/baseline.lock.json",
        "file": "probes/common/baseline.lock.json",
        "ok": (
            ldata.get("dependencies", {}).get("daScript", {}).get("commit") == "886801f9d006a878deb83de86f73f02545459338"
            and ldata.get("dependencies", {}).get("RmlUi", {}).get("commit") == "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad"
        ),
    })

    return {
        "status": "PASS" if all(c["ok"] for c in checks) else "FAIL",
        "checks_total": len(checks),
        "checks_passed": sum(1 for c in checks if c["ok"]),
        "checks": checks,
    }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--jobs", type=int, default=min(8, max(2, os.cpu_count() or 4)))
    parser.add_argument("--skip-build", action="store_true", help="Skip Pillar 2 CMake build & minimal consumer link")
    args = parser.parse_args(argv)

    if args.jobs < 1:
        parser.error(f"--jobs must be >= 1, got {args.jobs}")
    try:
        out = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if is_reparse_or_symlink(out):
        parser.error(f"Output directory resolved to symlink or junction: {out}")

    cl_exe = shutil.which("cl")
    dumpbin_exe = shutil.which("dumpbin")
    cmake_exe = shutil.which("cmake")
    ninja_exe = shutil.which("ninja")
    if not cl_exe or not dumpbin_exe:
        print("ERROR: cl.exe / dumpbin.exe not found in PATH. Run from an MSVC x64 Developer Prompt (vcvars64.bat).", file=sys.stderr)
        return 2
    if not args.skip_build and (not cmake_exe or not ninja_exe):
        print("ERROR: cmake / ninja not found in PATH.", file=sys.stderr)
        return 2

    cl_ver = run_command_safe([cl_exe], timeout=PROBE_VERSION_TIMEOUT_SEC)
    banner_src = cl_ver["stderr"] or cl_ver["stdout"]
    cl_banner = banner_src.splitlines()[0].strip() if banner_src else "unknown"
    print(f"MSVC: {cl_banner}", flush=True)

    print("[1/4] Compiling all public headers standalone under MSVC /W4 /WX /GR- /EHs-c- + /sourceDependencies...", flush=True)
    p1 = run_pillar1_standalone_headers(REPO_ROOT, out, cl_exe, args.jobs)
    print(f"  Pillar 1: {p1['status']} ({p1['passed']}/{p1['total_public_headers']} headers, {p1['total_leaks']} leaks, {p1['seconds']}s)", flush=True)
    for mod_name, ms in p1["modules"].items():
        print(f"    - {mod_name:24s}: {ms['passed']}/{ms['public_count']} PASS (private excluded: {len(ms['private_excluded'])})", flush=True)
    if p1["failures"]:
        for f in p1["failures"][:10]:
            print(f"    FAIL {f['header']}: exit={f['exit_code']} leaks={f['leaks']} out={f['output'][:300]}", flush=True)

    if args.skip_build:
        p2 = {"status": "SKIPPED"}
    else:
        print("[2/4] Building core libs + minimal external consumers + headless isolation + purity probes...", flush=True)
        p2 = run_pillar2_consumers_and_headless(REPO_ROOT, out, cl_exe, dumpbin_exe, cmake_exe, args.jobs)
        print(f"  Pillar 2: {p2['status']}", flush=True)

    print("[3/4] Running negative STL detection & header-leak live controls...", flush=True)
    p3 = run_pillar3_negative_stl_controls(REPO_ROOT, out, cl_exe)
    print(f"  Pillar 3: {p3['status']} ({p3['cases_passed']}/{p3['cases_total']} controls)", flush=True)
    for c in p3["cases"]:
        print(f"    - {c['case']:48s}: {'PASS' if c['ok'] else 'FAIL'} (rejected={c['actual_rejected']}, expected={c['expected_reject']})", flush=True)

    print("[4/4] Auditing own-target / private-bridge / third-party provenance boundaries...", flush=True)
    p4 = run_pillar4_bridge_and_provenance_audit(REPO_ROOT)
    print(f"  Pillar 4: {p4['status']} ({p4['checks_passed']}/{p4['checks_total']} checks)", flush=True)

    overall = (
        p1.get("status") == "PASS"
        and p3.get("status") == "PASS"
        and p4.get("status") == "PASS"
        and (p2.get("status") == "SKIPPED" if args.skip_build else p2.get("status") == "PASS")
    )
    summary = {
        "result": "PASS" if overall else "FAIL",
        "compiler_banner": cl_banner,
        "output_root": str(out),
        "pillar1_standalone_headers": p1,
        "pillar2_minimal_consumers_headless": p2,
        "pillar3_negative_stl_controls": p3,
        "pillar4_bridge_and_provenance": p4,
    }
    summary_path = out / "core19_header_isolation_summary.json"
    safe_write_text(summary_path, json.dumps(summary, indent=2, ensure_ascii=False, sort_keys=True) + "\n")
    print("----", flush=True)
    print(f"Summary: {summary_path}", flush=True)
    print(f"RESULT {summary['result']}", flush=True)
    return 0 if overall else 1


if __name__ == "__main__":
    sys.exit(main())
