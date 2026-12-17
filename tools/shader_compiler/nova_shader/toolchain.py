"""Pinned command-line frontends. Keep paths out of all published artifacts."""
import json
from pathlib import Path
import re
import subprocess

from .request import STAGES, ShaderError, digest

TOOLS = Path("C:/AA/.temp/NovaEngine/tools")
SDK = TOOLS / "vulkan-sdk-1.4.363.1/Bin"
SLANG = TOOLS / "slang-2026.24/bin/slangc.exe"


class Toolchain:
    def __init__(self, sdk=SDK, slang=SLANG):
        self.paths = {"slangc": Path(slang).resolve()}
        for tool in ("spirv-val", "spirv-cross", "glslangValidator"):
            self.paths[tool] = (Path(sdk) / (tool + ".exe")).resolve()
        self.dll = (Path(sdk) / "spirv-cross-c-shared.dll").resolve()
        binaries = [*self.paths.values(), self.dll, self.paths["slangc"].with_name("slang-compiler.dll")]
        for binary in binaries:
            if not binary.is_file():
                raise ShaderError("toolchain", f"missing {binary}")
        versions = {}
        for tool in self.paths:
            arg = {"slangc": "-version", "spirv-cross": "--revision"}.get(tool, "--version")
            output = self.run(tool, [arg], sdk, "<toolchain>")
            versions[tool] = output.splitlines()[0].split(" Timestamp:")[0].strip()
        self.identity = dict(versions=versions, sha256={p.name: digest(p.read_bytes()) for p in binaries})

    def run(self, tool, args, directory, source):
        try:
            result = subprocess.run([str(self.paths[tool]), *map(str, args)], cwd=directory,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=45)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise ShaderError("toolchain", f"{tool} invocation failed: {exc}", source) from exc
        output = result.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
        if result.returncode or (tool == "slangc" and "warning[E38006]" in output):
            message = output.replace("\\", "/").replace(Path(directory).resolve().as_posix() + "/", "")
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
