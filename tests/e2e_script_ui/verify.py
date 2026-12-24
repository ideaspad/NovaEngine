"""End-to-end verification: real daScript 0.6.6 + Reflection/ClassDB + Localization + RmlUi 6.1 on Emscripten wasm32 (ADR-0021)."""
import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import runpy
import shutil
import stat
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
DAS_MODULE_DIR = REPO_ROOT / "engine/modules/dascript"
DAS_RELOAD_DIR = DAS_MODULE_DIR / "reload"
RELOAD_DIR = REPO_ROOT / "engine/scripting/reload"
BASE_TEMP = Path("C:/AA/.temp/NovaEngine")
NOVA_TOOLCHAINS = Path.home() / ".nova_toolchains"
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-e2e-script-ui"
DEFAULT_RMLUI_DIR = (
    (NOVA_TOOLCHAINS / "deps/rmlui-58c75153")
    if (NOVA_TOOLCHAINS / "deps/rmlui-58c75153").is_dir()
    else (BASE_TEMP / "deps/rmlui-58c75153")
)
DEFAULT_TC = NOVA_TOOLCHAINS if (NOVA_TOOLCHAINS / "emsdk").is_dir() else (BASE_TEMP / "TASK-008-03/toolchain")
RMLUI_COMMIT = "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad"

LOCK = runpy.run_path(str(DAS_MODULE_DIR / "verify.py"))
DAS_DIR = Path(LOCK["DAS"])
DAS_REV = LOCK["REV"]
DAS_CACHE = Path(LOCK["CACHE"])
DAS_HASHES = LOCK["HASHES"]

OWN_FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-ffp-contract=off"]

FORBIDDEN_HEADER_RE = re.compile(
    r"(?:[/\\]|^)(?:RmlUi[/\\]|daScript[/\\]|dascript-886801f9|"
    r"(?:bits/stl_(?:vector|map|tree|algo|list|deque|set|function|queue|stack)\.h|"
    r"bits/basic_string\.h|vector|string|string_view|map|unordered_map|"
    r"unordered_set|set|list|deque|memory|algorithm|functional|optional|variant|span|iostream|"
    r"sstream|fstream|regex|filesystem)(?:[\r\n]|$))",
    re.I | re.M,
)

FORBIDDEN_LINK_PATTERNS = (
    (r"\bFT_Init_FreeType\b", "FreeType init symbol"),
    (r"\bFT_New_Face\b|\bFT_Load_Glyph\b|\bFT_Done_FreeType\b", "FreeType API symbol"),
    (r"(?i)libfreetype|freetype\.(?:a|lib|dll|so)", "FreeType library"),
    (r"FontEngineInterfaceDefault|FreeTypeInterface", "RmlUi default FreeType engine"),
    (r"(?i)\blunasvg\b|liblunasvg|SVGPlugin", "LunaSVG / SVG plugin"),
    (r"(?i)\brlottie\b|librlottie|LottiePlugin", "rlottie / Lottie plugin"),
)

REQUIRED_RMLUI_CACHE = {
    "RMLUI_FONT_ENGINE:STRING": "none",
    "RMLUI_SVG_PLUGIN:BOOL": "OFF",
    "RMLUI_LOTTIE_PLUGIN:BOOL": "OFF",
    "RMLUI_THIRDPARTY_CONTAINERS:BOOL": "OFF",
    "BUILD_SHARED_LIBS:BOOL": "OFF",
}


_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(str(msg))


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


