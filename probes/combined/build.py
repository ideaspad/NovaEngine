"""Single-source Emscripten build. No writes to the engine or upstream checkouts."""
import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import hashlib
import json
import math
from pathlib import Path
import shutil
import stat
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = Path("C:/AA/.temp/NovaEngine")
WORK = BASE / "M0-WEBGL-COMBINED"
TC = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", BASE / "TASK-008-03/toolchain"))
EM = TC / "emsdk/install/emscripten"
DAS = BASE / "deps/dascript-886801f9"
RML = BASE / "deps/rmlui-58c75153"
LOCK = {
    DAS: "886801f9d006a878deb83de86f73f02545459338",
    RML: "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad",
}


def _resolve_node() -> Path:
    env_node = os.environ.get("NOVA_NODE", "").strip()
    if env_node:
        return Path(env_node)
    default_node = Path("C:/nvm4w/nodejs/node.exe")
    if default_node.is_file():
        return default_node
    found = shutil.which("node")
    if found:
        return Path(found)
    return default_node


NODE = _resolve_node()
GEN = BASE / "TASK-001-01/run-20261215/standalone_gen"
CHROME = Path("C:/Program Files/Google/Chrome/Application/chrome.exe")

GIT_TIMEOUT = 60
CONFIGURE_TIMEOUT = 300
BUILD_TIMEOUT = 1800
COMPILE_TIMEOUT = 300
LINK_TIMEOUT = 600
SERIALIZE_TIMEOUT = 180
DEFAULT_SUBPROCESS_TIMEOUT = 900

_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)

MATRIX = [f"C{script}{ui}" for script in range(5) for ui in range(2)]
R = WORK / "restore"
S = WORK / "joined-script"
U = WORK / "joined-ui"
SCRIPT = HERE.parent / "script"
RESTORE = HERE.parent / "restore"
UI = HERE.parent / "ui"
FOUNDATION = ROOT / "engine/foundation"
EMXX = [sys.executable, "-B", EM / "em++.py"]
OBJS = WORK / "objects"
DAS_ABI = [
    "-msimd128",
    "-mnontrapping-fptoint",
    "-DDAS_NO_ASSERTIONS=1",
    "-DSIZE_OF_VOID_P=4",
    "-D_EMSCRIPTEN_VER=1",
]
DAS_FLAGS = [
    *DAS_ABI,
    "-DDAS_ENABLE_EXCEPTIONS=1",
    "-DDAS_ENABLE_DYN_INCLUDES=1",
    "-fwasm-exceptions",
    "-I", DAS / "include",
    "-I", DAS / "3rdparty/fmt/include",
    "-I", DAS / "3rdparty/uriparser/include",
    "-I", R / "das_gen/include",
]
RML_FLAGS = [
    "-DRMLUI_CUSTOM_RTTI",
    "-DRMLUI_NO_THIRDPARTY_CONTAINERS",
    "-DRMLUI_STATIC_LIB",
    "-I", RML / "Include",
    "-fno-exceptions",
]
NANO_FLAGS = [
    *DAS_ABI,
    "-fno-exceptions",
    "-I", GEN,
    "-I", SCRIPT,
    "-I", DAS / "nano/include",
    "-I", DAS / "include",
]


def check(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def _validate_timeout(timeout) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"timeout must be a finite positive number, got {timeout!r}")
    return float(timeout)


def _safe_env(extra=None) -> dict[str, str]:
    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    if extra:
        for k, v in extra.items():
            env[str(k)] = str(v)
    return env


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path, label: str) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {ancestor}")


def _path_is_same_or_descendant(candidate: Path, base: Path) -> bool:
    cand_norm = Path(os.path.normcase(os.path.abspath(str(candidate))))
    base_norm = Path(os.path.normcase(os.path.abspath(str(base))))
    try:
        cand_norm.relative_to(base_norm)
        return True
    except ValueError:
        return False


def _path_is_strict_descendant(candidate: Path, base: Path) -> bool:
    cand_norm = Path(os.path.normcase(os.path.abspath(str(candidate))))
    base_norm = Path(os.path.normcase(os.path.abspath(str(base))))
    if cand_norm == base_norm:
        return False
    try:
        cand_norm.relative_to(base_norm)
        return True
    except ValueError:
        return False


def _default_forbidden_roots() -> list[Path]:
    roots = [ROOT, HERE]
    for r in (ROOT, HERE):
        if r.parent != r and (r.parent / ".git").exists():
            roots.append(r.parent)
    return roots


