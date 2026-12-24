"""iPhoneOS shader compilation. Only the explicit Metal target probes Xcode."""
import ctypes as ct
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory

from .cross import BINDING, SET, UBO, Cross
from .metal_bundle import (
    METAL_STAGE_LIMITS,
    MIN_IOS_BASELINE,
    MIN_MSL_BASELINE,
    _MTLB_STAGE_TYPE,
    validate_device_library,
)
from .request import NAME, Request, ShaderError, canonical_v2, digest, validate_utf8_name


def _has_forbidden_chars(raw: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in raw)


def _safe_env_path() -> str:
    env_path = os.environ.get("PATH", "")
    safe = []
    for entry in env_path.split(os.pathsep):
        raw = entry.strip()
        if not raw or _has_forbidden_chars(raw):
            continue
        try:
            p = Path(raw)
            if p.is_absolute():
                safe.append(str(p))
        except (OSError, ValueError):
            continue
    return os.pathsep.join(safe)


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
    if ios < MIN_IOS_BASELINE:
        raise ShaderError("shader_target", "iOS deployment target must be >= 15.0 (ADR-0031)")
    if msl & 255 or ((msl >> 8) & 255) > 99:
        raise ShaderError("shader_target", "MSL language selection requires major.minor with zero patch")
    if msl < MIN_MSL_BASELINE:
        raise ShaderError("shader_target", "MSL language version must be >= 2.4 (ADR-0031)")
    return ios, msl


def _dotted(v: int) -> str:
    return f"{v >> 16}.{(v >> 8) & 255}" + (f".{v & 255}" if v & 255 else "")


# spirv_cross_c.h: spvc_msl_resource_binding_2, SPVC_BACKEND_MSL and MSL compiler options.
class _Binding(ct.Structure):
    _fields_ = [(name, ct.c_uint32) for name in ("stage", "group", "binding", "count", "buffer", "texture", "sampler")]


_MSL, _VERSION, _PLATFORM, _IOS = 3, 0x08000011, 0x0800001F, 0
_MODELS = {"vertex": 0, "fragment": 4, "compute": 5}
_ENTRY_QUALIFIERS = {"vertex": b"vertex", "fragment": b"fragment", "compute": b"kernel"}
_SSBO, _STORAGE_IMAGE, _SEPARATE_IMAGE, _SEPARATE_SAMPLERS = 2, 6, 10, 11
_RESOURCE_TYPES = (
    (UBO, "buffer", False),
    (_SSBO, "buffer", True),
    (_STORAGE_IMAGE, "texture", True),
    (_SEPARATE_IMAGE, "texture", False),
    (_SEPARATE_SAMPLERS, "sampler", False),
)
# Subpass inputs, combined sampled images, atomic counters, push constants, acceleration structures.
_FORBIDDEN_RESOURCE_TYPES = (5, 7, 8, 9, 12)
_DECORATION_NON_WRITABLE = 24
_EXECUTION_MODE_LOCAL_SIZE = 17
_MAX_WORKGROUP_AXIS = 1024
_MAX_WORKGROUP_INVOCATIONS = 1024
_LIMITS = METAL_STAGE_LIMITS


def _expected_layout_kind(resource_type: int, non_writable: bool) -> str:
    if resource_type == UBO:
        return "buffer"
    if resource_type == _SSBO:
        return "storage_buffer_ro" if non_writable else "storage_buffer_rw"
    if resource_type == _STORAGE_IMAGE:
        return "storage_texture_ro" if non_writable else "storage_texture_rw"
    if resource_type == _SEPARATE_IMAGE:
        return "texture"
    return "sampler"