def validate_output_dir(
    raw_output: Path | str,
    repo_root: Path,
    *,
    extra_forbidden: tuple[Path, ...] = (),
) -> Path:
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
    for extra in extra_forbidden:
        forbidden.extend((extra, extra.resolve()))
    for root in forbidden:
        for path_item in (abs_path, resolved):
            if path_item.is_relative_to(root):
                raise ValueError(f"--output must be outside forbidden root ({root}): {path_item}")
            if root.is_relative_to(path_item):
                raise ValueError(f"--output must not be an ancestor of forbidden root ({root}): {path_item}")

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


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def tool_path(tc_root: Path) -> str:
    candidates = [
        tc_root / "emsdk/install/emscripten",
        tc_root / "emsdk/install/bin",
        tc_root / "tools/emscripten",
        tc_root / "tools/bin",
        tc_root / "bin",
        tc_root,
    ]
    paths = [str(p) for p in candidates if p.is_dir()]
    paths += [p for p in os.environ.get("PATH", "").split(os.pathsep) if p]
    return os.pathsep.join(paths)


def resolve_em_tools(tc_root: Path) -> tuple[Path, Path, Path, Path | None]:
    search_path = tool_path(tc_root)
    em_dir = tc_root / "emsdk/install/emscripten"
    if not (em_dir / "em++.bat").is_file() and (tc_root / "tools/emscripten/em++.bat").is_file():
        em_dir = tc_root / "tools/emscripten"
    cxx_str = str(em_dir / "em++.bat") if (em_dir / "em++.bat").is_file() else (shutil.which("em++", path=search_path) or "")
    emcmake_str = (
        str(em_dir / "emcmake.bat")
        if (em_dir / "emcmake.bat").is_file()
        else (shutil.which("emcmake", path=search_path) or "")
    )
    nm_candidates = [
        em_dir.parent / "bin/llvm-nm.exe",
        tc_root / "emsdk/install/bin/llvm-nm.exe",
        tc_root / "tools/bin/llvm-nm.exe",
    ]
    nm_str = next((str(p) for p in nm_candidates if p.is_file()), "") or (shutil.which("llvm-nm", path=search_path) or "")
    em_config = tc_root / "emsdk/.emscripten"
    if not em_config.is_file():
        env_cfg = os.environ.get("EM_CONFIG", "").strip()
        em_config = Path(env_cfg) if env_cfg and Path(env_cfg).is_file() else None
    return Path(cxx_str) if cxx_str else (tc_root / "emsdk/install/emscripten/em++.bat"), (
        Path(emcmake_str) if emcmake_str else (tc_root / "emsdk/install/emscripten/emcmake.bat")
    ), (Path(nm_str) if nm_str else (tc_root / "emsdk/install/bin/llvm-nm.exe")), em_config


def preflight(das_dir: Path, cache: Path, rmlui_dir: Path, tc_root: Path) -> None:
    LOCK["check_tools"](["git"])
    LOCK["check_dascript"](das_dir)
    LOCK["check_checkout"](rmlui_dir, RMLUI_COMMIT, "RmlUi 6.1 (--rmlui-dir)",
                           r'project\s*\("RmlUi"\s+VERSION\s+"6\.1"', ("Include/RmlUi/Core.h",))
    LOCK["check_archives"](cache / "wasm", "wasm")
    cxx, emcmake, nm, em_config = resolve_em_tools(tc_root)
    require(cxx.is_file(), f"--toolchain-root: missing em++ ({cxx})")
    require(emcmake.is_file(), f"--toolchain-root: missing emcmake ({emcmake})")
    require(nm.is_file(), f"--toolchain-root: missing llvm-nm ({nm})")
    if em_config is not None:
        require(em_config.is_file(), f"--toolchain-root: missing EM_CONFIG ({em_config})")
    LOCK["check_tools"](["git", "cmake", "ninja", "node"], tool_path(tc_root))


