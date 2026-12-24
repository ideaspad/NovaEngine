"""End-to-end verification suite for TASK-005-10 (PKG-01..04, EXPORT-01..08, REL-01..04)."""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/packaging"
TEMPLATES = ROOT / "templates"
BUILDER = ROOT / "tools/project_builder"
CLI = BUILDER / "nova_build.py"

FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
CPP_TARGETS = ("nova_packaging_tests", "nova_packaging_purity_probe")
ALL_EXPORT_TARGETS = (
    ("web", "release-2d-web-static", "WebGL2"),
    ("macos", "release-2d-mobile", "Metal"),
    ("ios", "release-2d-mobile", "Metal"),
    ("windows", "release-2d-windows-static", "D3D12"),
    ("android", "release-2d-mobile", "Vulkan"),
    ("android", "release-2d-mobile", "GLES3"),
    ("headless", "headless", "None"),
)
INVALID_GRAPHICS_TARGETS = (
    ("android", "release-2d-mobile", None, "missing_backend"),
    ("android", "release-2d-mobile", "WebGL2", "unsupported_backend"),
    ("android", "release-2d-mobile", "gles3", "unsupported_backend"),
    ("windows", "release-2d-windows-static", "Vulkan", "unsupported_backend"),
    ("windows", "release-2d-web-static", None, "empty_target_profile_intersection"),
    ("web", "release-2d-web-static", "GLES3", "unsupported_backend"),
    ("ios", "release-2d-mobile", "Vulkan", "unsupported_backend"),
)
RETIRED_EXPORT_TARGETS = ("minigame_wx", "minigame_tt", "wechat", "douyin", "ohos", "harmonyos")
RETIRED_EXPORT_PROFILES = ("release-2d-minigame-static", "release-2d-minigame-source")


def export_flags(target: str, backend: str) -> tuple[str, ...]:
    if target == "web":
        return "--web-script-profile", "nano-aot"
    if target in ("android", "windows"):
        return "--backend", backend
    return ()


_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        pass
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            pass
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _is_fs_or_drive_root(path: Path) -> bool:
    if path == path.parent or not path.name:
        return True
    if path.anchor and path == Path(path.anchor):
        return True
    return len(path.parts) <= 1


