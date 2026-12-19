"""Windows-only offline DXIL conversion and signed shader verification."""
from __future__ import annotations

import ctypes as ct
import os
from pathlib import Path
import re
import subprocess
import uuid

from .request import ShaderError, digest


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
    _check(len(payload) >= 32 and payload[0:4] == b"DXBC" and any(payload[4:20]), "empty DXBC signature")
    if os.name != "nt" or ct.sizeof(ct.c_void_p) != 8:
        raise ShaderError("toolchain", "DXIL validation requires a Windows x64 host")
    data = ct.create_string_buffer(payload, len(payload))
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
    _check(f'define void @{entry}()' in text, "entry point mismatch")
    sig = text.partition("; Input signature:")[2].partition("; Output signature:")[0]
    actual_inputs = []
    for index, mask, scalar in re.findall(
            r"^;\s+TEXCOORD\s+(\d+)\s+([xyzw]+)\s+\d+\s+NONE\s+(float|uint|int)\b", sig, re.M):
        actual_inputs.append([int(index), {"float": "f32", "uint": "u32", "int": "i32"}[scalar], len(mask)])
    inputs = reflection["layout"]["inputs"]
    if stage == "vertex":
        _check(sorted(actual_inputs) == inputs, "vertex TEXCOORD location or type mismatch")

    table = text.partition("; Resource Bindings:")[2].partition("\n;\n;\n")[0]
    actual = {}
    for name, kind, binding, space, count in re.findall(
            r"^;\s+(\S+)\s+.*?\s+(cb|t|s|u)(\d+)(?:,space(\d+))?\s+(\d+)\s*$", table, re.M):
        slot = (int(space or "0"), int(binding), kind)
        _check(slot not in actual and count == "1", "duplicate or array resource")
        actual[slot] = name
    resources = reflection["layout"]["resources"]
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
    for group, binding, kind, size, members in resources:
        slot = (group, binding, _dxil_kind[kind])
        _check(slot in actual, f"register or space mismatch {slot}")
        if kind != "buffer":
            continue
        name = re.escape(actual[slot])
        block = re.search(rf"; cbuffer {name}\s.*?Size:\s*(\d+)", text, re.S)
        _check(block and int(block[1]) == size, f"constant buffer size mismatch {slot}")
        fields = re.findall(r"^;\s+([^;{}]+);\s*;\s*Offset:\s*(\d+)", block[0], re.M)
        _check([int(off) for _, off in fields] == [m[4] for m in members], f"member offsets mismatch {slot}")
        for (decl, _), member in zip(fields, members):
            if member[8]:
                # SPIRV-Cross transposes matrices when targeting HLSL.
                order = "column_major" if member[9] else "row_major"
                _check(order in decl and member[8] == 16, f"matrix order/stride mismatch {slot}")


class DxilCompiler:
    def __init__(self, tools):
        self.tools = tools
        self.dxc = Path(os.environ.get("NOVA_DXC", ""))
        if os.name != "nt" or not self.dxc.is_absolute() or not self.dxc.is_file():
            raise ShaderError("toolchain", "windows/D3D12 requires NOVA_DXC pointing to the SDK x64 dxc.exe")
        self.directory = self.dxc.parent
        binaries = {"dxc": self.dxc, "dxcompiler.dll": self.directory / "dxcompiler.dll",
                    "dxil.dll": self.directory / "dxil.dll"}
        if not all(path.is_file() for path in binaries.values()):
            raise ShaderError("toolchain", "NOVA_DXC requires adjacent dxcompiler.dll and dxil.dll")
        version = self._run(["--version"], self.directory).strip()
        _check("dxil.dll" in version and "dxcompiler.dll" in version, "missing DXC version metadata")
        self.rows = [[k, version, digest(path.read_bytes())] for k, path in binaries.items()]
        self.rows.append(["nova-dxil", "1", digest(Path(__file__).read_text(encoding="utf8").encode())])

    def _run(self, args, folder):
        try:
            run = subprocess.run([self.dxc, *args], cwd=folder, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, timeout=45)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise ShaderError("toolchain", "cannot execute x64 DXC") from exc
        output = run.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
        if run.returncode:
            raise ShaderError("compile", "DXC: " + self.tools._sanitize_paths(output, folder)[:1400])
        return output

    def compile_stage(self, *, spirv, stage, source_entry, reflection, directory):
        _check(re.fullmatch(r"[a-zA-Z_]\w*", source_entry, re.ASCII), "invalid entry name")
        cross = ["--hlsl", "--shader-model", "60"]
        profile = {"vertex": "vs_6_0", "fragment": "ps_6_0", "compute": "cs_6_0"}[stage]
        args = ["-T", profile, "-E", source_entry, "-Ges", "-WX", "-O3", "-Dpoint=nova_point"]
        (directory / "module.spv").write_bytes(spirv)
        self.tools.run("spirv-cross", ["module.spv", *cross, "--output", "stage.hlsl"], directory, source_entry)
        path = directory / "stage.hlsl"
        # SPIRV-Cross names the sole exported HLSL wrapper main; keep the source entry for the package.
        text, n = re.subn(r"(?m)^(\w+\s+)main\(", rf"\g<1>{source_entry}(", path.read_text(encoding="utf-8"))
        _check(n == 1, "missing unique HLSL entry wrapper")
        path.write_text(text, encoding="utf-8", newline="\n")
        self._run([*args, "stage.hlsl", "-Fo", "stage.dxil"], directory)
        payload = (directory / "stage.dxil").read_bytes()
        verify_signature(payload, self.directory)
        _verify_dump(self._run(["-dumpbin", "stage.dxil"], directory), source_entry, stage, reflection)
        options = [["spirv-cross", cross], ["dxc", args], ["dxil.dll", ["IDxcValidator::Validate", "InPlaceEdit"]],
                   ["nova-dxil", ["spirv-sha256=" + digest(spirv), "hlsl-sha256=" + digest(path.read_bytes())]]]
        return payload, source_entry, self.rows, options
