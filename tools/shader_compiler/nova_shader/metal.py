"""iPhoneOS shader compilation. Only the explicit Metal target probes Xcode."""
import ctypes as ct
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory

from .cross import BINDING, SET, UBO, Cross
from .metal_bundle import validate_device_library
from .request import NAME, Request, ShaderError, canonical_v2, digest


def _version(key: str) -> int:
    value = os.environ.get(key, "")
    if not re.fullmatch(r"[1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2}))?", value):
        raise ShaderError("shader_target", f"set {key} to major.minor[.patch]")
    major, minor, patch = [int(x) for x in (value.split(".") + ["0"])[:3]]
    if major > 65535 or minor > 255 or patch > 255:
        raise ShaderError("shader_target", f"{key} exceeds NVSH 16/8/8")
    return major << 16 | minor << 8 | patch


def read_versions() -> tuple[int, int]:
    ios, msl = _version("NOVA_IOS_MIN_VERSION"), _version("NOVA_MSL_VERSION")
    if msl & 255 or ((msl >> 8) & 255) > 99:
        raise ShaderError("shader_target", "MSL language selection requires major.minor with zero patch")
    return ios, msl


def _dotted(v: int) -> str:
    return f"{v >> 16}.{(v >> 8) & 255}" + (f".{v & 255}" if v & 255 else "")


# spirv_cross_c.h: spvc_msl_resource_binding_2, SPVC_BACKEND_MSL and MSL compiler options.
class _Binding(ct.Structure):
    _fields_ = [(name, ct.c_uint32) for name in ("stage", "group", "binding", "count", "buffer", "texture", "sampler")]


_MSL, _VERSION, _PLATFORM, _IOS = 3, 0x08000011, 0x0800001F, 0
_MODELS = {"vertex": 0, "fragment": 4}
_KINDS = {"buffer": UBO, "texture": 10, "sampler": 11}
_LIMITS = {"buffer": 31, "texture": 8, "sampler": 16}


def _bind_resources(cross: Cross, compiler, stage: str, reflection: dict) -> dict:
    """Compare the original SPIR-V slots before assigning per-stage Metal slots."""
    lib = cross.lib
    resources = ct.c_void_p()
    cross.check(lib.spvc_compiler_create_shader_resources(compiler, ct.byref(resources)))
    variables = {}
    for kind, resource_type in _KINDS.items():
        for resource in cross.resources(resources, resource_type):
            slot = tuple(lib.spvc_compiler_get_decoration(compiler, resource.id, d) for d in (SET, BINDING))
            if slot in variables or slot[0] >= 4 or slot[1] >= 16:
                raise ShaderError("shader_stage", "invalid or duplicate Metal descriptor")
            variables[slot] = (kind, resource.id)
    indices = dict(buffer=2 if stage == "vertex" else 0, sampler=0, texture=0)
    expected, assigned = [], {}
    for (group, binding), (kind, resource_id) in sorted(variables.items()):
        index = indices[kind]
        if index >= _LIMITS[kind]:
            raise ShaderError("shader_stage", f"Metal {kind} index exceeds stage limit")
        indices[kind] += 1
        expected.append([group, binding, 0, kind, index])
        assigned[resource_id] = index
    rows = reflection.get("metalBindings")
    if canonical_v2(rows) != canonical_v2(expected):
        raise ShaderError("shader_stage", "Metal reflection does not match SPIR-V resource slots")
    for group, binding, _, kind, index in expected:
        record = _Binding(_MODELS[stage], group, binding, 1)
        setattr(record, kind, index)
        cross.check(lib.spvc_compiler_msl_add_resource_binding_2(compiler, ct.byref(record)))
    return assigned