def validate_output_dir(raw_output: Path | str, repo_root: Path) -> Path:
    text = os.fspath(raw_output)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if "\x00" in text or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError("--output contains NUL or control characters")

    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")

    non_drive_parts = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive_parts):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    probe = raw_path if raw_path.is_absolute() else (Path.cwd() / raw_path)
    if probe.parts:
        anchor_str = probe.anchor
        cur = Path(anchor_str) if anchor_str else Path()
        for part in probe.parts[1:] if anchor_str else probe.parts:
            if part == ".":
                continue
            if part == "..":
                cur = cur.parent
                continue
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except FileNotFoundError:
                cur_st = None
            except NotADirectoryError as exc:
                raise ValueError(f"--output traverses a non-directory path component: {cur}") from exc
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output exists or traverses a non-directory path: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_fs_or_drive_root(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")

    anchor = Path(abs_path.anchor) if abs_path.anchor else None
    for ancestor in (abs_path, *abs_path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    except NotADirectoryError as exc:
        raise ValueError(f"--output traverses a non-directory path: {abs_path}") from exc
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve(strict=False)
    if _is_fs_or_drive_root(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    try:
        st_res = os.lstat(resolved)
    except FileNotFoundError:
        st_res = None
    except NotADirectoryError as exc:
        raise ValueError(f"--output resolves through a non-directory path: {resolved}") from exc
    if st_res is not None and not stat.S_ISDIR(st_res.st_mode):
        raise ValueError(f"--output resolves to a non-directory: {resolved}")

    forbidden: list[Path] = [repo_root, repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        forbidden.extend((repo_root.parent, repo_root.parent.resolve()))
    for root in forbidden:
        for path_item in (abs_path, resolved):
            if path_item.is_relative_to(root):
                raise ValueError(f"--output must be outside repository root ({root}): {path_item}")
            if root.is_relative_to(path_item):
                raise ValueError(f"--output must not be an ancestor of repository root ({root}): {path_item}")

    return resolved


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    obj: dict[str, object] = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        obj[key] = value
    return obj


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON number not allowed: {token!r}")
    return value


def strict_json_loads(raw: str | bytes | bytearray):
    if isinstance(raw, (bytes, bytearray)):
        if b"\x00" in raw:
            raise ValueError("NUL byte not allowed in JSON input")
        try:
            text = raw.decode("utf-8", errors="strict")
        except UnicodeDecodeError as exc:
            raise ValueError("JSON payload is not valid UTF-8") from exc
    elif isinstance(raw, str):
        if "\x00" in raw:
            raise ValueError("NUL byte not allowed in JSON input")
        text = raw
    else:
        raise TypeError("JSON input must be str, bytes, or bytearray")
    return json.loads(
        text,
        parse_constant=_reject_json_constant,
        object_pairs_hook=_unique_json_object,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj, *, indent: int | None = 2, sort_keys: bool = False, ensure_ascii: bool = True) -> str:
    return json.dumps(obj, indent=indent, sort_keys=sort_keys, ensure_ascii=ensure_ascii, allow_nan=False)


def _validate_timeout(timeout: int | float) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd: list[str] | tuple[str, ...]) -> list[str]:
    if isinstance(cmd, (str, bytes)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    validated: list[str] = []
    for idx, item in enumerate(cmd):
        text = os.fspath(item) if isinstance(item, (str, os.PathLike)) else None
        if not isinstance(text, str) or "\x00" in text:
            raise ValueError(f"invalid subprocess command argument at index {idx}: {item!r}")
        if idx == 0 and not text.strip():
            raise ValueError("subprocess executable must be non-empty")
        validated.append(text)
    return validated


def _child_env(env: dict[str, str] | None = None) -> dict[str, str]:
    merged = dict(os.environ if env is None else env)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged


def extract_symbol_lines(nm_output: str) -> list[str]:
    names: list[str] = []
    for raw in nm_output.splitlines():
        line = raw.strip()
        if not line or line.endswith(":"):
            continue
        m = re.match(r"^(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(.+)$", line)
        if m:
            names.append(m.group(2))
    return names


def write_sample_project(project_dir: Path, overrides: dict | None = None) -> Path:
    if project_dir.exists():
        shutil.rmtree(project_dir)
    project_dir.mkdir(parents=True, exist_ok=True)
    (project_dir / "ui").mkdir()
    (project_dir / "ui" / "panel.rml").write_text(
        '<rml><head><link type="text/rcss" href="panel.rcss"/></head>'
        '<body><div id="status">Package probe</div></body></rml>', encoding="utf-8")
    (project_dir / "ui" / "panel.rcss").write_text("body { color: #ffffff; }\n", encoding="utf-8")
    (project_dir / "assets").mkdir()
    (project_dir / "assets" / "palette.json").write_text('{"color":"#ffffff"}\n', encoding="utf-8")
    (project_dir / "scripts").mkdir()
    (project_dir / "scripts" / "rules.das").write_text(
        "options gen2\nrequire nova_runtime2d\n\n[export]\ndef on_reset(var ctx: Runtime2DStepCtx) {\n"
        "    set_field(ctx, 1l, 0l)\n}\n\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
        "    set_field(ctx, 1l, get_field(ctx, 1l, 0l) + 1l)\n}\n",
        encoding="utf-8",
    )
    cfg = {
        "projectName": "PackageProbe",
        "gameId": "com.novaengine.packaging",
        "simulationMode": "script-driven",
        "entryScript": "scripts/rules.das",
        "channel": "local-verify",
        "uiRml": "ui/panel.rml",
        "uiRcss": "ui/panel.rcss",
        "requiredProjectFiles": ["scripts/rules.das", "ui/panel.rml", "ui/panel.rcss", "assets/palette.json"],
        "scenes": [{"path": "scenes/main_2d.scene", "components": ["Sprite2D", "Camera2D"]}],
        "stripPolicy": {"Sprite2D": "remove", "Camera2D": "remove"},
        "subpackages": [
            {"name": "palette", "assets": ["assets/palette.json"], "dependencies": ["bootstrap"]},
        ],
        "thirdPartyLicenses": [
            {"name": "nova_foundation", "license": "MIT (Godot Engine)", "origin": "in-repo"},
        ],
        "fontLicenses": [
            {"name": "DejaVuSans-Subset", "license": "Bitstream-Vera", "subsettingPermitted": True},
        ],
    }
    if overrides:
        cfg.update(overrides)
    (project_dir / "nova.project.json").write_text(
        strict_json_dumps(cfg, indent=2, sort_keys=True), encoding="utf-8", newline="\n"
    )
    return project_dir


def _discover_dotnet_emscripten() -> tuple[Path, Path, Path, Path | None] | None:
    """Locate .NET Emscripten SDK pack (emscripten, llvm_bin, binaryen, optional prebuilt cache)."""
    packs_root = Path(r"C:\Program Files\dotnet\packs")
    if not packs_root.is_dir():
        return None
    sdk_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64"), reverse=True)
    for sdk_dir in sdk_dirs:
        for ver_dir in sorted(sdk_dir.iterdir(), reverse=True):
            em_dir = ver_dir / "tools" / "emscripten"
            llvm_bin = ver_dir / "tools" / "bin"
            binaryen = ver_dir / "tools" if (ver_dir / "tools" / "bin" / "wasm-opt.exe").is_file() else (ver_dir / "tools" / "binaryen")
            if (em_dir / "em++.bat").is_file() and llvm_bin.is_dir():
                cache_name = sdk_dir.name.replace(".Sdk.", ".Cache.")
                cache_dir = packs_root / cache_name / ver_dir.name / "tools" / "emscripten" / "cache"
                return em_dir, llvm_bin, binaryen, (cache_dir if cache_dir.is_dir() else None)
    return None


def _parse_semver_tuple(text: str) -> tuple[int, int, int] | None:
    m = re.search(r"(\d+)\.(\d+)\.(\d+)", text)
    if not m:
        return None
    return int(m.group(1)), int(m.group(2)), int(m.group(3))


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        out = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out) or not out.is_dir():
        parser.error(f"--output must be a real directory: {out}")
    logs_dir = out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)

    tc_env = os.environ.get("NOVA_TOOLCHAIN_ROOT")
    toolchain = Path(tc_env) if tc_env else None
    paths: list[Path] = []
    if toolchain is not None:
        paths.extend([
            toolchain / "emsdk/install/emscripten",
            toolchain / "emsdk/install/bin",
            toolchain / "emsdk/upstream/emscripten",
            toolchain / "emsdk/upstream/bin",
        ])
        if (toolchain / "ninja.exe").is_file():
            paths.append(toolchain)

    dotnet_em = _discover_dotnet_emscripten()
    existing_path = os.environ.get("PATH", "")
    pre_path_parts = [str(candidate) for candidate in paths if candidate.is_dir()]
    pre_full_path = os.pathsep.join([*pre_path_parts, existing_path]) if pre_path_parts else existing_path
    em_config_override: str | None = None
    em_cache_override: str | None = None
    if shutil.which("em++", path=pre_full_path) is None and dotnet_em is not None:
        em_dir, llvm_bin, binaryen, prebuilt_cache = dotnet_em
        paths.extend([em_dir, llvm_bin, binaryen])
        node_bin = shutil.which("node", path=pre_full_path) or "node"
        cfg_file = out / "emconfig.py"
        cache_dir = prebuilt_cache or (out / "em_cache")
        if prebuilt_cache is None:
            cache_dir.mkdir(parents=True, exist_ok=True)
        cfg_lines = [
            f"LLVM_ROOT = r'{llvm_bin}'",
            f"BINARYEN_ROOT = r'{binaryen}'",
            f"NODE_JS = r'{node_bin}'",
            f"EMSCRIPTEN_ROOT = r'{em_dir}'",
            f"CACHE = r'{cache_dir}'",
        ]
        if prebuilt_cache is not None:
            cfg_lines.append("FROZEN_CACHE = True")
        cfg_file.write_text("\n".join(cfg_lines) + "\n", encoding="ascii")
        em_config_override = str(cfg_file)
        em_cache_override = str(cache_dir)

    path_parts = [str(candidate) for candidate in paths if candidate.is_dir()]
    full_path = os.pathsep.join([*path_parts, existing_path]) if path_parts else existing_path
    env = dict(os.environ, PATH=full_path, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    if em_config_override and not env.get("EM_CONFIG"):
        env["EM_CONFIG"] = em_config_override
    if em_cache_override and not env.get("EM_CACHE"):
        env["EM_CACHE"] = em_cache_override
        env["EM_FROZEN_CACHE"] = "1"
    if not env.get("EMSDK_PYTHON"):
        env["EMSDK_PYTHON"] = sys.executable

    require(shutil.which("node", path=full_path) is not None, "Missing 'node' on PATH (Node.js >= 20 required)")
    require(shutil.which("em++", path=full_path) is not None, "Missing 'em++' on PATH / NOVA_TOOLCHAIN_ROOT / dotnet Emscripten pack")

    def run(
        name: str,
        *args,
        cwd: Path | None = None,
        expect_fail: bool = False,
        timeout: int | float | None = None,
    ) -> tuple[int, str]:
        cmd = [str(a) for a in args]
        cmd[0] = shutil.which(cmd[0], path=full_path) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        argv_cmd = _validate_cmd(cmd)
        valid_timeout = _validate_timeout(
            timeout if timeout is not None else (900 if ("--compile-native" in argv_cmd or "unittest" in argv_cmd) else 300)
        )
        res = subprocess.run(
            argv_cmd,
            cwd=str(cwd or out),
            env=_child_env(env),
            shell=False,
            stdin=subprocess.DEVNULL,
            timeout=valid_timeout,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
        )
        (logs_dir / f"{name}.log").write_bytes(res.stdout)
        text = res.stdout.decode("utf-8", errors="replace").replace("\r", "").strip()
        if expect_fail:
            require(res.returncode != 0, f"{name} unexpectedly succeeded (expected non-zero exit):\n{text}")
        else:
            if res.returncode != 0:
                print(text[-4000:], flush=True)
                raise RuntimeError(f"{name} failed with exit code {res.returncode}")
        return res.returncode, text

    # ---- 1. Toolchain & Zero-STL static audit ----
    _, node_ver = run("node_version", "node", "--version")
    node_sv = _parse_semver_tuple(node_ver)
    require(node_sv is not None and node_sv >= (20, 0, 0), f"unexpected Node version (need >= 20.0.0): {node_ver}")
    _, emxx_ver = run("emxx_version", "em++", "--version")
    em_sv = _parse_semver_tuple(emxx_ver)
    require(em_sv is not None and em_sv >= (3, 1, 41), f"unexpected em++ version (need >= 3.1.41): {emxx_ver}")

    headers = sorted(MODULE.glob("*.hpp"))
    require(len(headers) == 6, f"expected 6 public headers in engine/packaging/, got {len(headers)}")
    cpp_sources = [
        *headers,
        *sorted(MODULE.glob("*.cpp")),
        *sorted(HERE.glob("*.hpp")),
        *sorted(HERE.glob("*.cpp")),
        *[p for p in TEMPLATES.rglob("*") if p.is_file() and (
            p.suffix in (".cpp", ".hpp", ".h", ".mm") or p.name.endswith((".cpp.tmpl", ".hpp.tmpl", ".mm.tmpl"))
        )],
    ]
    stl_re = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_[\w]+|nothrow|launder|isfinite|isnan)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|array|string|string_view|memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|thread|mutex)>"
    )
    for src in cpp_sources:
        require(not stl_re.search(src.read_text(encoding="utf-8")), f"forbidden STL usage in {src}")

    # ---- 2. Standalone header compilation on em++ 3.1.41 (ADR-0021) ----
    hdr_work = out / "standalone_headers"
    hdr_work.mkdir(exist_ok=True)
    for abi, compiler in (("wasm", "em++"),):
        includes = ["-I" + str(ROOT / "engine/packaging"), "-I" + str(ROOT / "engine/foundation")]
        for header in headers:
            tu = hdr_work / f"{abi}_{header.stem}.cpp"
            tu.write_text(f'#include "{header.name}"\n', encoding="utf-8")
            _, trace = run(
                f"hdr_{abi}_{header.stem}",
                compiler, *FLAGS, *includes, "-H", "-c", tu, "-o", hdr_work / f"{abi}_{header.stem}.o",
            )
            require(
                not re.search(
                    r"[/\\](?:windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*)|"
                    r"[/\\]engine[/\\](?:renderer_2d|render_core|scene|camera|scripting|ui|platform|kernel|rhi|vfx|save)[/\\]",
                    trace, re.I,
                ),
                f"forbidden transitive include in {header.name} ({abi})",
            )

    # ---- 3. Emscripten WASM build (CMake+Ninja or direct em++ fallback) & runtime verification (REL-01..04) ----
    em_toolchain = None
    if toolchain is not None:
        for cand in (
            toolchain / "emsdk/install/emscripten/cmake/Modules/Platform/Emscripten.cmake",
            toolchain / "emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake",
        ):
            if cand.is_file():
                em_toolchain = cand
                break
    has_cmake_ninja = (
        shutil.which("cmake", path=full_path) is not None
        and shutil.which("ninja", path=full_path) is not None
    )
    nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=full_path) else "emnm"
    ar_tool = "emar" if shutil.which("emar", path=full_path) else "llvm-ar"
    det_outputs: dict[str, list[str]] = {"wasm": []}
    for abi in ("wasm",):
        bdir = out / f"build_{abi}"
        if bdir.exists():
            shutil.rmtree(bdir)
        bdir.mkdir(parents=True, exist_ok=True)
        if has_cmake_ninja:
            if em_toolchain is not None:
                prefix = []
                extra = [f"-DCMAKE_TOOLCHAIN_FILE={em_toolchain.as_posix()}"]
            else:
                prefix = ["emcmake"]
                extra = []
            run(
                f"cmake_cfg_{abi}",
                *prefix, "cmake", "-G", "Ninja", "-S", MODULE, "-B", bdir,
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *extra,
            )
            run(f"cmake_build_{abi}", "cmake", "--build", bdir, "--target", *CPP_TARGETS, "--parallel",
                os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or "6", "--verbose")

            direct_links = (bdir / "links.txt").read_text(encoding="utf-8").strip()
            require(direct_links == "nova_foundation", f"{abi} nova_packaging direct links != nova_foundation: {direct_links}")

            cmds = strict_json_loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
            own = [c for c in cmds if any(Path(c["file"]).resolve().is_relative_to(d) for d in (MODULE, HERE))]
            require(len(own) == 7, f"expected 7 own TUs in {abi}, got {len(own)}")
            for item in own:
                tokens = item["command"].split()
                require(all(f in tokens for f in FLAGS), f"missing required compile flags in {item['file']}")
        else:
            # Direct em++ + emar/llvm-ar fallback when cmake/ninja are unavailable on host.
            cmake_txt = (MODULE / "CMakeLists.txt").read_text(encoding="utf-8")
            require(
                "target_link_libraries(nova_packaging PUBLIC nova_foundation)" in cmake_txt,
                "engine/packaging/CMakeLists.txt must link ONLY nova_foundation",
            )
            inc_flags = ["-I" + str(ROOT / "engine/foundation"), "-I" + str(MODULE)]
            pkg_srcs = [
                MODULE / "crypto_verify.cpp",
                MODULE / "update_policy.cpp",
                MODULE / "paired_commit.cpp",
                MODULE / "platform_extension.cpp",
                MODULE / "release_checklist.cpp",
            ]
            fnd_obj = bdir / "nova_foundation.o"
            run(f"direct_cc_{abi}_foundation", "em++", *FLAGS, *inc_flags, "-c", ROOT / "engine/foundation/nova_foundation.cpp", "-o", fnd_obj)
            pkg_objs: list[Path] = []
            for s in pkg_srcs:
                obj = bdir / f"{s.stem}.o"
                run(f"direct_cc_{abi}_{s.stem}", "em++", *FLAGS, *inc_flags, "-c", s, "-o", obj)
                pkg_objs.append(obj)
            run(f"direct_ar_{abi}_packaging", ar_tool, "rcs", bdir / "libnova_packaging.a", *pkg_objs)
            run(f"direct_ar_{abi}_foundation", ar_tool, "rcs", bdir / "libnova_foundation.a", fnd_obj)
            link_common = [
                "-O2",
                "-sENVIRONMENT=node",
                "-sWASM_ASYNC_COMPILATION=0",
                "-sEXIT_RUNTIME=1",
                "-sSTACK_OVERFLOW_CHECK=2",
                "-sALLOW_MEMORY_GROWTH=1",
            ]
            for target_name, src_file in (
                ("nova_packaging_tests", HERE / "test_packaging_runtime.cpp"),
                ("nova_packaging_purity_probe", HERE / "purity_probe.cpp"),
            ):
                t_obj = bdir / f"{target_name}.o"
                run(f"direct_cc_{abi}_{target_name}", "em++", *FLAGS, *inc_flags, "-c", src_file, "-o", t_obj)
                run(
                    f"direct_link_{abi}_{target_name}",
                    "em++",
                    t_obj,
                    bdir / "libnova_packaging.a",
                    bdir / "libnova_foundation.a",
                    *link_common,
                    f"-Wl,-Map={(bdir / f'{target_name}.map').as_posix()}",
                    "-o",
                    bdir / f"{target_name}.js",
                )

        _, lib_syms_raw = run(f"syms_{abi}", nm_tool, "-C", bdir / "libnova_packaging.a")
        lib_syms = extract_symbol_lines(lib_syms_raw)
        require(
            not any(re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", s) for s in lib_syms),
            f"forbidden STL symbol in {abi}/libnova_packaging.a",
        )

        for target in CPP_TARGETS:
            exe = bdir / (target + ".js")
            _, text = run(f"run_{abi}_{target}", "node", exe)
            print(f"[{abi}] {text}", flush=True)
            _, text_repeat = run(f"run_{abi}_{target}_repeat", "node", exe)
            require(text == text_repeat, f"{abi}/{target} non-deterministic repeat output")
            det_outputs[abi].append(text)

            lmap = (bdir / f"{target}.map").read_text(errors="replace")
            require(
                not re.search(r"libnova_(?:renderer_2d|render_core|scene|camera_2d|kernel|platform_core|ui|script|rhi|vfx|save)\.a\(|vulkan-1|opengl32|glfw|SDL2", lmap, re.I),
                f"{abi}/{target} link map contains forbidden dependency",
            )
            js = "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
            _, wimp_raw = run(f"imports_{abi}_{target}", "node", "-e", js, exe.with_suffix(".wasm"))
            wimp = strict_json_loads(wimp_raw)
            allowed_wasm = {
                "exit", "__assert_fail", "__handle_stack_overflow", "emscripten_memcpy_big",
                "emscripten_memcpy_js", "_emscripten_memcpy_js",
                "emscripten_resize_heap", "emscripten_notify_memory_growth",
                "proc_exit", "_abort_js", "fd_write", "fd_close", "fd_seek",
            }
            require(
                all(i["module"] in ("env", "wasi_snapshot_preview1") and i["name"] in allowed_wasm for i in wimp),
                f"{abi}/{target} unexpected wasm imports: {wimp}",
            )

            if target == "nova_packaging_tests":
                require(re.search(r"NOVA_PACKAGING_TESTS tag=nova_packaging/0\.4-rel groups=6 checks=\d+ failures=0 leaks=0", text) is not None,
                        f"{abi} runtime test output mismatch: {text}")
            else:
                require(re.search(r"NOVA_PACKAGING_PURITY tag=nova_packaging/0\.4-rel sha8=[0-9a-f]{8} ios_verdict=uncertified leaks=0 ok", text) is not None,
                        f"{abi} purity probe output mismatch: {text}")

    # ---- 4. Python unit tests ----
    run("python_unit_tests", sys.executable, "-B", "-m", "unittest", str(BUILDER / "test_project_builder.py"), "-v", cwd=ROOT)
    run("python_sdk_pack_tests", sys.executable, "-B", "-m", "unittest", str(BUILDER / "test_sdk_pack.py"), "-v", cwd=ROOT)

    # ---- 5. End-to-end CLI verification (PKG-01..04, EXPORT-01..08, REL-04) ----
    sample_proj = write_sample_project(out / "sample_project")
    signing_key = out / "local_signing_key.json"
    secret_seed = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
    signing_key.write_text(strict_json_dumps({"keyId": 1, "seedHex": secret_seed}, indent=None), encoding="utf-8")

    # Export all configured targets!
    exported_manifests: list[Path] = []
    exported_dirs: dict[str, Path] = {}
    build_ids = {}
    for target, profile, backend in ALL_EXPORT_TARGETS:
        label = "android_gles3" if backend == "GLES3" else target
        tdir = out / "exports" / label
        stage_log_dir = out / "stage_logs" / label
        extra_flags = export_flags(target, backend)
        _, exp_out = run(
            f"export_{label}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj,
            "--target", target,
            "--profile", profile,
            *extra_flags,
            "--out", tdir,
            "--signing-key", signing_key,
            "--stage-logs-dir", stage_log_dir,
        )
        exp_json = strict_json_loads(exp_out)
        require(exp_json["ok"] and exp_json["stagesCompleted"] == 9, f"export {target} did not complete 9 stages")
        manifest_path = tdir / "build-manifest.json"
        exported_manifests.append(manifest_path)
        exported_dirs[label] = tdir
        manifest = strict_json_loads(manifest_path.read_bytes())
        build_ids[label] = manifest["buildId"]
        require(manifest["target"] == target and manifest["profile"] == profile
                and manifest["capabilityTable"]["gpuBackend"] == backend,
                f"Wrong graphics profile in signed template {label}")
        require(manifest["delivery"]["kind"] == "template" and not manifest["delivery"]["compiled"],
                f"Template claimed compiled output for {label}")

        # Validate every exported manifest via CLI
        _, val_out = run(f"validate_{label}", sys.executable, "-B", CLI, "validate", "--manifest", manifest_path, "--strict-licenses")
        val_json = strict_json_loads(val_out)
        require(val_json["ok"] and val_json["signatureVerified"], f"validate {target} failed: {val_json}")

        # Verify .build_stages is kept out of release dir & secret seed NEVER leaked into stage logs or manifest!
        require(not (tdir / ".build_stages").exists(), f".build_stages leaked inside release package for {target}")
        require(secret_seed not in manifest_path.read_text(encoding="utf-8"), f"secret leaked into {target} manifest")
        for log_file in stage_log_dir.rglob("*"):
            if log_file.is_file():
                require(secret_seed not in log_file.read_text(encoding="utf-8"), f"secret leaked into {log_file}")

    require(build_ids["android"] != build_ids["android_gles3"], "Android backends shared a build identity")
    # ADR-0026 restores Windows/D3D12. The old Windows/Web profile request remains invalid.
    for target, profile, backend, code in INVALID_GRAPHICS_TARGETS:
        flags = ["--backend", backend] if backend else []
        prior = exported_dirs["windows"]
        before = {p.relative_to(prior): p.read_bytes() for p in prior.rglob("*") if p.is_file()}
        rc, error = run(
            f"adr0026_neg_{target}_{backend or 'implicit'}", sys.executable, "-B", CLI, "export",
            "--project", sample_proj, "--target", target, "--profile", profile, *flags,
            "--out", prior, expect_fail=True,
        )
        info = strict_json_loads(error)
        require(rc == 2 and info["stage"] == "01_validate_config" and info["code"] == code,
                f"Unexpected graphics rejection for {target}/{backend}: {error}")
        require(before == {p.relative_to(prior): p.read_bytes() for p in prior.rglob("*") if p.is_file()},
                f"Invalid {target}/{backend} request changed signed template")

    # ADR-0020 and ADR-0024 retired targets and profiles still fail before publication.
    for retired_target in RETIRED_EXPORT_TARGETS:
        sentinel_dir = out / "neg_retired" / retired_target
        sentinel_dir.mkdir(parents=True, exist_ok=True)
        sentinel_file = sentinel_dir / "keep.txt"
        sentinel_file.write_text("preserve-existing-dir\n", encoding="utf-8")
        rc, ret_out = run(
            f"adr0020_neg_retired_target_{retired_target}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj, "--target", retired_target, "--profile", "release-2d-web-static",
            "--out", sentinel_dir, expect_fail=True,
        )
        ret_json = strict_json_loads(ret_out)
        require(rc == 2 and not ret_json.get("ok") and ret_json.get("code") == "retired_target_adr0020",
                f"ADR-0020 expected retired_target_adr0020 for {retired_target}: rc={rc} out={ret_out}")
        require(sentinel_file.read_text(encoding="utf-8") == "preserve-existing-dir\n",
                f"ADR-0020 retired target {retired_target} modified existing output dir")

    for retired_profile in RETIRED_EXPORT_PROFILES:
        rc, ret_out = run(
            f"adr0020_neg_retired_profile_{retired_profile}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj, "--target", "web", "--profile", retired_profile,
            "--out", out / "neg_retired" / retired_profile, expect_fail=True,
        )
        ret_json = strict_json_loads(ret_out)
        require(rc == 2 and not ret_json.get("ok") and ret_json.get("code") == "retired_profile_adr0020",
                f"ADR-0020 expected retired_profile_adr0020 for {retired_profile}: rc={rc} out={ret_out}")

    # Missing required project dependency negative test on formal Web export
    bad_dep_proj = write_sample_project(out / "neg_missing_dep")
    (bad_dep_proj / "assets" / "palette.json").unlink()
    run("export01_neg_missing_dep", sys.executable, "-B", CLI, "export",
        "--project", bad_dep_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--out", out / "neg_missing_dep_out", expect_fail=True)

    # EXPORT-02: Web static profile refuses dynamic script loading & agrees with manifest
    web_dir = exported_dirs["web"]
    web_manifest = strict_json_loads((web_dir / "build-manifest.json").read_text(encoding="utf-8"))
    require(bool(re.fullmatch(r"[0-9a-f]{64}", web_manifest.get("apiSchemaSha256", ""))),
            f"C19-01 missing/invalid apiSchemaSha256 in web manifest: {web_manifest.get('apiSchemaSha256')}")
    require(web_manifest["apiSchemaSha256"] != web_manifest["schemaHash"],
            "C19-01 apiSchemaSha256 must be distinct from project config schemaHash")
    web_check_js = (
        "const fs=require('fs');"
        "const host=require(process.argv[1]);"
        "const manifest=JSON.parse(fs.readFileSync(process.argv[2],'utf8'));"
        "const ag=host.verifyCapabilityAgreement(manifest);"
        "const dyn=host.tryLoadDynamicScript(manifest,'hot_b.das');"
        "if(!ag.ok||dyn.loaded||(dyn.reason!=='dynamic_script_refused_by_nano_aot_profile'&&dyn.reason!=='dynamic_script_refused_by_static_profile')){process.exit(2);}"
        "console.log(JSON.stringify({agreement:ag,dynamicRefusal:dyn}));"
    )
    run("export02_web_capability_check", "node", "-e", web_check_js, web_dir / "nova_web_host.js", web_dir / "build-manifest.json")

    # C22-01 negative CLI check: missing simulationMode & default-sandbox rejected without touching output
    no_sim_proj = write_sample_project(out / "neg_no_sim")
    no_sim_cfg = strict_json_loads((no_sim_proj / "nova.project.json").read_text(encoding="utf-8"))
    no_sim_cfg.pop("simulationMode", None)
    (no_sim_proj / "nova.project.json").write_text(strict_json_dumps(no_sim_cfg, indent=2), encoding="utf-8")
    _, neg_no_sim_out = run("c22_neg_missing_sim_mode", sys.executable, "-B", CLI, "export",
                            "--project", no_sim_proj, "--target", "web", "--profile", "release-2d-web-static",
                            "--web-script-profile", "nano-aot", "--out", out / "neg_no_sim_out", expect_fail=True)
    require("missing_simulation_mode" in neg_no_sim_out, f"C22-01 missing simulationMode mismatch: {neg_no_sim_out}")

    # EXPORT-04: macOS & iOS Metal + AOT capability matrix & missing Apple signing/Xcode gap
    ios_manifest = strict_json_loads((exported_dirs["ios"] / "build-manifest.json").read_text(encoding="utf-8"))
    macos_manifest = strict_json_loads((exported_dirs["macos"] / "build-manifest.json").read_text(encoding="utf-8"))
    require(ios_manifest["appleCapabilities"]["strictlyNoJit"] and not ios_manifest["appleCapabilities"]["jitAllowed"],
            "EXPORT-04 iOS must strictly forbid JIT")
    require(ios_manifest["appleCapabilities"]["gpuBackend"] == "Metal" and macos_manifest["appleCapabilities"]["gpuBackend"] == "Metal",
            "EXPORT-04 macOS/iOS must use Metal")
    require(len(ios_manifest["environmentGaps"]) >= 1 and len(macos_manifest["environmentGaps"]) >= 1,
            "EXPORT-04 missing Xcode/Apple signing must be explicitly listed")

    # EXPORT-05: Template-only Android/Web exports emit zero fake .so/.wasm stubs; wrong-ABI .so injection rejected
    require(not list(exported_dirs["web"].rglob("*.wasm")), "G12 template-only Web export must not emit fake .wasm stub")
    for label in ("android", "android_gles3"):
        require(not list(exported_dirs[label].rglob("*.so")), f"G12 fake native library in {label} template")
    require((exported_dirs["web"] / "content" / "cooked" / "cooked_manifest.json").is_file(),
            "G12 Web export missing nova_baker CookedBundle manifest")
    and_copy = out / "neg_android_wrong_abi"
    if and_copy.exists():
        shutil.rmtree(and_copy)
    shutil.copytree(exported_dirs["android"], and_copy)
    bad_so = bytearray(64)
    bad_so[0:4] = b"\x7fELF"
    bad_so[4] = 1
    bad_so[5] = 1
    struct.pack_into("<HHI", bad_so, 16, 3, 0x28, 1)  # ARM32 inside arm64-v8a!
    bad_so_path = and_copy / "libs" / "arm64-v8a" / "libnova_game.so"
    bad_so_path.parent.mkdir(parents=True, exist_ok=True)
    bad_so_path.write_bytes(bytes(bad_so))
    _, and_neg_out = run("export05_neg_wrong_abi", sys.executable, "-B", CLI, "validate", "--manifest", and_copy / "build-manifest.json", expect_fail=True)
    require("ANDROID_ABI_ERROR" in and_neg_out, f"EXPORT-05 expected ANDROID_ABI_ERROR: {and_neg_out}")

    # EXPORT-08: Only templates with real shader bytes may advertise a prewarm manifest.
    for label in ("windows", "ios", "macos"):
        folder = exported_dirs[label]
        require("prewarmManifest" not in strict_json_loads((folder / "build-manifest.json").read_bytes())
                and not list(folder.rglob("*.nvsh")) and not list(folder.rglob("pso_prewarm.json")),
                f"Unexpected shader placeholder for {label}")
    if str(BUILDER) not in sys.path:
        sys.path.insert(0, str(BUILDER))
    from nova_builder.prewarm_v2 import validate_pso_prewarm_v2
    for label, t_name, expected_backend in (
        ("android", "android", "Vulkan"), ("android_gles3", "android", "GLES3"), ("web", "web", "WebGL2")
    ):
        pw_path = exported_dirs[label] / "shaders" / t_name / expected_backend / "pso_prewarm.json"
        require(pw_path.is_file(), f"EXPORT-08 missing v2 prewarm manifest: {pw_path}")
        require(not (exported_dirs[label] / "pso_prewarm.json").exists(), f"EXPORT-08 legacy root pso_prewarm.json leaked for {t_name}")
        pkg_manifest = strict_json_loads((exported_dirs[label] / "build-manifest.json").read_text(encoding="utf-8"))
        pw = validate_pso_prewarm_v2(
            pw_path.read_bytes(),
            expected_target=t_name,
            expected_backend=expected_backend,
            expected_build_id=pkg_manifest["buildId"],
            package_root=exported_dirs[label],
            manifest_rel_path=pw_path.relative_to(exported_dirs[label]).as_posix(),
        )
        hdr = pw["diskCacheHeader"]
        require(pw["schemaVersion"] == 2, f"EXPORT-08 schemaVersion != 2 for {t_name}")
        require(pw["backendType"] == expected_backend and hdr["backendType"] == expected_backend,
                f"EXPORT-08 backend mismatch for {t_name}")
        require(hdr["gpuVendorId"] is None and hdr["deviceId"] is None and hdr["driverVersion"] is None,
                f"EXPORT-08 release diskCacheHeader GPU fields must be null for {t_name}: {hdr}")
        require(hdr["engineCacheVersion"] == 1 and hdr["buildId"] == pkg_manifest["buildId"],
                f"EXPORT-08 diskCacheHeader mismatch for {t_name}: {hdr}")
        require(len(pw["builtinPipelines"]) == 10 and len(pw["programs"]) == 2 and pw["totalVariants"] == 4,
                f"EXPORT-08 expected 10 builtin pipelines, 2 programs and 4 stages for {t_name}")
        summary = pkg_manifest["prewarmManifest"]
        require(summary["pipelineCount"] == 10 and summary["programCount"] == 2 and summary["totalVariants"] == 4,
                f"EXPORT-08 build manifest disagrees with builtin package for {t_name}: {summary}")

    bad_shader_proj = write_sample_project(out / "neg_legacy_shader", overrides={
        "requiredShaderVariants": ["sprite_default", "uncompiled_fx"],
        "shaderVariants": [
            {"variantKey": "sprite_default", "backend": "WebGL2", "compiled": True, "binaryHash": "33" * 32, "tier": "bootstrap"},
        ],
    })
    _, neg_shader_out = run("export08_neg_legacy_shader", sys.executable, "-B", CLI, "export",
                            "--project", bad_shader_proj, "--target", "web", "--profile", "release-2d-web-static",
                            "--web-script-profile", "nano-aot",
                            "--out", out / "neg_shader_out", expect_fail=True)
    require("shader_schema" in neg_shader_out, f"EXPORT-08 legacy shaderVariants negative gate mismatch: {neg_shader_out}")

    # PKG-01 negative CLI tests (headless+RHI & debug component without StripPolicy)
    bad_headless_proj = write_sample_project(out / "neg_headless_rhi", overrides={"featureSwitches": {"enableRhi": True}})
    _, neg_headless_out = run("pkg01_neg_headless_rhi", sys.executable, "-B", CLI, "export",
                         "--project", bad_headless_proj, "--target", "headless", "--profile", "headless",
                         "--out", out / "neg_headless_out", expect_fail=True)
    require("contradictory_feature_switch" in neg_headless_out, f"PKG-01 headless+RHI negative mismatch: {neg_headless_out}")

    bad_debug_proj = write_sample_project(out / "neg_debug_strip", overrides={
        "scenes": [{"path": "scenes/arena.scene", "components": ["Sprite2D", "DebugDrawGizmo"]}],
    })
    _, neg_debug_out = run("pkg01_neg_debug_strip", sys.executable, "-B", CLI, "export",
                        "--project", bad_debug_proj, "--target", "web", "--profile", "release-2d-web-static",
                        "--out", out / "neg_debug_out", expect_fail=True)
    require("stripped_module_referenced" in neg_debug_out and "scenes/arena.scene" in neg_debug_out,
            f"PKG-01 stripped debug component negative mismatch: {neg_debug_out}")

    # PKG-02 mid-stage interruption negative CLI test: never publishes half-built package!
    mid_fail_out = out / "neg_mid_stage_out"
    if mid_fail_out.exists():
        shutil.rmtree(mid_fail_out)
    run("pkg02_neg_mid_stage", sys.executable, "-B", CLI, "export",
        "--project", sample_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot",
        "--out", mid_fail_out, "--fail-at-stage", "05_plan_generate", expect_fail=True)
    require(not mid_fail_out.exists(), "PKG-02 mid-stage failure leaked unpublished output directory")

    # PKG-03 negative CLI test: dev-tool leakage fails validate!
    leak_copy = out / "neg_dev_leak"
    if leak_copy.exists():
        shutil.rmtree(leak_copy)
    shutil.copytree(exported_dirs["web"], leak_copy)
    lm_path = leak_copy / "build-manifest.json"
    lm = strict_json_loads(lm_path.read_text(encoding="utf-8"))
    lm["linkMapSymbols"].append("nova::debug_draw::DrawLine2D")
    lm_path.write_text(strict_json_dumps(lm, indent=2, sort_keys=True), encoding="utf-8")
    _, neg_leak_out = run("pkg03_neg_dev_leak", sys.executable, "-B", CLI, "validate", "--manifest", lm_path, expect_fail=True)
    require("DEV_TOOL_LEAK" in neg_leak_out, f"PKG-03 dev-tool leakage gate mismatch: {neg_leak_out}")

    # PKG-04 offline reproducibility check across two clean isolated builds
    repro_a = out / "repro_a" / "pkg"
    repro_b = out / "repro_b" / "pkg"
    run("pkg04_repro_a", sys.executable, "-B", CLI, "export",
        "--project", sample_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot", "--out", repro_a)
    run("pkg04_repro_b", sys.executable, "-B", CLI, "export",
        "--project", sample_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot", "--out", repro_b)
    _, diff_out = run("pkg04_diff_build", sys.executable, "-B", CLI, "diff-build",
                      "--base", repro_a / "build-manifest.json", "--new", repro_b / "build-manifest.json")
    diff_json = strict_json_loads(diff_out)
    require(diff_json["identical"], f"PKG-04 reproducibility diff failed: {diff_json}")

    # REL-04 release readiness checklist across all configured targets + missing-license negative target
    no_lic_proj = write_sample_project(out / "neg_no_license", overrides={
        "fontLicenses": [{"name": "UnlicensedFont", "license": "MISSING"}],
    })
    no_lic_out = out / "exports" / "web_missing_license"
    run("rel04_export_missing_license", sys.executable, "-B", CLI, "export",
        "--project", no_lic_proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot", "--out", no_lic_out)
    checklist_path = out / "release-checklist.json"
    run("rel04_checklist", sys.executable, "-B", CLI, "checklist",
        "--manifests", *exported_manifests, no_lic_out / "build-manifest.json", "--out", checklist_path)
    checklist = strict_json_loads(checklist_path.read_text(encoding="utf-8"))
    require(checklist["approvedCount"] == 0, f"REL-04 unapproved targets must never have approvedCount>0: {checklist}")
    require(checklist["blockedCount"] >= 1, f"REL-04 missing-license target must be blocked: {checklist}")

    summary = {
        "status": "PASS",
        "headersChecked": len(headers),
        "wasmDeterministic": True,
        "wasmOutputs": det_outputs["wasm"],
        "exportedTargets": list(dict.fromkeys(t for t, _, _ in ALL_EXPORT_TARGETS)),
        "signedTemplates": [f"{t}/{b}" for t, _, b in ALL_EXPORT_TARGETS],
        "reproducibilityNormalizedSha256": diff_json["baseNormalizedSha256"],
        "releaseChecklistSummary": {
            "targetCount": checklist["targetCount"],
            "approvedCount": checklist["approvedCount"],
            "uncertifiedCount": checklist["uncertifiedCount"],
            "blockedCount": checklist["blockedCount"],
        },
        "toolchainVersions": {"em++": emxx_ver.splitlines()[0], "node": node_ver},
    }
    (out / "summary.json").write_text(
        strict_json_dumps(summary, indent=2, sort_keys=True), encoding="utf-8", newline="\n"
    )
    print(
        f"PASS TASK-005-10 headers={len(headers)} targets={len(summary['exportedTargets'])} templates={len(ALL_EXPORT_TARGETS)} "
        f"wasm=deterministic repro_sha={diff_json['baseNormalizedSha256'][:16]} "
        f"checklist_approved={checklist['approvedCount']}/{checklist['targetCount']}"
    )


if __name__ == "__main__":
    main()
