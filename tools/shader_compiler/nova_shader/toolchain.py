"""Dynamic discovery for offline shader compiler frontends.

Never hardcode machine-local paths and never leak host paths into published artifacts.
Fails closed when any required external tool binary is missing.
"""
import math
import os
from pathlib import Path
import re
import subprocess
import sys

from .request import ROOT, STAGES, ShaderError, digest, hash_v2, parse_strict_json, validate_utf8_name

# Kept as None for backwards import compatibility; real locations come from
# explicit CLI flags, environment variables, or PATH discovery.
SDK = None
SLANG = None

_IS_WIN = sys.platform == "win32"
_EXE = ".exe" if _IS_WIN else ""
_SDK_TOOLS = ("spirv-val", "spirv-cross", "glslangValidator")
_SPVC_DLL_NAMES = ("spirv-cross-c-shared.dll",) if _IS_WIN else (
    "libspirv-cross-c-shared.so",
    "libspirv-cross-c-shared.dylib",
)


def _exe_name(tool: str) -> str:
    return tool + _EXE


def _has_forbidden_path_chars(raw: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in raw)


def _safe_path(val) -> Path | None:
    if not val or not isinstance(val, (str, Path)):
        return None
    raw = str(val).strip()
    if not raw or _has_forbidden_path_chars(raw):
        return None
    try:
        return Path(raw)
    except (OSError, ValueError):
        return None


def _is_file_safe(path: Path) -> bool:
    try:
        return path.is_file()
    except (OSError, ValueError):
        return False


def _is_dir_safe(path: Path) -> bool:
    try:
        return path.is_dir()
    except (OSError, ValueError):
        return False


def _resolve_safe(path: Path) -> Path | None:
    try:
        return path.resolve()
    except (OSError, ValueError):
        return None


def _which_safe(tool: str) -> Path | None:
    """Locate an executable only in explicit, absolute PATH directories (never implicit CWD or relative entries)."""
    env_path = os.environ.get("PATH", "")
    if not env_path:
        return None
    exe = _exe_name(tool)
    for entry in env_path.split(os.pathsep):
        p = _safe_path(entry)
        if p is None or not p.is_absolute():
            continue
        cand = p / exe
        if _is_file_safe(cand) and (_IS_WIN or os.access(cand, os.X_OK)):
            return _resolve_safe(cand)
    return None


def _candidate_sdk_dirs(sdk=None, toolchain_root=None) -> list[Path]:
    dirs: list[Path] = []
    seen: set[str] = set()

    def add(path_val):
        p = _safe_path(path_val)
        if p is None:
            return
        for cand in (p, p / "Bin", p / "bin"):
            key = str(cand).lower()
            if key not in seen:
                seen.add(key)
                dirs.append(cand)

    add(sdk)
    for env_key in ("NOVA_SHADER_SDK", "NOVA_VULKAN_SDK", "VULKAN_SDK"):
        add(os.environ.get(env_key))

    roots = [toolchain_root, os.environ.get("NOVA_TOOLCHAIN_ROOT")]
    for root in roots:
        rp = _safe_path(root)
        if rp is None:
            continue
        add(rp)
        if _is_dir_safe(rp):
            try:
                children = sorted(rp.iterdir())
            except OSError:
                children = []
            for child in children:
                if _is_dir_safe(child) and "vulkan" in child.name.lower():
                    add(child)

    found = _which_safe("spirv-cross")
    if found:
        add(found.parent)
    return dirs


def _candidate_slang_paths(slang=None, toolchain_root=None) -> list[Path]:
    cands: list[Path] = []
    seen: set[str] = set()
    exe = _exe_name("slangc")

    def add_path(val):
        p = _safe_path(val)
        if p is None:
            return
        for item in (p, p / exe, p / "bin" / exe, p / "Bin" / exe):
            key = str(item).lower()
            if key not in seen:
                seen.add(key)
                cands.append(item)

    add_path(slang)
    add_path(os.environ.get("NOVA_SLANGC"))
    add_path(os.environ.get("SLANG_DIR"))

    roots = [toolchain_root, os.environ.get("NOVA_TOOLCHAIN_ROOT")]
    for root in roots:
        rp = _safe_path(root)
        if rp is None:
            continue
        add_path(rp)
        if _is_dir_safe(rp):
            try:
                children = sorted(rp.iterdir())
            except OSError:
                children = []
            for child in children:
                if _is_dir_safe(child) and "slang" in child.name.lower():
                    add_path(child)

    found = _which_safe("slangc")
    if found:
        add_path(found)
    return cands


def _cross_library(folder):
    locations = [folder]
    if sys.platform == "darwin" and folder.name.lower() == "bin":
        locations.append(folder.parent / "lib")
    return next((path for location in locations for name in _SPVC_DLL_NAMES
                 if _is_file_safe(path := location / name)), None)