def _translate(cross: Cross, stage: str, entry: str, target: str, version: int, reflection: dict) -> bytes:
    lib = cross.lib
    lib.spvc_compiler_rename_entry_point.argtypes = [ct.c_void_p, ct.c_char_p, ct.c_char_p, ct.c_int]
    lib.spvc_compiler_set_entry_point.argtypes = [ct.c_void_p, ct.c_char_p, ct.c_int]
    lib.spvc_compiler_msl_add_resource_binding_2.argtypes = [ct.c_void_p, ct.POINTER(_Binding)]
    lib.spvc_compiler_msl_get_automatic_resource_binding.argtypes = [ct.c_void_p, ct.c_uint32]
    lib.spvc_compiler_msl_get_automatic_resource_binding.restype = ct.c_uint32
    ir, compiler, options = ct.c_void_p(), ct.c_void_p(), ct.c_void_p()
    cross.check(lib.spvc_context_parse_spirv(cross.ctx, cross.words, len(cross.words), ct.byref(ir)))
    cross.check(lib.spvc_context_create_compiler(cross.ctx, _MSL, ir, 1, ct.byref(compiler)))
    cross.check(lib.spvc_compiler_set_entry_point(compiler, entry.encode(), _MODELS[stage]))
    cross.check(lib.spvc_compiler_rename_entry_point(compiler, entry.encode(), target.encode(), _MODELS[stage]))
    cross.check(lib.spvc_compiler_create_compiler_options(compiler, ct.byref(options)))
    cross.check(lib.spvc_compiler_options_set_uint(options, _PLATFORM, _IOS))
    cross.check(lib.spvc_compiler_options_set_uint(options, _VERSION, version))
    cross.check(lib.spvc_compiler_install_compiler_options(compiler, options))
    assigned = _bind_resources(cross, compiler, stage, reflection)
    text = ct.c_char_p()
    cross.check(lib.spvc_compiler_compile(compiler, ct.byref(text)))
    source = text.value or b""
    if not re.search(rb"(?m)^" + stage.encode() + rb"\s+\w+\s+" + target.encode() + rb"\(", source):
        raise ShaderError("shader_stage", "SPIRV-Cross produced the wrong Metal entry")
    for rid, expected in assigned.items():
        if lib.spvc_compiler_msl_get_automatic_resource_binding(compiler, rid) != expected:
            raise ShaderError("shader_stage", "SPIRV-Cross Metal slot mismatch")
    return source


