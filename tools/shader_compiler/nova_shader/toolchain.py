"""Dynamic discovery for offline shader compiler frontends.

Never hardcode machine-local paths and never leak host paths into published artifacts.
Fails closed when any required external tool binary is missing.
"""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from .request import ROOT, STAGES, ShaderError, digest, hash_v2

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


def _candidate_sdk_dirs(sdk=None, toolchain_root=None) -> list[Path]:
    dirs: list[Path] = []
    seen: set[str] = set()

    def add(path_val):
        if not path_val:
            return
        p = Path(path_val)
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
        if not root:
            continue
        rp = Path(root)
        add(rp)
        if rp.is_dir():
            for child in sorted(rp.iterdir()):
                if child.is_dir() and "vulkan" in child.name.lower():
                    add(child)

    found = shutil.which("spirv-cross")
    if found:
        add(Path(found).parent)
    return dirs


def _candidate_slang_paths(slang=None, toolchain_root=None) -> list[Path]:
    cands: list[Path] = []
    seen: set[str] = set()
    exe = _exe_name("slangc")

    def add_path(val):
        if not val:
            return
        p = Path(val)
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
        if not root:
            continue
        rp = Path(root)
        add_path(rp)
        if rp.is_dir():
            for child in sorted(rp.iterdir()):
                if child.is_dir() and "slang" in child.name.lower():
                    add_path(child)

    found = shutil.which("slangc")
    if found:
        add_path(found)
    return cands


def _cross_library(folder):
    locations = [folder]
    if sys.platform == "darwin" and folder.name.lower() == "bin":
        locations.append(folder.parent / "lib")
    return next((path for location in locations for name in _SPVC_DLL_NAMES
                 if (path := location / name).is_file()), None)


def discover_toolchain(sdk=None, slang=None, toolchain_root=None) -> dict:
    """Discover shader toolchain binaries without raising. Fails closed at Toolchain() init."""
    paths: dict[str, Path | None] = {"slangc": None}
    for tool in _SDK_TOOLS:
        paths[tool] = None
    dll_path: Path | None = None
    sdk_dir: Path | None = None

    for cand in _candidate_slang_paths(slang, toolchain_root):
        if cand.is_file():
            paths["slangc"] = cand.resolve()
            break

    for folder in _candidate_sdk_dirs(sdk, toolchain_root):
        if not folder.is_dir():
            continue
        tool_hits = {tool: (folder / _exe_name(tool)) for tool in _SDK_TOOLS}
        dll_hit = _cross_library(folder)
        if all(p.is_file() for p in tool_hits.values()) and dll_hit is not None:
            for tool, p in tool_hits.items():
                paths[tool] = p.resolve()
            dll_path = dll_hit.resolve()
            sdk_dir = folder.resolve()
            break

    # Fill individual SDK hits from PATH or partial dirs for accurate missing diagnostics.
    if sdk_dir is None:
        for folder in _candidate_sdk_dirs(sdk, toolchain_root):
            if not folder.is_dir():
                continue
            for tool in _SDK_TOOLS:
                cand = folder / _exe_name(tool)
                if paths[tool] is None and cand.is_file():
                    paths[tool] = cand.resolve()
            if dll_path is None:
                hit = _cross_library(folder)
                if hit is not None:
                    dll_path = hit.resolve()
                    sdk_dir = folder.resolve()
        for tool in _SDK_TOOLS:
            if paths[tool] is None:
                w = shutil.which(tool)
                if w:
                    paths[tool] = Path(w).resolve()

    extra: list[Path] = []
    missing: list[str] = []
    for tool, p in paths.items():
        if p is None or not p.is_file():
            missing.append(_exe_name(tool))
    if dll_path is None or not dll_path.is_file():
        missing.append(_SPVC_DLL_NAMES[0])
    if _IS_WIN and paths["slangc"] is not None:
        slang_dll = paths["slangc"].with_name("slang-compiler.dll")
        if slang_dll.is_file():
            extra.append(slang_dll.resolve())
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
            lines = [ln.strip() for ln in output.splitlines() if ln.strip()]
            if not lines:
                raise ShaderError("toolchain", f"{tool} produced empty version output", "<toolchain>")
            versions[tool] = lines[0].split(" Timestamp:")[0].strip()
        self.identity = dict(
            versions=versions,
            sha256={p.name: digest(p.read_bytes()) for p in binaries},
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

    def _sanitize_paths(self, text: str, directory) -> str:
        msg = text.replace("\\", "/")
        flags = re.IGNORECASE if _IS_WIN else 0
        candidates = [Path(directory).resolve(), self.sdk_dir, ROOT, *self.paths.values()]
        for p in candidates:
            if p is None:
                continue
            posix = p.as_posix()
            msg = re.sub(re.escape(posix + "/"), "", msg, flags=flags)
            msg = re.sub(re.escape(posix), p.name, msg, flags=flags)
        return msg

    def run(self, tool, args, directory, source):
        try:
            result = subprocess.run(
                [str(self.paths[tool]), *map(str, args)],
                cwd=directory,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                timeout=45,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            safe_err = self._sanitize_paths(str(exc), directory)
            raise ShaderError("toolchain", f"{tool} invocation failed: {safe_err}", source) from exc
        output = result.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
        if result.returncode or (tool == "slangc" and "warning[E38006]" in output):
            message = self._sanitize_paths(output, directory)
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
        return output

    def compile(self, request, folder):
        spec = request.spec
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
        binary = (folder / "module.spv").read_bytes()
        if binary[:8] != bytes.fromhex("0302230700030100"):
            raise ShaderError("profile", "frontend did not emit SPIR-V 1.3", request.source)
        self.run("spirv-val", ["--target-env", "vulkan1.1", "module.spv"], folder, request.source)
        raw = json.loads(self.run("spirv-cross", ["module.spv", "--reflect"], folder, request.source))
        entries = [(item["name"], item["mode"]) for item in raw["entryPoints"]]
        if entries != [(spec["entry"], STAGES[request.stage])]:
            raise ShaderError("entry", "reflected entry/stage mismatch", request.source)
        return binary, raw