def discover_toolchain(sdk=None, slang=None, toolchain_root=None) -> dict:
    """Discover shader toolchain binaries without raising. Fails closed at Toolchain() init."""
    paths: dict[str, Path | None] = {"slangc": None}
    for tool in _SDK_TOOLS:
        paths[tool] = None
    dll_path: Path | None = None
    sdk_dir: Path | None = None

    for cand in _candidate_slang_paths(slang, toolchain_root):
        if _is_file_safe(cand):
            paths["slangc"] = _resolve_safe(cand)
            if paths["slangc"] is not None:
                break

    for folder in _candidate_sdk_dirs(sdk, toolchain_root):
        if not _is_dir_safe(folder):
            continue
        tool_hits = {tool: (folder / _exe_name(tool)) for tool in _SDK_TOOLS}
        dll_hit = _cross_library(folder)
        if all(_is_file_safe(p) for p in tool_hits.values()) and dll_hit is not None:
            resolved_tools = {tool: _resolve_safe(p) for tool, p in tool_hits.items()}
            resolved_dll = _resolve_safe(dll_hit)
            resolved_dir = _resolve_safe(folder)
            if all(resolved_tools.values()) and resolved_dll is not None and resolved_dir is not None:
                for tool, p in resolved_tools.items():
                    paths[tool] = p
                dll_path = resolved_dll
                sdk_dir = resolved_dir
                break

    # Fill individual SDK hits from PATH or partial dirs for accurate missing diagnostics.
    if sdk_dir is None:
        for folder in _candidate_sdk_dirs(sdk, toolchain_root):
            if not _is_dir_safe(folder):
                continue
            for tool in _SDK_TOOLS:
                cand = folder / _exe_name(tool)
                if paths[tool] is None and _is_file_safe(cand):
                    paths[tool] = _resolve_safe(cand)
            if dll_path is None:
                hit = _cross_library(folder)
                if hit is not None:
                    dll_path = _resolve_safe(hit)
                    sdk_dir = _resolve_safe(folder)
        for tool in _SDK_TOOLS:
            if paths[tool] is None:
                w = _which_safe(tool)
                if w is not None:
                    paths[tool] = w

    extra: list[Path] = []
    missing: list[str] = []
    for tool, p in paths.items():
        if p is None or not _is_file_safe(p):
            missing.append(_exe_name(tool))
    if dll_path is None or not _is_file_safe(dll_path):
        missing.append(_SPVC_DLL_NAMES[0])
    if _IS_WIN and paths["slangc"] is not None:
        slang_dll = paths["slangc"].with_name("slang-compiler.dll")
        if _is_file_safe(slang_dll):
            resolved_extra = _resolve_safe(slang_dll)
            if resolved_extra is not None:
                extra.append(resolved_extra)
            else:
                missing.append("slang-compiler.dll")
        else:
            missing.append("slang-compiler.dll")

    return {
        "available": len(missing) == 0,
        "missing": missing,
        "paths": paths,
        "dll": dll_path,
        "sdk_dir": sdk_dir,
        "extra_binaries": extra,
    }


