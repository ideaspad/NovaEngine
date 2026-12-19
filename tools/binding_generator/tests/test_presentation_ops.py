import copy
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = Path(__file__).resolve().parents[3]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import presentation_ops  # noqa: E402
import verify_generated  # noqa: E402

TMP_ROOT = os.environ.get("NOVA_BINDING_TMP") or None


def temporary_directory():
    if TMP_ROOT:
        Path(TMP_ROOT).mkdir(parents=True, exist_ok=True)
    return tempfile.TemporaryDirectory(dir=TMP_ROOT)


class PresentationOpsTests(unittest.TestCase):
    def test_protocol_document_and_digest_are_deterministic(self):
        doc1 = presentation_ops.canonical_protocol_document()
        doc2 = presentation_ops.canonical_protocol_document()
        self.assertEqual(doc1, doc2)
        d1 = presentation_ops.presentation_protocol_digest(doc1)
        d2 = presentation_ops.presentation_protocol_digest(doc2)
        self.assertEqual(len(d1), 64)
        self.assertEqual(d1, d2)

        # Verify exact V17 & TD-017 capacities frozen in the protocol.
        caps = doc1["capacities"]
        self.assertEqual(caps["uiInboundActionsPerStep"], 32)
        self.assertEqual(caps["sceneOpsPerStep"], 1024)
        self.assertEqual(caps["uiOpsPerStep"], 256)
        self.assertEqual(caps["vfxOpsPerStep"], 64)
        self.assertEqual(caps["totalOpsPerStep"], 2048)
        self.assertEqual(caps["persistentFields"], 16)

        # All 64 unified opcodes 1..64 exist with all 5 presentation families covered.
        opcodes = [op["opcode"] for op in doc1["operations"]]
        self.assertEqual(opcodes, list(range(1, 65)))
        families = {op["family"] for op in doc1["operations"]}
        self.assertEqual(
            families,
            {"CoreWorld", "CreateAssemble", "CharacterSkill", "PropertyDraw", "CameraRtUi", "StopRecycle"},
        )

    def test_digest_changes_on_any_contract_mutation(self):
        base = presentation_ops.canonical_protocol_document()
        base_digest = presentation_ops.presentation_protocol_digest(base)

        mutated_cap = copy.deepcopy(base)
        mutated_cap["capacities"]["vfxOpsPerStep"] = 65
        self.assertNotEqual(presentation_ops.presentation_protocol_digest(mutated_cap), base_digest)

        mutated_op = copy.deepcopy(base)
        mutated_op["operations"][15]["opcode"] = 99
        self.assertNotEqual(presentation_ops.presentation_protocol_digest(mutated_op), base_digest)

        mutated_field = copy.deepcopy(base)
        mutated_field["operations"][25]["fields"][0]["unit"] = "px"
        self.assertNotEqual(presentation_ops.presentation_protocol_digest(mutated_field), base_digest)

        mutated_err = copy.deepcopy(base)
        mutated_err["errorMapping"][1]["code"] = 99
        self.assertNotEqual(presentation_ops.presentation_protocol_digest(mutated_err), base_digest)

    def test_generated_header_zero_stl_and_cli_determinism(self):
        hdr = presentation_ops.render_presentation_ops_cpp()
        self.assertEqual(verify_generated.scan_generated_source("presentation_ops_generated.hpp", hdr), [])

        with temporary_directory() as temporary:
            root = Path(temporary)
            out1 = root / "run1"
            out2 = root / "run2"
            for out_dir in (out1, out2):
                res = subprocess.run(
                    [sys.executable, "-B", str(TOOLS_DIR / "presentation_ops.py"), "--out-dir", str(out_dir)],
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                )
                self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                (out1 / "presentation_ops_generated.hpp").read_bytes(),
                (out2 / "presentation_ops_generated.hpp").read_bytes(),
            )
            self.assertEqual(
                (out1 / "presentation_protocol_manifest.json").read_bytes(),
                (out2 / "presentation_protocol_manifest.json").read_bytes(),
            )
            manifest = json.loads((out1 / "presentation_protocol_manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["protocolDigestSha256"], presentation_ops.presentation_protocol_digest())
            self.assertEqual(
                manifest["generatedHeaderSha256"],
                hashlib.sha256((out1 / "presentation_ops_generated.hpp").read_bytes()).hexdigest(),
            )

    def test_repo_bridge_parity_and_digest_sync(self):
        errors = presentation_ops.verify_repo_parity(REPO_ROOT)
        self.assertEqual(errors, [], "\n".join(errors))


if __name__ == "__main__":
    unittest.main()
