"""Windows-only offline DXIL conversion and signed shader verification."""
from __future__ import annotations

import ctypes as ct
import math
import os
from pathlib import Path
import re
import subprocess
import uuid

from .request import ShaderError, digest, validate_utf8_name

_MAX_DXIL_BYTES = 64 * 1024 * 1024
_DXIL_STAGES = {"vertex": "vs_6_0", "fragment": "ps_6_0", "compute": "cs_6_0"}


def _has_forbidden_chars(raw: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in raw)


def _check(ok, message):
    if not ok:
        raise ShaderError("shader_stage", f"DXIL: {message}")


def _method(obj, index, *params):
    # dxcapi.h, IDxcLibrary/IDxcValidator/IDxcOperationResult on Win64.
    table = ct.cast(obj, ct.POINTER(ct.POINTER(ct.c_void_p))).contents
    return ct.WINFUNCTYPE(ct.c_long, ct.c_void_p, *params)(table[index])


def _instance(dll, clsid, iid):
    out = ct.c_void_p()
    create = dll.DxcCreateInstance
    create.argtypes = [ct.c_void_p, ct.c_void_p, ct.POINTER(ct.c_void_p)]
    create.restype = ct.c_long
    hr = create(uuid.UUID(clsid).bytes_le, uuid.UUID(iid).bytes_le, ct.byref(out))
    _check(hr >= 0 and out.value, f"cannot create {iid}, HRESULT {hr:#x}")
    return out


def verify_signature(payload: bytes, directory: Path):
    """Recompute the signature on a copy with the external validator, never modify the artifact."""
    _check(isinstance(payload, (bytes, bytearray)), "DXIL payload must be bytes")
    _check(32 <= len(payload) <= _MAX_DXIL_BYTES and payload[0:4] == b"DXBC" and any(payload[4:20]),
           "empty or invalid DXBC signature")
    if os.name != "nt" or ct.sizeof(ct.c_void_p) != 8:
        raise ShaderError("toolchain", "DXIL validation requires a Windows x64 host")
    data = ct.create_string_buffer(bytes(payload), len(payload))
    data[4:20] = bytes(16)
    ptr = ct.c_void_p
    library, validator, blob, result = ptr(), ptr(), ptr(), ptr()
    try:
        compiler = ct.WinDLL(str(directory / "dxcompiler.dll"), winmode=0x1100)
        signing = ct.WinDLL(str(directory / "dxil.dll"), winmode=0x1100)
        library = _instance(compiler, "6245d6af-66e0-48fd-80b4-4d271796748c", "e5204dc7-d18c-4c3c-bdfb-851673980fe7")
        validator = _instance(signing, "8ca3e215-f728-4cf3-8cdd-88af917587a1", "a6e82bd2-1fd7-4826-9811-2857e797f49a")
        # IDxcLibrary::CreateBlobWithEncodingFromPinned, bytes live until Release.
        hr = _method(library, 6, ptr, ct.c_uint32, ct.c_uint32, ptr)(library, data, len(data), 0, ct.byref(blob))
        _check(hr >= 0 and blob.value, "could not create DXIL validation blob")
        hr = _method(validator, 3, ptr, ct.c_uint32, ptr)(validator, blob, 1, ct.byref(result))
        _check(hr >= 0 and result.value, f"external validator failed, HRESULT {hr:#x}")
        status = ct.c_long(-1)
        hr = _method(result, 3, ptr)(result, ct.byref(status))
        _check(hr >= 0 and status.value >= 0, f"invalid program, HRESULT {status.value:#x}")
        _check(payload[4:20] == data[4:20], "DXBC signature mismatch")
    except (AttributeError, OSError) as exc:
        raise ShaderError("toolchain", "DXC and external dxil.dll validator are required") from exc
    finally:
        for obj in (result, blob, validator, library):
            if obj.value:
                _method(obj, 2)(obj)