class MetalCompiler:
    def __init__(self, tools):
        self.tools = tools
        self.min_ios, self.msl_version = read_versions()
        self._xcrun = None
        self._apple_tools = None

    def translate_stage(self, *, spirv: bytes, stage: str, source_entry: str, reflection: dict):
        if stage not in _MODELS or not re.fullmatch(NAME, source_entry):
            raise ShaderError("shader_stage", "expected vertex or fragment and a source entry")
        if spirv[:8] != bytes.fromhex("0302230700030100"):
            raise ShaderError("shader_stage", "Metal translation requires validated SPIR-V 1.3")
        version = (self.msl_version >> 16) * 10000 + ((self.msl_version >> 8) & 255) * 100
        target = "nova_" + stage
        request = Request("metal", "<metal>", source_entry, stage)
        try:
            with Cross(self.tools.dll, spirv, request) as cross:
                source = _translate(cross, stage, source_entry, target, version, reflection)
        except (OSError, AttributeError) as exc:
            raise ShaderError("toolchain", "missing SPIRV-Cross MSL C API") from exc
        return source, target

    def _run(self, args: list[str], folder: Path, *, source: bytes | None = None) -> str:
        try:
            result = subprocess.run([str(self._xcrun), "--sdk", "iphoneos", *args], cwd=folder,
                                    input=source, capture_output=True, timeout=120, check=False)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise ShaderError("toolchain", f"xcrun {args[0]} failed: {type(exc).__name__}") from exc
        if result.returncode:
            output = (result.stderr or result.stdout).decode("utf-8", errors="replace")
            detail = output.replace(str(folder), "<stage>")[:1500]
            raise ShaderError("compile" if "-o" in args else "toolchain", f"xcrun {args[0]}: {detail}")
        return result.stdout.decode("utf-8", errors="replace").strip()

    def _discover(self, folder: Path):
        command = shutil.which(os.environ.get("NOVA_XCRUN", "xcrun"))
        if not command:
            raise ShaderError("toolchain", "ios/Metal requires Xcode xcrun and the iPhoneOS Metal toolchain")
        self._xcrun = Path(command).resolve()
        metal = Path(self._run(["--find", "metal"], folder))
        sdk = self._run(["--show-sdk-version"], folder)
        sdk_build = self._run(["--show-sdk-build-version"], folder)
        version = self._run(["metal", "--version"], folder)
        xcode = self._run(["xcodebuild", "-version"], folder)
        if not metal.is_absolute() or not metal.is_file() or not (sdk and sdk_build and version and xcode):
            raise ShaderError("toolchain", "incomplete Xcode or iPhoneOS Metal identity")
        self._apple_tools = [
            ["apple-metal", version.splitlines()[0], digest(metal.read_bytes())],
            ["nova-metal", "1", digest(Path(__file__).read_text(encoding="utf-8").encode())],
            ["xcrun", f"{' '.join(xcode.split())} iPhoneOS {sdk} {sdk_build}", digest(self._xcrun.read_bytes())],
        ]

    def compile_stage(self, *, spirv: bytes, stage: str, source_entry: str, reflection: dict, directory: Path):
        source, entry = self.translate_stage(spirv=spirv, stage=stage, source_entry=source_entry, reflection=reflection)
        # Apple uses platform-specific names up to MSL 2.4 and unified names from MSL 3.
        standard = "ios-metal" if self.msl_version < (3 << 16) else "metal"
        minimum = "-mios-version-min=" + _dotted(self.min_ios)
        # A source file embeds its absolute path in AIR, making variant keys
        # depend on the random scratch directory. Feed the exact MSL bytes on stdin.
        metal = ["-std=" + standard + _dotted(self.msl_version), minimum, "-c", "-x", "metal", "-"]
        with TemporaryDirectory(prefix="metal-", dir=directory) as temp:
            folder = Path(temp)
            if self._apple_tools is None:
                self._discover(folder)
            self._run(["metal", *metal, "-o", "stage.air"], folder, source=source)
            air = folder / "stage.air"
            if not air.is_file() or not air.stat().st_size:
                raise ShaderError("shader_stage", "metal did not produce AIR")
            # The linker otherwise targets the installed SDK, ignoring the AIR minimum.
            self._run(["metal", minimum, "stage.air", "-o", "stage.metallib"], folder)
            library = folder / "stage.metallib"
            if not library.is_file() or not 4 < library.stat().st_size <= 64 * 1024 * 1024:
                raise ShaderError("shader_stage", "invalid Metal device library length")
            payload = library.read_bytes()
            validate_device_library(payload, self.min_ios, self.msl_version)
            # Offline evidence belongs to the build directory, never the game payload.
            receipt = dict(spirv=digest(spirv), msl=digest(source), air=digest(air.read_bytes()), library=digest(payload))
            (directory / ("metal-" + receipt["library"] + ".json")).write_bytes(canonical_v2(receipt))
        options = [
            ["spirv-cross-c-shared", ["msl", "ios", _dotted(self.msl_version), stage, source_entry, entry,
                                     canonical_v2(reflection["metalBindings"]).decode()]],
            ["xcrun", ["--sdk", "iphoneos", "metal", *metal]],
            ["xcrun", ["--sdk", "iphoneos", "metal", minimum]],
            # Pin the three intermediate inputs. The final payload has a separate
            # digest and is deliberately excluded from the variant input key.
            ["nova-metal", [f"{name}-sha256={receipt[name]}" for name in ("spirv", "msl", "air")]],
        ]
        return payload, entry, self._apple_tools, options
