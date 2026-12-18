"""DXIL shape and optional Windows SDK signed-binary tests."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from nova_shader.dxil import DxilCompiler, verify_signature
from nova_shader.nvsh import validate_payload_for_target
from nova_shader.request import ShaderError
from nova_shader.samples import _make_valid_dxil


class DxilTests(unittest.TestCase):
    def test_structure_and_wrong_stage(self):
        blob = _make_valid_dxil("windows:D3D12:quad2d.v:Direct")

        def validate(data, stage="vertex"):
            validate_payload_for_target(target_backend="D3D12", payload_format="Dxil", stage=stage,
                                        payload=data, entry_point="vertexMain")

        validate(blob)
        with self.assertRaises(ShaderError):
            validate(blob, "fragment")
        for pos in (0, 20, 24, 28, 32, 36, 40, 45, 48, 52, 57, 60, 64, 68):
            with self.subTest(pos=pos), self.assertRaises(ShaderError):
                bad = bytearray(blob)
                bad[pos] ^= 0x80
                validate(bytes(bad))
        with self.assertRaises(ShaderError):
            validate(blob[:4] + bytes(16) + blob[20:])

    def test_missing_dxc_does_not_fall_back(self):
        with patch.dict(os.environ, {"NOVA_DXC": ""}), self.assertRaisesRegex(ShaderError, "NOVA_DXC"):
            DxilCompiler(None)

    @unittest.skipUnless(os.name == "nt" and os.environ.get("NOVA_DXC"), "requires a locked Windows SDK")
    def test_external_signature(self):
        dxc = Path(os.environ["NOVA_DXC"])
        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            (work / "stage.hlsl").write_text("float4 main(float4 p:POSITION):SV_Position{return p;}", "ascii")
            subprocess.run([dxc, "-T", "vs_6_0", "-E", "main", "-Fo", "stage.dxil", "stage.hlsl"],
                           cwd=work, capture_output=True, check=True)
            blob = (work / "stage.dxil").read_bytes()
            verify_signature(blob, dxc.parent)
            altered = bytearray(blob)
            altered[4] ^= 1
            with self.assertRaisesRegex(ShaderError, "signature mismatch"):
                verify_signature(bytes(altered), dxc.parent)
            self.assertEqual((work / "stage.dxil").read_bytes(), blob)