def _verify_dump(text, entry, stage, reflection):
    """Check the final compiled shader, not just the intermediate declarations."""
    _check(isinstance(text, str) and isinstance(entry, str), "invalid DXIL dump input")
    _check(isinstance(reflection, dict) and isinstance(reflection.get("layout"), dict), "missing DXIL reflection layout")
    layout = reflection["layout"]
    _check(isinstance(layout.get("inputs"), list) and isinstance(layout.get("resources"), list),
           "malformed DXIL reflection layout")
    _check(f'define void @{entry}()' in text, "entry point mismatch")
    sig = text.partition("; Input signature:")[2].partition("; Output signature:")[0]
    actual_inputs = []
    for index, mask, scalar in re.findall(
            r"^;\s+TEXCOORD\s+(\d+)\s+([xyzw]+)\s+\d+\s+NONE\s+(float|uint|int)\b", sig, re.M):
        actual_inputs.append([int(index), {"float": "f32", "uint": "u32", "int": "i32"}[scalar], len(mask)])
    inputs = layout["inputs"]
    if stage == "vertex":
        _check(sorted(actual_inputs) == inputs, "vertex TEXCOORD location or type mismatch")

    table = text.partition("; Resource Bindings:")[2].partition("\n;\n;\n")[0]
    actual = {}
    for name, kind, binding, space, count in re.findall(
            r"^;\s+(\S+)\s+.*?\s+(cb|t|s|u)(\d+)(?:,space(\d+))?\s+(\d+)\s*$", table, re.M):
        slot = (int(space or "0"), int(binding), kind)
        _check(slot not in actual and count == "1", "duplicate or array resource")
        actual[slot] = name
    resources = layout["resources"]
    _check(len(actual) == len(resources), "resource count mismatch")
    _dxil_kind = {
        "buffer": "cb",
        "texture": "t",
        "sampler": "s",
        "storage_buffer_ro": "t",
        "storage_buffer_rw": "u",
        "storage_texture_ro": "t",
        "storage_texture_rw": "u",
    }
    for row in resources:
        _check(isinstance(row, (list, tuple)) and len(row) == 5, "malformed DXIL reflection resource row")
        group, binding, kind, size, members = row
        _check(kind in _dxil_kind, f"unknown DXIL resource kind {kind!r}")
        slot = (group, binding, _dxil_kind[kind])
        _check(slot in actual, f"register or space mismatch {slot}")
        if kind != "buffer":
            continue
        _check(isinstance(members, list), f"malformed DXIL cbuffer members {slot}")
        name = re.escape(actual[slot])
        block = re.search(rf"; cbuffer {name}\s.*?Size:\s*(\d+)", text, re.S)
        _check(block and int(block[1]) == size, f"constant buffer size mismatch {slot}")
        fields = re.findall(r"^;\s+([^;{}]+);\s*;\s*Offset:\s*(\d+)", block[0], re.M)
        _check(all(isinstance(m, (list, tuple)) and len(m) >= 10 for m in members), f"malformed cbuffer member {slot}")
        _check([int(off) for _, off in fields] == [m[4] for m in members], f"member offsets mismatch {slot}")
        for (decl, _), member in zip(fields, members):
            if member[8]:
                # SPIRV-Cross transposes matrices when targeting HLSL.
                order = "column_major" if member[9] else "row_major"
                _check(order in decl and member[8] == 16, f"matrix order/stride mismatch {slot}")