def _bind_resources(cross: Cross, compiler, stage: str, reflection: dict) -> dict:
    """Compare the original SPIR-V slots before assigning per-stage Metal slots."""
    lib = cross.lib
    resources = ct.c_void_p()
    cross.check(lib.spvc_compiler_create_shader_resources(compiler, ct.byref(resources)))
    for forbidden_type in _FORBIDDEN_RESOURCE_TYPES:
        if cross.resources(resources, forbidden_type):
            raise ShaderError("shader_stage", f"unsupported SPIR-V resource type {forbidden_type} for Metal")
    variables = {}
    for resource_type, kind, is_storage in _RESOURCE_TYPES:
        for resource in cross.resources(resources, resource_type):
            slot = tuple(lib.spvc_compiler_get_decoration(compiler, resource.id, d) for d in (SET, BINDING))
            if slot in variables or slot[0] >= 4 or slot[1] >= 16:
                raise ShaderError("shader_stage", "invalid or duplicate Metal descriptor")
            non_writable = False
            if is_storage:
                non_writable = bool(
                    lib.spvc_compiler_has_decoration(compiler, resource.id, _DECORATION_NON_WRITABLE)
                    or lib.spvc_compiler_has_member_decoration(compiler, resource.base, 0, _DECORATION_NON_WRITABLE)
                )
                if not non_writable and stage != "compute":
                    raise ShaderError(
                        "shader_stage",
                        f"writable storage resource at ({slot[0]},{slot[1]}) is only allowed in compute stage",
                    )
            variables[slot] = (kind, resource.id, resource_type, non_writable)
    indices = dict(buffer=2 if stage == "vertex" else 0, sampler=0, texture=0)
    expected, assigned = [], {}
    for (group, binding), (kind, resource_id, resource_type, non_writable) in sorted(variables.items()):
        index = indices[kind]
        if index >= _LIMITS[kind]:
            raise ShaderError("shader_stage", f"Metal {kind} index exceeds stage limit")
        indices[kind] += 1
        expected.append([group, binding, 0, kind, index])
        assigned[resource_id] = (kind, index)
    rows = reflection.get("metalBindings")
    if canonical_v2(rows) != canonical_v2(expected):
        raise ShaderError("shader_stage", "Metal reflection does not match SPIR-V resource slots")
    layout = reflection.get("layout")
    if isinstance(layout, dict) and isinstance(layout.get("resources"), list):
        reflected_kinds = {}
        for r in layout["resources"]:
            if (not isinstance(r, (list, tuple)) or len(r) < 3
                    or type(r[0]) is not int or type(r[1]) is not int or not isinstance(r[2], str)):
                raise ShaderError("shader_stage", "malformed Metal reflection layout resource entry")
            reflected_kinds[(r[0], r[1])] = r[2]
        expected_kinds = {
            slot: _expected_layout_kind(rtype, nw)
            for slot, (_, _, rtype, nw) in variables.items()
        }
        if reflected_kinds != expected_kinds:
            raise ShaderError("shader_stage", "Metal storage access/kind disagrees with SPIR-V reflection")
    for group, binding, _, kind, index in expected:
        record = _Binding(_MODELS[stage], group, binding, 1)
        setattr(record, kind, index)
        cross.check(lib.spvc_compiler_msl_add_resource_binding_2(compiler, ct.byref(record)))
    return assigned


def _verify_entry_bindings(source: bytes, qualifier: bytes, target: bytes, assigned: dict) -> None:
    match = re.search(rb"(?m)^" + qualifier + rb"\s+\w+\s+" + re.escape(target) + rb"\(([^\{]*)\)\s*\{", source, re.S)
    if not match:
        raise ShaderError("shader_stage", "SPIRV-Cross produced the wrong Metal entry")
    params = match.group(1)
    seen = set()
    for kind_bytes, idx_bytes in re.findall(rb"\[\[(buffer|texture|sampler)\((\d+)\)\]\]", params):
        slot = (kind_bytes.decode("ascii"), int(idx_bytes))
        if slot in seen:
            raise ShaderError("shader_stage", f"duplicate Metal argument binding {slot} in emitted MSL")
        seen.add(slot)
    for kind, index in assigned.values():
        if (kind, index) not in seen:
            raise ShaderError("shader_stage", f"emitted MSL entry missing expected [[{kind}({index})]] binding")