def build_env(out_dir: Path, tc_root: Path) -> dict[str, str]:
    cxx, _emcmake, _nm, em_config = resolve_em_tools(tc_root)
    em_dir = cxx.parent

    em_cache_env = os.environ.get("EM_CACHE", "").strip()
    if em_cache_env:
        cache = Path(em_cache_env)
    else:
        cache = out_dir / "em-cache"
        cache.mkdir(parents=True, exist_ok=True)
        for seed in (tc_root / "emsdk/cache", em_dir / "cache"):
            if not (cache / "sysroot_install.stamp").exists() and (seed / "sysroot_install.stamp").exists():
                shutil.copytree(seed / "sysroot", cache / "sysroot", dirs_exist_ok=True)
                shutil.copyfile(seed / "sysroot_install.stamp", cache / "sysroot_install.stamp")
                break

    env = dict(os.environ)
    env.update(
        PATH=tool_path(tc_root),
        TMP=str(out_dir),
        TEMP=str(out_dir),
        TMPDIR=str(out_dir),
        EM_CACHE=str(cache),
        PYTHONDONTWRITEBYTECODE="1",
        BINARYEN_CORES="4",
    )
    if em_config is not None:
        env["EM_CONFIG"] = str(em_config)
    return env


def resolve_cmd(args: list[str], env: dict[str, str]) -> list[str]:
    cmd = [str(a) for a in args]
    exe = shutil.which(cmd[0], path=env.get("PATH")) or cmd[0]
    cmd[0] = exe
    if exe.lower().endswith((".bat", ".cmd")):
        return ["cmd.exe", "/c", *cmd]
    return cmd


def run_cmd(log_dir: Path, name: str, args: list[str], env: dict[str, str], cwd: Path | None = None,
            timeout: int | float = 1200) -> str:
    valid_timeout = _validate_timeout(timeout)
    cmd = _validate_cmd(resolve_cmd(args, env))
    print(f"[{log_dir.name}] {name}", flush=True)
    log_path = log_dir / f"{name}.log"
    proc = subprocess.run(
        cmd,
        cwd=cwd or log_dir,
        env=_child_env(env),
        shell=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=valid_timeout,
    )
    log_path.write_bytes(proc.stdout)
    text = proc.stdout.decode(encoding="utf-8", errors="replace").replace("\r", "").strip()
    if proc.returncode != 0:
        raise RuntimeError(f"command failed ({log_path}): {' '.join(cmd)}\n{text[-4000:]}")
    return text


def audit_cmake_cache(cache_path: Path) -> None:
    entries = {}
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")) or "=" not in line:
            continue
        k, v = line.split("=", 1)
        entries[k.strip()] = v.strip()
    for key, expected in REQUIRED_RMLUI_CACHE.items():
        actual = entries.get(key)
        require(actual == expected, f"{cache_path}: expected {key}={expected!r}, got {actual!r}")


def audit_forbidden_symbols(text: str, label: str) -> None:
    require(bool(text.strip()), f"{label}: empty audit input")
    for pattern, desc in FORBIDDEN_LINK_PATTERNS:
        m = re.search(pattern, text)
        if m is not None:
            raise RuntimeError(f"{label}: forbidden {desc} matched ({m.group(0)!r})")