class Toolchain:
    @staticmethod
    def probe(sdk=None, slang=None, toolchain_root=None) -> dict:
        return discover_toolchain(sdk=sdk, slang=slang, toolchain_root=toolchain_root)

    def __init__(self, sdk=None, slang=None, toolchain_root=None):
        found = discover_toolchain(sdk=sdk, slang=slang, toolchain_root=toolchain_root)
        if not found["available"]:
            missing = ", ".join(found["missing"])
            raise ShaderError(
                "toolchain",
                f"missing required shader toolchain binaries ({missing}); "
                "configure --sdk/--slangc or set VULKAN_SDK, NOVA_SLANGC, or NOVA_TOOLCHAIN_ROOT",
            )
        self.paths = {tool: p for tool, p in found["paths"].items() if p is not None}
        self.dll = found["dll"]
        self.sdk_dir = found["sdk_dir"] or self.dll.parent
        binaries = [*self.paths.values(), self.dll, *found["extra_binaries"]]
        versions = {}
        for tool in self.paths:
            arg = {"slangc": "-version", "spirv-cross": "--revision"}.get(tool, "--version")
            output = self.run(tool, [arg], self.sdk_dir, "<toolchain>")
            versions[tool] = self._parse_version(tool, output)
        try:
            sha256_map = {p.name: digest(p.read_bytes()) for p in binaries}
        except OSError as exc:
            raise ShaderError("toolchain", f"cannot read toolchain binary: {exc.strerror or type(exc).__name__}", "<toolchain>") from exc
        self.identity = dict(
            versions=versions,
            sha256=sha256_map,
        )
        # Capture the generator implementation as well as the external tools.
        # Neither absolute paths nor the checkout's line ending policy affect it.
        modules = ("compiler", "container", "cross", "fragments", "nvsh", "package_v2", "reflection", "request", "toolchain")
        self.generator_sha256 = hash_v2([
            [name, digest(Path(__file__).with_name(name + ".py").read_text(encoding="utf-8").encode("utf-8"))]
            for name in modules
        ])

    def v2_tools(self, frontend: str, *, include_es: bool = False) -> list[list[str]]:
        """Return SHADER_PACKAGE.md §2 tools table [[toolName, version, sha256], ...]."""
        names = ["slangc" if frontend == "slang" else "glslangValidator", "spirv-val", "spirv-cross"]
        if include_es and "glslangValidator" not in names:
            names.append("glslangValidator")
        rows = [["nova-shader", "2", self.generator_sha256]]
        for tool in sorted(set(names)):
            exe = self.paths[tool].name
            rows.append([tool, self.identity["versions"][tool], self.identity["sha256"][exe]])
        # Reflection and ESSL output use the shared C API even when the CLI
        # version matches. Pin its bytes independently of the executable.
        rows.append(["spirv-cross-c-shared", self.identity["versions"]["spirv-cross"],
                     self.identity["sha256"][self.dll.name]])
        if frontend == "slang" and "slang-compiler.dll" in self.identity["sha256"]:
            rows.append(["slang-compiler", self.identity["versions"]["slangc"],
                         self.identity["sha256"]["slang-compiler.dll"]])
        return sorted(rows)

    def v2_options(self, frontend: str, stage: str, orientation: str, *, is_essl: bool) -> list[list]:
        """Return SHADER_PACKAGE.md §2 options table [[toolName, [args...]], ...] without host paths."""
        if frontend == "slang":
            opts = [
                ["slangc", ["-target", "spirv", "-profile", "spirv_1_3",
                            "-matrix-layout-column-major", "-fvk-use-entrypoint-name", "-O1"]],
                ["spirv-val", ["--target-env", "vulkan1.1"]],
            ]
        else:
            opts = [
                ["glslangValidator", ["-V", "--target-env", "vulkan1.1", "-S", STAGES[stage]]],
                ["spirv-val", ["--target-env", "vulkan1.1"]],
            ]
        opts.append(["spirv-cross", ["--reflect"]])
        if is_essl:
            cross_args = ["--es", "--version", "300"]
            if stage == "vertex":
                cross_args.append("--fixup-clipspace")
                if orientation == "OffscreenFbo":
                    cross_args.append("--flip-vert-y")
            opts.append(["spirv-cross", cross_args])
            opts.append(["glslangValidator", ["-S", STAGES[stage]]])
        return opts

    def _parse_version(self, tool: str, output: str) -> str:
        lines = [ln.strip() for ln in output.splitlines() if ln.strip()]
        if not lines:
            raise ShaderError("toolchain", f"{tool} produced empty version output", "<toolchain>")
        ver = self._sanitize_paths(re.split(r"(?:^|\s)Timestamp:", lines[0], maxsplit=1)[0].strip(), self.sdk_dir)
        if not ver or len(ver) > 256:
            raise ShaderError("toolchain", f"{tool} produced invalid version string", "<toolchain>")
        try:
            validate_utf8_name(ver, f"{tool}.version", error_code="toolchain")
        except ShaderError as exc:
            raise ShaderError("toolchain", f"{tool} version contains forbidden characters", "<toolchain>") from exc
        return ver

    def _sanitize_paths(self, text: str, directory) -> str:
        msg = text.replace("\\", "/")
        flags = re.IGNORECASE if _IS_WIN else 0
        raw_candidates = [getattr(self, "sdk_dir", None), ROOT, *getattr(self, "paths", {}).values()]
        if directory is not None:
            dir_path = Path(directory)
            raw_candidates.append(dir_path)
            resolved = _resolve_safe(dir_path)
            if resolved is not None:
                raw_candidates.append(resolved)
        unique: dict[str, Path] = {}
        for p in raw_candidates:
            if p is None:
                continue
            posix = p.as_posix()
            unique[posix.lower() if _IS_WIN else posix] = p
        for p in sorted(unique.values(), key=lambda item: len(item.as_posix()), reverse=True):
            posix = p.as_posix()
            msg = re.sub(re.escape(posix + "/"), "", msg, flags=flags)
            msg = re.sub(re.escape(posix), p.name, msg, flags=flags)
        return msg

    def run(self, tool, args, directory, source, *, timeout: float = 45):
        if tool not in self.paths:
            raise ShaderError("toolchain", f"unknown tool {tool!r}", source)
        if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
            raise ShaderError("toolchain", f"invalid timeout {timeout!r}", source)
        argv = [str(self.paths[tool])]
        for raw_arg in args:
            if not isinstance(raw_arg, (str, os.PathLike)):
                raise ShaderError("toolchain", f"{tool}: invalid non-string argument", source)
            arg = os.fspath(raw_arg)
            if not isinstance(arg, str) or any(ch in arg for ch in ("\x00", "\r", "\n")):
                raise ShaderError("toolchain", f"{tool}: argument contains forbidden control characters", source)
            argv.append(arg)
        try:
            result = subprocess.run(
                argv,
                cwd=directory,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                shell=False,
                timeout=timeout,
            )
        except subprocess.TimeoutExpired as exc:
            chunks = []
            for stream in (exc.stdout, exc.stderr):
                if isinstance(stream, (bytes, bytearray)) and stream:
                    chunks.append(stream.decode("utf-8", "replace"))
                elif isinstance(stream, str) and stream:
                    chunks.append(stream)
            detail = self._sanitize_paths(f"{exc}" + (f": {' '.join(chunks)[:500]}" if chunks else ""), directory)
            raise ShaderError("toolchain", f"{tool} invocation timed out: {detail}", source) from exc
        except (OSError, ValueError) as exc:
            safe_err = self._sanitize_paths(str(exc), directory)
            raise ShaderError("toolchain", f"{tool} invocation failed: {safe_err}", source) from exc
        stdout_text = result.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
        stderr_text = result.stderr.decode("utf-8", "replace").replace("\r\n", "\n")
        combined = "\n".join(part for part in (stdout_text.strip(), stderr_text.strip()) if part)
        if result.returncode or (tool == "slangc" and "warning[E38006]" in combined):
            message = self._sanitize_paths(combined, directory)
            if not message:
                message = f"(exit code {result.returncode})"
            slang = re.search(r"-->\s+(.+?):(\d+):(\d+)", message)
            glsl = re.search(r"ERROR:\s+([^:\n]+):(\d+):", message)
            at = (source, 1, 1)
            if slang:
                at = (slang[1], int(slang[2]), int(slang[3]))
            elif glsl and glsl[1] != "0":
                at = (glsl[1], int(glsl[2]), 1)
            code = {"spirv-val": "validation", "spirv-cross": "translation"}.get(tool, "compile")
            if "E38006" in message:
                code = "stage"
            elif "E38000" in message or "Missing entry point" in message:
                code = "entry"
                # The requested symbol has no declaration. Slang may highlight an
                # unrelated helper in the first include. Anchor the request at the TU.
                at = (source, 1, 1)
            raise ShaderError(code, f"{tool}: {message.strip()[:2000]}", *at)
        return stdout_text if stdout_text.strip() else stderr_text

    def compile(self, request, folder):
        spec = request.spec
        if request.source.startswith("-"):
            raise ShaderError("path", "source path must not start with '-'", request.source)
        for name, data in request.files.items():
            path = folder / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        macros = [f"-D{k}={v}" for k, v in spec["defines"].items()]
        if spec["frontend"] == "slang":
            args = [request.source, "-entry", spec["entry"], "-stage", request.stage, "-target", "spirv",
                    "-profile", "spirv_1_3", "-matrix-layout-column-major", "-fvk-use-entrypoint-name", "-O1"]
            tool = "slangc"
        else:
            args = ["-V", "--target-env", "vulkan1.1", "-S", STAGES[request.stage], request.source]
            tool = "glslangValidator"
        self.run(tool, [*args, *macros, "-o", "module.spv"], folder, request.source)
        spv_path = folder / "module.spv"
        if not spv_path.is_file():
            raise ShaderError("compile", f"{tool} did not produce module.spv", request.source)
        binary = spv_path.read_bytes()
        if binary[:8] != bytes.fromhex("0302230700030100"):
            raise ShaderError("profile", "frontend did not emit SPIR-V 1.3", request.source)
        self.run("spirv-val", ["--target-env", "vulkan1.1", "module.spv"], folder, request.source)
        reflect_text = self.run("spirv-cross", ["module.spv", "--reflect"], folder, request.source)
        raw = parse_strict_json(reflect_text.encode("utf-8"), error_code="reflection")
        if not isinstance(raw, dict) or not isinstance(raw.get("entryPoints"), list):
            raise ShaderError("reflection", "malformed spirv-cross reflection JSON: missing entryPoints", request.source)
        entries = []
        for item in raw["entryPoints"]:
            if not isinstance(item, dict) or not isinstance(item.get("name"), str) or not isinstance(item.get("mode"), str):
                raise ShaderError("reflection", "malformed entryPoint entry in spirv-cross reflection JSON", request.source)
            entries.append((item["name"], item["mode"]))
        if entries != [(spec["entry"], STAGES[request.stage])]:
            raise ShaderError("entry", "reflected entry/stage mismatch", request.source)
        return binary, raw