def _translate(cross: Cross, stage: str, entry: str, target: str, version: int, reflection: dict) -> tuple[bytes, list[int] | None]:
    lib = cross.lib
    lib.spvc_compiler_rename_entry_point.argtypes = [ct.c_void_p, ct.c_char_p, ct.c_char_p, ct.c_int]
    lib.spvc_compiler_set_entry_point.argtypes = [ct.c_void_p, ct.c_char_p, ct.c_int]
    lib.spvc_compiler_msl_add_resource_binding_2.argtypes = [ct.c_void_p, ct.POINTER(_Binding)]
    lib.spvc_compiler_msl_get_automatic_resource_binding.argtypes = [ct.c_void_p, ct.c_uint32]
    lib.spvc_compiler_msl_get_automatic_resource_binding.restype = ct.c_uint32
    lib.spvc_compiler_has_decoration.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_uint32]
    lib.spvc_compiler_has_decoration.restype = ct.c_uint8
    lib.spvc_compiler_has_member_decoration.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_uint32, ct.c_uint32]
    lib.spvc_compiler_has_member_decoration.restype = ct.c_uint8
    lib.spvc_compiler_get_execution_mode_argument_by_index.argtypes = [ct.c_void_p, ct.c_int, ct.c_uint32]
    lib.spvc_compiler_get_execution_mode_argument_by_index.restype = ct.c_uint32
    ir, compiler, options = ct.c_void_p(), ct.c_void_p(), ct.c_void_p()
    cross.check(lib.spvc_context_parse_spirv(cross.ctx, cross.words, len(cross.words), ct.byref(ir)))
    cross.check(lib.spvc_context_create_compiler(cross.ctx, _MSL, ir, 1, ct.byref(compiler)))
    cross.check(lib.spvc_compiler_set_entry_point(compiler, entry.encode(), _MODELS[stage]))
    cross.check(lib.spvc_compiler_rename_entry_point(compiler, entry.encode(), target.encode(), _MODELS[stage]))
    workgroup_size = None
    if stage == "compute":
        wg = [int(lib.spvc_compiler_get_execution_mode_argument_by_index(compiler, _EXECUTION_MODE_LOCAL_SIZE, i))
              for i in range(3)]
        if any(d <= 0 or d > _MAX_WORKGROUP_AXIS for d in wg) or wg[0] * wg[1] * wg[2] > _MAX_WORKGROUP_INVOCATIONS:
            raise ShaderError("shader_stage", f"invalid Metal compute threadgroup size {wg!r}")
        if "workgroupSize" in reflection and list(reflection["workgroupSize"]) != wg:
            raise ShaderError("shader_stage", "Metal compute workgroupSize disagrees with SPIR-V LocalSize")
        workgroup_size = wg
    cross.check(lib.spvc_compiler_create_compiler_options(compiler, ct.byref(options)))
    cross.check(lib.spvc_compiler_options_set_uint(options, _PLATFORM, _IOS))
    cross.check(lib.spvc_compiler_options_set_uint(options, _VERSION, version))
    cross.check(lib.spvc_compiler_install_compiler_options(compiler, options))
    assigned = _bind_resources(cross, compiler, stage, reflection)
    text = ct.c_char_p()
    cross.check(lib.spvc_compiler_compile(compiler, ct.byref(text)))
    source = text.value or b""
    _verify_entry_bindings(source, _ENTRY_QUALIFIERS[stage], target.encode(), assigned)
    for rid, (_, expected) in assigned.items():
        if lib.spvc_compiler_msl_get_automatic_resource_binding(compiler, rid) != expected:
            raise ShaderError("shader_stage", "SPIRV-Cross Metal slot mismatch")
    return source, workgroup_size