def verify_target(target: str, out_dir: Path, tc_root: Path, rmlui_dir: Path, env: dict[str, str],
                  das_dir: Path = DAS_DIR, cache: Path = DAS_CACHE) -> dict:
    require(target == "wasm", f"only Emscripten wasm target is supported under ADR-0021, got {target!r}")
    cxx, emcmake, nm_path, _em_config = resolve_em_tools(tc_root)
    t_dir = out_dir / target
    t_dir.mkdir(parents=True, exist_ok=True)

    # 1. Verify locked prebuilt daScript archives.
    archives = LOCK["check_archives"](cache / target, target)

    # 2. Check compiler version (>= 3.1.41, incl. host 3.1.56).
    comp_ver = run_cmd(t_dir, "compiler", [str(cxx), "--version"], env)
    LOCK["require_min_emcc"](comp_ver, (3, 1, 41))

    # 3. Standalone public header check on e2e_script_host.hpp (zero vendor/STL leakage).
    hdr_probe = t_dir / "header_probe.cpp"
    hdr_probe.write_text('#include "e2e_script_host.hpp"\n', encoding="utf-8")
    hdr_trace = run_cmd(
        t_dir,
        "header_standalone",
        [
            str(cxx),
            *OWN_FLAGS,
            "-fno-exceptions",
            f"-I{HERE}",
            f"-I{REPO_ROOT / 'engine/foundation'}",
            "-H",
            "-fsyntax-only",
            str(hdr_probe),
        ],
        env,
    )
    require(FORBIDDEN_HEADER_RE.search(hdr_trace) is None and not LOCK["vendor_path_in"](hdr_trace, das_dir, rmlui_dir),
            f"{target}: header probe leaked vendor/STL:\n{hdr_trace}")

    # 4. Extract isolated daScript vendor flags via probes/script configure & compile bridge.o.
    cmake_prefix = [str(emcmake), "cmake"]
    vendor_dir = t_dir / "vendor_probe"
    run_cmd(
        t_dir,
        "vendor_configure",
        [
            *cmake_prefix,
            "-G",
            "Ninja",
            "-S",
            str(REPO_ROOT / "probes/script"),
            "-B",
            str(vendor_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DDASCRIPT_DIR={das_dir.as_posix()}",
        ],
        env,
    )
    db = strict_json_loads((vendor_dir / "compile_commands.json").read_text(encoding="utf-8"))
    recipe = next(row["command"] for row in db if row["file"].endswith("interp_bridge.cpp"))
    vendor_flags = []
    for item in re.findall(r'(?:[^\s"]+|"[^"]*")+', recipe):
        if item.startswith("-D") and not item.startswith("-Dnova_"):
            vendor_flags.append(item.replace('\\"', '"'))
        elif item.startswith("-I"):
            vendor_flags += ["-isystem", item[2:].strip('"')]
    vendor_flags += ["-fno-strict-aliasing", "-fwrapv", "-fwasm-exceptions", "-msimd128", "-mnontrapping-fptoint"]
    bridge_includes = [
        f"-I{p}"
        for p in (DAS_RELOAD_DIR, RELOAD_DIR, REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/reflection")
    ]
    bridge_obj = t_dir / "bridge.o"
    run_cmd(
        t_dir,
        "compile_bridge",
        [
            str(cxx),
            *OWN_FLAGS,
            *bridge_includes,
            *vendor_flags,
            "-c",
            str(DAS_RELOAD_DIR / "dascript_reload.cpp"),
            "-o",
            str(bridge_obj),
        ],
        env,
    )

    # 5. Configure and build tests/e2e_script_ui via CMake + Ninja!
    build_dir = t_dir / "build"
    run_cmd(
        t_dir,
        "cmake_configure",
        [
            *cmake_prefix,
            "-G",
            "Ninja",
            "-S",
            str(HERE),
            "-B",
            str(build_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
            f"-DNOVA_E2E_DAS_BRIDGE_OBJ={bridge_obj.as_posix()}",
            f"-DNOVA_E2E_DAS_FULL_LIB={archives[0].as_posix()}",
            f"-DNOVA_E2E_DAS_URIPARSER_LIB={archives[1].as_posix()}",
        ],
        env,
    )
    run_cmd(
        t_dir,
        "cmake_build",
        ["cmake", "--build", str(build_dir), "--target", "nova_e2e_script_ui",
         "--parallel", os.getenv("CMAKE_BUILD_PARALLEL_LEVEL", "6")],
        env,
        timeout=1200,
    )

    # 6. Audit RmlUi CMakeCache pruning, compile_commands isolation, link map, and symbol purity!
    audit_cmake_cache(build_dir / "CMakeCache.txt")
    cc_db = strict_json_loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    for row in cc_db:
        fname = Path(row["file"]).name
        if fname in ("e2e_script_host.cpp", "test_e2e_script_ui.cpp"):
            cmd_line = row["command"]
            require("-fno-exceptions" in cmd_line and "-fno-rtti" in cmd_line, f"{target}: missing no-ex/rtti in {fname}")
            require("dascript-886801f9" not in cmd_line and "rmlui-58c75153" not in cmd_line
                    and not LOCK["vendor_path_in"](cmd_line, das_dir, rmlui_dir),
                    f"{target}: vendor include leaked into {fname}")

    map_path = build_dir / "nova_e2e_script_ui.map"
    require(map_path.is_file(), f"{target}: missing link map {map_path}")
    map_bytes = map_path.read_bytes()
    required_markers = [
        b"libnova_das_full.a",
        b"compileDaScript",
        b"bridge.o",
        b"libnova_script_reload.a",
        b"libnova_reflection.a",
        b"libnova_localization.a",
        b"libnova_ui.a",
        b"librmlui",
    ]
    missing_markers = [m.decode("ascii") for m in required_markers if m not in map_bytes]
    require(not missing_markers, f"{target}: missing expected subsystem markers in link map: {missing_markers}")
    audit_forbidden_symbols(map_bytes.decode("utf-8", errors="replace"), f"{target}:nova_e2e_script_ui.map")

    nm_tool = str(nm_path)
    host_lib = build_dir / "libnova_e2e_script_host.a"
    main_objs = list(build_dir.rglob("test_e2e_script_ui.cpp.obj")) + list(build_dir.rglob("test_e2e_script_ui.cpp.o"))
    require(host_lib.is_file() and bool(main_objs), f"{target}: missing own compiled artifacts for nm audit")
    own_syms = run_cmd(t_dir, "own_symbols", [nm_tool, "-C", str(host_lib), str(main_objs[0])], env)
    require(
        re.search(r"\bdas::|\bRml::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", own_syms) is None,
        f"{target}: forbidden vendor or STL symbols in own E2E objects",
    )

    # 7. Run Emscripten WASM executable twice via Node to confirm determinism.
    run_cwd = build_dir
    exe_path = build_dir / "nova_e2e_script_ui.js"
    require(exe_path.is_file(), f"{target}: missing executable {exe_path}")
    run_args = ["node", str(exe_path)]
    output = run_cmd(t_dir, "results", run_args, env, cwd=run_cwd)
    output_repeat = run_cmd(t_dir, "results_repeat", run_args, env, cwd=run_cwd)
    require(output == output_repeat, f"{target}: non-deterministic repeat output")
    print(f"--- [{target}] output ---\n{output}", flush=True)

    for tag in ("PASS E2E-01 ", "PASS E2E-02 ", "PASS E2E-03 ", "PASS E2E-04 ", "PASS E2E-05 ", "PASS E2E-06 "):
        require(tag in output, f"{target}: missing {tag}")
    m_sum = re.search(
        r"^NOVA_E2E_SCRIPT_UI checks=(\d+) failures=(\d+) leaks=(\d+) clean=(\d+) overall_hash=([0-9a-f]{16})$",
        output,
        re.M,
    )
    require(m_sum is not None, f"{target}: missing summary line")
    checks = int(m_sum.group(1))
    failures = int(m_sum.group(2))
    leaks = int(m_sum.group(3))
    clean = int(m_sum.group(4))
    overall_hash = m_sum.group(5)
    require(checks > 0 and failures == 0 and leaks == 0 and clean == 1 and "FAIL" not in output,
            f"{target}: E2E failure summary={m_sum.group(0)}")

    binary_artifact = build_dir / "nova_e2e_script_ui.wasm"
    node_ver = run_cmd(t_dir, "node_version", ["node", "--version"], env)
    imports = run_cmd(
        t_dir,
        "wasm_imports",
        [
            "node",
            "-e",
            f"const m=new WebAssembly.Module(require('fs').readFileSync({strict_json_dumps(str(binary_artifact), indent=None)}));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))",
        ],
        env,
    )
    require(bool(strict_json_loads(imports)), f"{target}: empty wasm imports")

    return {
        "compiler": comp_ver.splitlines()[0],
        "node": node_ver,
        "checks": checks,
        "failures": failures,
        "leaks": leaks,
        "overallHash": overall_hash,
        "binarySha256": sha256_file(binary_artifact),
        "binaryBytes": binary_artifact.stat().st_size,
        "mapBytes": map_path.stat().st_size,
        "outputLines": output.splitlines(),
    }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    LOCK["add_dependency_args"](parser)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--rmlui-dir", type=Path, default=os.getenv("RMLUI_SOURCE_DIR") or DEFAULT_RMLUI_DIR)
    parser.add_argument("--toolchain-root", type=Path,
                        default=os.getenv("NOVA_TOOLCHAIN_ROOT") or DEFAULT_TC)
    args = parser.parse_args(argv)

    rmlui_dir = args.rmlui_dir.resolve()
    tc_root = args.toolchain_root.resolve()
    das_dir, cache = args.dascript_dir.resolve(), args.das_cache.resolve()

    try:
        out_dir = validate_output_dir(args.output, REPO_ROOT, extra_forbidden=(das_dir, rmlui_dir))
        preflight(das_dir, cache, rmlui_dir, tc_root)
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        parser.error(str(error))
    if args.preflight_only:
        print(f"PASS preflight wasm daScript={das_dir} cache={cache} RmlUi={rmlui_dir} toolchain={tc_root}")
        return 0
    out_dir.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out_dir) or not out_dir.is_dir():
        parser.error(f"--output must be a real directory: {out_dir}")
    env = build_env(out_dir, tc_root)

    # Verify locked vendor checkouts are clean and at expected commits.
    require(run_cmd(out_dir, "das_rev", ["git", "rev-parse", "HEAD"], env, cwd=das_dir) == DAS_REV, "daScript HEAD mismatch")
    require(not run_cmd(out_dir, "das_status", ["git", "status", "--porcelain"], env, cwd=das_dir), "daScript dirty")
    das_cmake = (das_dir / "CMakeLists.txt").read_text(encoding="utf-8")
    require(re.search(r"project\s*\(DAS VERSION 0\.6\.6\)", das_cmake) is not None, "daScript version != 0.6.6")

    require(run_cmd(out_dir, "rml_rev", ["git", "rev-parse", "HEAD"], env, cwd=rmlui_dir) == RMLUI_COMMIT, "RmlUi HEAD mismatch")
    require(not run_cmd(out_dir, "rml_status", ["git", "status", "--porcelain"], env, cwd=rmlui_dir), "RmlUi dirty")

    # Static ADR-0012 scan on own test sources.
    scan_cpp = runpy.run_path(str(REPO_ROOT / "scripts/check_docs.py"))["cpp_violations"]
    for src_path in sorted(HERE.glob("*.hpp")) + sorted(HERE.glob("*.cpp")):
        text = src_path.read_text(encoding="utf-8")
        issues = list(scan_cpp(src_path.relative_to(REPO_ROOT).as_posix(), text))
        require(not issues, f"ADR-0012 violation: {issues}")
        require(re.search(r"\bstd\s*::", text) is None, f"std:: forbidden in own test source: {src_path}")
        require(re.search(r"#\s*include\s*[<\"]daScript/|\bdas::|#\s*include\s*[<\"]RmlUi/|\bRml::", text) is None,
                f"vendor leak in own test source: {src_path}")

    targets = {"wasm": verify_target("wasm", out_dir, tc_root, rmlui_dir, env, das_dir, cache)}

    summary = {
        "suite": "tests/e2e_script_ui",
        "dascriptVersion": "0.6.6",
        "dascriptCommit": DAS_REV,
        "rmluiVersion": "6.1",
        "rmluiCommit": RMLUI_COMMIT,
        "deterministic": True,
        "checks": targets["wasm"]["checks"],
        "leaks": targets["wasm"]["leaks"],
        "overallHash": targets["wasm"]["overallHash"],
        "targets": targets,
    }
    (out_dir / "summary.json").write_text(
        strict_json_dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    print(
        f"PASS tests/e2e_script_ui | wasm deterministic=1 checks={summary['checks']} "
        f"leaks={summary['leaks']} overall_hash={summary['overallHash']}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