def validate_output_path(
    raw_output,
    *,
    forbidden_roots=None,
    require_under=None,
    allow_file: bool = False,
    label: str = "--output",
) -> Path:
    if not isinstance(raw_output, (str, Path)):
        raise ValueError(f"{label} must be a path string or Path")
    text = os.fspath(raw_output)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError(f"{label} must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{label} contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\?\\", "\\\\.\\", "//?/", "//./")):
        raise ValueError(f"{label} must not use device path prefix: {raw_output}")
    if text.startswith(("\\\\", "//")):
        raise ValueError(f"{label} must not use UNC network path: {raw_output}")

    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"{label} must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw_output}")

    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd, label)
        cur = cwd
        walk_parts = raw_path.parts

    for idx, part in enumerate(walk_parts):
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(cur):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
        try:
            st_cur = os.lstat(cur)
        except (FileNotFoundError, NotADirectoryError):
            st_cur = None
        is_last = idx == len(walk_parts) - 1
        if st_cur is not None:
            if not is_last and not stat.S_ISDIR(st_cur.st_mode):
                raise ValueError(f"{label} ancestor exists and is not a directory: {cur}")
            if is_last and not allow_file and not stat.S_ISDIR(st_cur.st_mode):
                raise ValueError(f"{label} exists and is not a directory: {cur}")
            if is_last and allow_file and stat.S_ISDIR(st_cur.st_mode):
                raise ValueError(f"{label} exists and is a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if _is_root_path(normalized):
        raise ValueError(f"{label} must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized, label)
    try:
        st_norm = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st_norm = None
    if st_norm is not None:
        if not allow_file and not stat.S_ISDIR(st_norm.st_mode):
            raise ValueError(f"{label} exists and is not a directory: {normalized}")
        if allow_file and stat.S_ISDIR(st_norm.st_mode):
            raise ValueError(f"{label} exists and is a directory: {normalized}")

    resolved = normalized.resolve(strict=False)
    if _is_root_path(resolved):
        raise ValueError(f"{label} resolves to a drive or filesystem root: {resolved}")
    _reject_reparse_ancestors(resolved, label)

    roots = []
    for root in (forbidden_roots if forbidden_roots is not None else _default_forbidden_roots()):
        r = Path(os.path.abspath(os.fspath(root)))
        roots.append(r)
        roots.append(r.resolve(strict=False))
        if r.parent != r and (r.parent / ".git").exists():
            roots.append(r.parent)
            roots.append(r.parent.resolve(strict=False))

    for forbidden in roots:
        for candidate in (normalized, resolved):
            if _path_is_same_or_descendant(candidate, forbidden):
                raise ValueError(f"{label} must be outside {forbidden}: {candidate}")
            if _path_is_same_or_descendant(forbidden, candidate):
                raise ValueError(f"{label} must not be an ancestor of {forbidden}: {candidate}")

    if require_under is not None:
        base_norm = Path(os.path.abspath(os.fspath(require_under)))
        _reject_reparse_ancestors(base_norm, f"{label} base")
        base_res = base_norm.resolve(strict=False)
        _reject_reparse_ancestors(base_res, f"{label} base")
        if not _path_is_strict_descendant(normalized, base_norm) or not _path_is_strict_descendant(resolved, base_res):
            raise ValueError(f"{label} must stay strictly under {base_res}: {normalized}")

    return resolved


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in result:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw):
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(value, *, indent=2, sort_keys: bool = True) -> str:
    return json.dumps(value, indent=indent, ensure_ascii=False, allow_nan=False, sort_keys=sort_keys)


def hashes(folder):
    folder_path = Path(folder)
    entries = []
    for p in folder_path.rglob("*"):
        if _is_reparse_point(p):
            raise RuntimeError(f"refusing symlink or NTFS junction inside hashed folder: {p}")
        if p.is_file():
            entries.append((p.relative_to(folder_path).as_posix(), p))
    entries.sort(key=lambda item: item[0])
    return {rel: sha(p.read_bytes()) for rel, p in entries}


def write(path, value):
    target = validate_output_path(path, allow_file=True, label="json output")
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(strict_json_dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")


def _git_output(folder: Path, *args: str, timeout: float = GIT_TIMEOUT) -> str:
    limit = _validate_timeout(timeout)
    argv = ["git", "-C", str(folder), *map(str, args)]
    result = subprocess.run(
        argv,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        shell=False,
        timeout=limit,
        env=_safe_env(),
        check=False,
    )
    check(result.returncode == 0, f"git failed ({result.returncode}) in {folder}: {result.stderr.strip()}")
    return result.stdout.strip()


def environment():
    validate_output_path(WORK, label="WORK")
    check(TC.drive.lower() == "c:", TC)
    paths = [p for p in os.get_exec_path() if p and not p.strip(' "').lower().startswith("f:")]
    os.environ.update(
        PATH=os.pathsep.join(map(str, [TC / "w64devkit/bin", EM, TC, *paths])),
        EM_CONFIG=str(TC / "emsdk/.emscripten"),
        NOVA_TOOLCHAIN_ROOT=str(TC),
        PYTHONDONTWRITEBYTECODE="1",
        EMCC_CORES="4",
        BINARYEN_CORES="4",
    )
    temp = WORK / "temp"
    validate_output_path(temp, require_under=WORK, label="TEMP")
    temp.mkdir(parents=True, exist_ok=True)
    os.environ.update(TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
    cache = WORK / "cache"
    validate_output_path(cache, require_under=WORK, label="EM_CACHE")
    if not cache.exists():
        shutil.copytree(EM / "cache", cache)
    os.environ["EM_CACHE"] = str(cache)
    for folder, commit in sorted(LOCK.items(), key=lambda kv: kv[0].name):
        check(
            _git_output(folder, "rev-parse", "HEAD") == commit
            and _git_output(folder, "status", "--porcelain") == "",
            folder,
        )


def run(folder, name, *args, timeout: float = DEFAULT_SUBPROCESS_TIMEOUT):
    folder_path = validate_output_path(folder, label="run folder")
    if not isinstance(name, str) or not name or "/" in name or "\\" in name or ".." in name or "\x00" in name:
        raise ValueError(f"invalid step name: {name!r}")
    limit = _validate_timeout(timeout)
    folder_path.mkdir(exist_ok=True, parents=True)
    argv = [p.as_posix() if isinstance(p, Path) else str(p) for p in args]
    log = folder_path / (name + ".log")
    print(name, flush=True)
    with log.open("wb") as f:
        result = subprocess.run(
            argv,
            cwd=str(folder_path),
            stdout=f,
            stderr=subprocess.STDOUT,
            shell=False,
            timeout=limit,
            env=_safe_env(),
            check=False,
        )
    with (folder_path / "commands.jsonl").open("a", encoding="utf-8", newline="\n") as f:
        print(
            strict_json_dumps(dict(argv=argv, log=log.name, exit=result.returncode), indent=None, sort_keys=True),
            file=f,
        )
    check(result.returncode == 0, f"{log}\n{log.read_text(encoding='utf-8', errors='replace')[-2000:]}")


def dependencies(only=None):
    for name, targets in [
        ("restore", ["nova_das_full", "nova_das_isolated_oz", "nova_restore_writer"]),
        ("ui", ["rmlui_core"]),
        ("script", ["nova_das_nano"]),
    ]:
        if only and name not in only:
            continue
        folder = WORK / ("joined-" + name if name != "restore" else name)
        run(
            folder,
            "configure",
            "cmake",
            "-G",
            "Ninja",
            "-S",
            HERE.parent / name,
            "-B",
            folder,
            f"-DCMAKE_MAKE_PROGRAM={TC.as_posix()}/ninja.exe",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_TOOLCHAIN_FILE={EM.as_posix()}/cmake/Modules/Platform/Emscripten.cmake",
            f"-DRMLUI_SOURCE_DIR={RML.as_posix()}",
            f"-DDASCRIPT_DIR={DAS.as_posix()}",
            timeout=CONFIGURE_TIMEOUT,
        )
        run(folder, "vendor", TC / "ninja.exe", "-j6", *targets, timeout=BUILD_TIMEOUT)


def objects():
    check(
        hashes(GEN)
        == {
            "host_a_nano.das.cpp": "386e5dd0274f6eb0062d800c16f5b9cd130b84bf7ea814b7a68ad0ad0e6ceacd",
            "host_a_nano.das.h": "65c645b084b395b7bda9df758310c28539c2759e6d8cb6820d25e525ddfaf562",
        },
        "unexpected static AOT inputs",
    )
    inputs = {
        "foundation": (FOUNDATION / "nova_foundation.cpp", ["-fno-exceptions"]),
        "graphics": (HERE / "graphics.cpp", ["-fno-exceptions", "-I", FOUNDATION]),
        "control": (HERE / "control.cpp", ["-fno-exceptions"]),
        "ui": (HERE / "ui.cpp", RML_FLAGS),
        "font": (UI / "rml_font_bridge.cpp", RML_FLAGS),
        "source": (HERE / "interpreter.cpp", [*DAS_FLAGS, "-DDAS_FUSION=2"]),
        "full": (RESTORE / "restore_reader.cpp", [*DAS_FLAGS, "-DDAS_FUSION=2", "-DNOVA_RESTORE_FULL_SHELL=1"]),
        "isolated": (RESTORE / "restore_reader.cpp", [*DAS_FLAGS, "-DDAS_FUSION=0"]),
        "nano": (SCRIPT / "standalone_bridge.cpp", NANO_FLAGS),
        "aot": (GEN / "host_a_nano.das.cpp", [*NANO_FLAGS, "-w", "-fno-strict-aliasing", "-fwrapv"]),
    }
    for name in sorted(inputs):
        src, flags = inputs[name]
        run(
            OBJS,
            name,
            *EMXX,
            "-Oz",
            "-DNDEBUG",
            "-fno-rtti",
            "-std=c++17" if name in ("source", "full", "isolated", "nano", "aot") else "-std=c++20",
            *(["-Wall", "-Wextra", "-Werror"] if src.parent == HERE and name != "source" else []),
            *flags,
            "-c",
            src,
            "-o",
            name + ".o",
            timeout=COMPILE_TIMEOUT,
        )


def link(out, key):
    out_path = validate_output_path(out, label="out")
    check(key in MATRIX, f"unexpected matrix key: {key!r}")
    site = out_path / "shell"
    site.mkdir(parents=True, exist_ok=True)
    script = int(key[1])
    exports = [
        "malloc",
        "free",
        "boot",
        "active_bytes",
        "scene",
        "batch",
        "release_graphics",
        "nova_step",
        "nova_reset",
        "nova_read",
        "nova_event_count",
        "nova_shutdown",
    ]
    parts = ["graphics", "foundation", ["control", "source", "nano", "full", "isolated"][script]]
    libraries = []
    if key.endswith("1"):
        parts.extend(["ui", "font"])
        exports.extend(["ui_init", "ui_open", "ui_click", "ui_render", "ui_close"])
        libraries.append(U / "librmlui.a")
    if script in (1, 3):
        libraries.extend([R / "libnova_das_full.a", R / "libnova_das_uriparser.a"])
    if script == 4:
        libraries.append(R / "libnova_das_isolated_oz.a")
    if script == 1:
        exports.append("source_load")
    if script == 2:
        parts.append("aot")
        libraries.append(S / "libnova_das_nano.a")
        exports.append("nova_select_program")
    if script in (3, 4):
        exports.extend(["nova_restore_load", "nova_compiler_entry_count", "nova_source_read_count"])
    run(
        out_path / "links",
        key,
        *EMXX,
        *(OBJS / (p + ".o") for p in parts),
        *libraries,
        "-Oz",
        *(["-fwasm-exceptions"] if script in (1, 3, 4) else []),
        "-sMODULARIZE=1",
        "-sEXPORT_NAME=Nova",
        "-sENVIRONMENT=web",
        "-sALLOW_MEMORY_GROWTH=1",
        "-sINITIAL_MEMORY=33554432",
        "-sSTACK_SIZE=2097152",
        "-sMIN_WEBGL_VERSION=2",
        "-sMAX_WEBGL_VERSION=2",
        "-sEXPORTED_FUNCTIONS=" + ",".join("_" + item for item in exports),
        "-Wl,--gc-sections",
        f"-Wl,-Map,{key}.map",
        "-o",
        site / (key + ".js"),
        timeout=LINK_TIMEOUT,
    )


def matrix(out):
    out_path = validate_output_path(out, label="out")
    for key in MATRIX:
        link(out_path, key)
    run(
        out_path / "links",
        "serialize",
        NODE,
        RESTORE / "wasm_restore_runner.cjs",
        "write",
        R / "nova_restore_writer.js",
        R / "nova_restore_writer.wasm",
        out_path / "shell/A.nvprog",
        out_path / "altered.nvprog",
        timeout=SERIALIZE_TIMEOUT,
    )


if __name__ == "__main__":
    environment()
    dependencies()