class MetalCompiler:
    def __init__(self, tools):
        self.tools = tools
        self.min_ios, self.msl_version = read_versions()
        self._xcrun = None
        self._apple_tools = None

    def translate_stage(self, *, spirv: bytes, stage: str, source_entry: str, reflection: dict,
                        target_entry: str | None = None):
        if (not isinstance(stage, str) or stage not in _MODELS
                or not isinstance(source_entry, str) or not re.fullmatch(NAME, source_entry)):
            raise ShaderError("shader_stage", "expected vertex, fragment or compute and a source entry")
        if not isinstance(spirv, (bytes, bytearray)) or spirv[:8] != bytes.fromhex("0302230700030100"):
            raise ShaderError("shader_stage", "Metal translation requires validated SPIR-V 1.3")
        if not isinstance(reflection, dict):
            raise ShaderError("shader_stage", "Metal reflection must be a JSON object")
        version = (self.msl_version >> 16) * 10000 + ((self.msl_version >> 8) & 255) * 100
        target = ("nova_" + stage) if target_entry is None else target_entry
        if not isinstance(target, str) or not re.fullmatch(NAME, target) or len(target.encode("utf-8")) > 127:
            raise ShaderError("shader_stage", "invalid Metal target entry identifier")
        request = Request("metal", "<metal>", source_entry, stage)
        try:
            with Cross(self.tools.dll, spirv, request) as cross:
                source, _wg = _translate(cross, stage, source_entry, target, version, reflection)
        except (OSError, AttributeError) as exc:
            raise ShaderError("toolchain", "missing SPIRV-Cross MSL C API") from exc
        return source, target

    def _sanitize(self, text: str, folder: Path) -> str:
        msg = text.replace("\\", "/")
        cands = [folder]
        try:
            cands.append(folder.resolve())
        except (OSError, ValueError):
            pass
        if self._xcrun is not None:
            cands.extend([self._xcrun, self._xcrun.parent])
        for p in sorted({c.as_posix(): c for c in cands}.values(), key=lambda x: len(x.as_posix()), reverse=True):
            posix = p.as_posix()
            msg = msg.replace(posix + "/", "").replace(posix, "<stage>" if p in (folder, folder.resolve()) else p.name)
        return msg.replace(str(folder), "<stage>")

    def _run(self, args: list[str], folder: Path, *, source: bytes | None = None) -> str:
        if not args:
            raise ShaderError("toolchain", "xcrun invocation requires arguments")
        argv = [str(self._xcrun), "--sdk", "iphoneos"]
        for raw_arg in args:
            if not isinstance(raw_arg, (str, os.PathLike)):
                raise ShaderError("toolchain", "xcrun: invalid non-string argument")
            arg = os.fspath(raw_arg)
            if not isinstance(arg, str) or any(ch in arg for ch in ("\x00", "\r", "\n")):
                raise ShaderError("toolchain", "xcrun: argument contains forbidden control characters")
            argv.append(arg)
        try:
            result = subprocess.run(argv, cwd=folder, input=source, capture_output=True,
                                    shell=False, timeout=120, check=False)
        except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
            raise ShaderError("toolchain", f"xcrun {args[0]} failed: {type(exc).__name__}") from exc
        if result.returncode:
            stderr_text = result.stderr.decode("utf-8", errors="replace").strip()
            stdout_text = result.stdout.decode("utf-8", errors="replace").strip()
            output = "\n".join(part for part in (stderr_text, stdout_text) if part)
            detail = self._sanitize(output, folder)[:1500] if output else f"(exit code {result.returncode})"
            raise ShaderError("compile" if "-o" in args else "toolchain", f"xcrun {args[0]}: {detail}")
        return result.stdout.decode("utf-8", errors="replace").strip()

    def _discover(self, folder: Path):
        raw_cmd = os.environ.get("NOVA_XCRUN", "xcrun")
        if not isinstance(raw_cmd, str) or not raw_cmd.strip() or _has_forbidden_chars(raw_cmd):
            raise ShaderError("toolchain", "invalid NOVA_XCRUN path")
        if ("/" in raw_cmd or "\\" in raw_cmd) and not Path(raw_cmd).is_absolute():
            raise ShaderError("toolchain", "NOVA_XCRUN with path separators must be absolute")
        safe_path = _safe_env_path()
        command = shutil.which(raw_cmd) if Path(raw_cmd).is_absolute() else shutil.which(raw_cmd, path=safe_path)
        if not command:
            raise ShaderError("toolchain", "ios/Metal requires Xcode xcrun and the iPhoneOS Metal toolchain")
        resolved_cmd = Path(command).resolve()
        if not resolved_cmd.is_file():
            raise ShaderError("toolchain", "ios/Metal requires Xcode xcrun and the iPhoneOS Metal toolchain")
        if not Path(raw_cmd).is_absolute():
            cwd_resolved = Path.cwd().resolve()
            safe_dirs = {Path(d).resolve() for d in safe_path.split(os.pathsep) if d}
            if resolved_cmd.parent == cwd_resolved and cwd_resolved not in safe_dirs:
                raise ShaderError("toolchain", "refusing to execute xcrun from current working directory")
        self._xcrun = resolved_cmd
        metal_raw = self._run(["--find", "metal"], folder)
        if not metal_raw or _has_forbidden_chars(metal_raw):
            raise ShaderError("toolchain", "incomplete Xcode or iPhoneOS Metal identity")
        metal = Path(metal_raw)
        sdk = self._run(["--show-sdk-version"], folder)
        sdk_build = self._run(["--show-sdk-build-version"], folder)
        version = self._run(["metal", "--version"], folder)
        xcode = self._run(["xcodebuild", "-version"], folder)
        if not metal.is_absolute() or not metal.is_file() or not (sdk and sdk_build and version and xcode):
            raise ShaderError("toolchain", "incomplete Xcode or iPhoneOS Metal identity")
        ver_line = self._sanitize(version.splitlines()[0].strip(), folder)
        xcrun_ver = self._sanitize(f"{' '.join(xcode.split())} iPhoneOS {sdk} {sdk_build}", folder)
        validate_utf8_name(ver_line, "apple-metal.version", error_code="toolchain")
        validate_utf8_name(xcrun_ver, "xcrun.version", error_code="toolchain")
        try:
            metal_sha = digest(metal.read_bytes())
            xcrun_sha = digest(self._xcrun.read_bytes())
        except OSError as exc:
            raise ShaderError("toolchain", f"cannot read Apple Metal binaries: {exc.strerror or type(exc).__name__}") from exc
        self._apple_tools = [
            ["apple-metal", ver_line, metal_sha],
            ["nova-metal", "1", digest(Path(__file__).read_text(encoding="utf-8").encode())],
            ["xcrun", xcrun_ver, xcrun_sha],
        ]

    def compile_stage(self, *, spirv: bytes, stage: str, source_entry: str, reflection: dict, directory: Path,
                      target_entry: str | None = None):
        if not isinstance(reflection, dict) or not isinstance(reflection.get("metalBindings"), list):
            raise ShaderError("shader_stage", "Metal reflection missing metalBindings list")
        source, entry = self.translate_stage(
            spirv=spirv, stage=stage, source_entry=source_entry, reflection=reflection, target_entry=target_entry,
        )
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
            functions = validate_device_library(payload, self.min_ios, self.msl_version)
            if entry not in functions:
                raise ShaderError("shader_stage", f"linked Metal library missing entry {entry!r}")
            if functions[entry] != _MTLB_STAGE_TYPE[stage]:
                raise ShaderError("shader_stage", f"linked Metal library function {entry!r} has wrong stage type")
            # Offline evidence belongs to the build directory, never the game payload.
            receipt = dict(spirv=digest(spirv), msl=digest(source), air=digest(air.read_bytes()), library=digest(payload))
            (directory / ("metal-" + receipt["library"] + ".json")).write_bytes(canonical_v2(receipt))
        cross_opts = ["msl", "ios", _dotted(self.msl_version), stage, source_entry, entry,
                      canonical_v2(reflection["metalBindings"]).decode()]
        if stage == "compute" and "workgroupSize" in reflection:
            cross_opts.append(canonical_v2(reflection["workgroupSize"]).decode())
        options = [
            ["spirv-cross-c-shared", cross_opts],
            ["xcrun", ["--sdk", "iphoneos", "metal", *metal]],
            ["xcrun", ["--sdk", "iphoneos", "metal", minimum]],
            # Pin the three intermediate inputs. The final payload has a separate
            # digest and is deliberately excluded from the variant input key.
            ["nova-metal", [f"{name}-sha256={receipt[name]}" for name in ("spirv", "msl", "air")]],
        ]
        return payload, entry, self._apple_tools, options