class DxilCompiler:
    def __init__(self, tools):
        self.tools = tools
        raw_dxc = os.environ.get("NOVA_DXC", "")
        if not isinstance(raw_dxc, str) or not raw_dxc.strip() or _has_forbidden_chars(raw_dxc):
            raise ShaderError("toolchain", "windows/D3D12 requires NOVA_DXC pointing to the SDK x64 dxc.exe")
        try:
            self.dxc = Path(raw_dxc)
            is_valid_dxc = os.name == "nt" and self.dxc.is_absolute() and self.dxc.is_file()
        except (OSError, ValueError) as exc:
            raise ShaderError("toolchain", "windows/D3D12 requires NOVA_DXC pointing to the SDK x64 dxc.exe") from exc
        if not is_valid_dxc:
            raise ShaderError("toolchain", "windows/D3D12 requires NOVA_DXC pointing to the SDK x64 dxc.exe")
        self.dxc = self.dxc.resolve()
        self.directory = self.dxc.parent
        binaries = {"dxc": self.dxc, "dxcompiler.dll": self.directory / "dxcompiler.dll",
                    "dxil.dll": self.directory / "dxil.dll"}
        if not all(path.is_file() for path in binaries.values()):
            raise ShaderError("toolchain", "NOVA_DXC requires adjacent dxcompiler.dll and dxil.dll")
        raw_version = self._run(["--version"], self.directory)
        version = " ".join(ln.strip() for ln in raw_version.splitlines() if ln.strip()).strip()
        version = self._sanitize(version, self.directory)
        if not version or "dxil.dll" not in version or "dxcompiler.dll" not in version or len(version) > 256:
            raise ShaderError("toolchain", "DXIL: missing or malformed DXC version metadata")
        validate_utf8_name(version, "dxc.version", error_code="toolchain")
        try:
            self.rows = [[k, version, digest(path.read_bytes())] for k, path in binaries.items()]
        except OSError as exc:
            raise ShaderError("toolchain", f"cannot read DXC binaries: {exc.strerror or type(exc).__name__}") from exc
        self.rows.append(["nova-dxil", "1", digest(Path(__file__).read_text(encoding="utf8").encode())])

    def _sanitize(self, text: str, folder) -> str:
        msg = text.replace("\\", "/")
        if self.tools is not None and hasattr(self.tools, "_sanitize_paths"):
            msg = self.tools._sanitize_paths(msg, folder)
        flags = re.IGNORECASE if os.name == "nt" else 0
        cands = [getattr(self, "dxc", None), getattr(self, "directory", None)]
        if folder is not None:
            fp = Path(folder)
            cands.append(fp)
            try:
                cands.append(fp.resolve())
            except (OSError, ValueError):
                pass
        for p in sorted({c.as_posix().lower(): c for c in cands if c is not None}.values(),
                        key=lambda item: len(item.as_posix()), reverse=True):
            posix = p.as_posix()
            msg = re.sub(re.escape(posix + "/"), "", msg, flags=flags)
            msg = re.sub(re.escape(posix), p.name, msg, flags=flags)
        return msg

    def _run(self, args, folder, *, timeout: float = 45):
        if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
            raise ShaderError("toolchain", f"invalid DXC timeout {timeout!r}")
        argv = [str(self.dxc)]
        for raw_arg in args:
            if not isinstance(raw_arg, (str, os.PathLike)):
                raise ShaderError("toolchain", "DXC: invalid non-string argument")
            arg = os.fspath(raw_arg)
            if not isinstance(arg, str) or any(ch in arg for ch in ("\x00", "\r", "\n")):
                raise ShaderError("toolchain", "DXC: argument contains forbidden control characters")
            argv.append(arg)
        try:
            run = subprocess.run(argv, cwd=folder, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, shell=False, timeout=timeout)
        except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
            raise ShaderError("toolchain", f"cannot execute x64 DXC ({type(exc).__name__})") from exc
        stdout_text = run.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
        stderr_text = run.stderr.decode("utf-8", "replace").replace("\r\n", "\n")
        if run.returncode:
            combined = "\n".join(part for part in (stderr_text.strip(), stdout_text.strip()) if part)
            detail = self._sanitize(combined, folder) if combined else f"(exit code {run.returncode})"
            raise ShaderError("compile", "DXC: " + detail[:1400])
        return stdout_text if stdout_text.strip() else stderr_text

    def compile_stage(self, *, spirv, stage, source_entry, reflection, directory):
        _check(isinstance(source_entry, str) and re.fullmatch(r"[a-zA-Z_]\w*", source_entry, re.ASCII),
               "invalid entry name")
        _check(isinstance(stage, str) and stage in _DXIL_STAGES, f"unsupported stage {stage!r}")
        _check(isinstance(spirv, (bytes, bytearray)) and spirv[:8] == bytes.fromhex("0302230700030100"),
               "DXIL translation requires validated SPIR-V 1.3")
        if self.tools is None:
            raise ShaderError("toolchain", "DXIL compilation requires shader toolchain")
        cross = ["--hlsl", "--shader-model", "60"]
        profile = _DXIL_STAGES[stage]
        args = ["-T", profile, "-E", source_entry, "-Ges", "-WX", "-O3", "-Dpoint=nova_point"]
        (directory / "module.spv").write_bytes(spirv)
        self.tools.run("spirv-cross", ["module.spv", *cross, "--output", "stage.hlsl"], directory, source_entry)
        path = directory / "stage.hlsl"
        _check(path.is_file(), "spirv-cross did not produce stage.hlsl")
        # SPIRV-Cross names the sole exported HLSL wrapper main; keep the source entry for the package.
        text, n = re.subn(r"(?m)^(\w+\s+)main\(", rf"\g<1>{source_entry}(", path.read_text(encoding="utf-8"))
        _check(n == 1, "missing unique HLSL entry wrapper")
        path.write_text(text, encoding="utf-8", newline="\n")
        self._run([*args, "stage.hlsl", "-Fo", "stage.dxil"], directory)
        dxil_path = directory / "stage.dxil"
        _check(dxil_path.is_file() and 32 <= dxil_path.stat().st_size <= _MAX_DXIL_BYTES,
               "dxc did not produce a valid stage.dxil")
        payload = dxil_path.read_bytes()
        verify_signature(payload, self.directory)
        _verify_dump(self._run(["-dumpbin", "stage.dxil"], directory), source_entry, stage, reflection)
        options = [["spirv-cross", cross], ["dxc", args], ["dxil.dll", ["IDxcValidator::Validate", "InPlaceEdit"]],
                   ["nova-dxil", ["spirv-sha256=" + digest(spirv), "hlsl-sha256=" + digest(path.read_bytes())]]]
        return payload, source_entry, self.rows, options
