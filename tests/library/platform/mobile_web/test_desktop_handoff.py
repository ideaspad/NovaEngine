"""Cross-batch, deployment and desktop-mode controls for offline Web handoff."""
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import check_desktop_handoff as handoff


class DesktopHandoffTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.matrix = dict(builds={}, archives={})
        self.summary = dict(repeat=1, errors=[], startupOnly=False, variantHalf=False, runs=[], packages={})
        for i, key in enumerate(handoff.vm.REQUIRED_PACKAGES):
            profile, language = key.split("/")[1:]
            tag = ("dev" if profile == "development" else "ship") + "-" + language
            folder = self.root / f"{profile}-{language}"
            (folder / "app").mkdir(parents=True)
            receipt = f"receipt-{i}".encode()
            (folder / "receipt.json").write_bytes(receipt)
            files = {}
            for name in ("index.html", "test.wasm"):
                data = f"{i}{name}".encode()
                (folder / "app" / name).write_bytes(data)
                files[name] = sha256(data).hexdigest()
            pin = sha256(receipt).hexdigest()
            self.matrix["builds"][key] = dict(receipt=pin, buildId=str(i) * 64, files=files)
            self.matrix["archives"][key] = dict(sha256="a" * 64)
            self.summary["packages"][tag] = dict(
                receipt=pin, buildId=str(i) * 64, deployedBytes=21,
                files={"test.wasm": dict(sha256=files["test.wasm"], bytes=10)})
            self.summary["runs"].append(dict(name=tag + "-1", tag=tag, sha256=str(i) * 64))

    def test_all_variants_required_no_diagnostics(self):
        handoff.check_desktop_mode(self.summary)
        for delta in (dict(errors=["error"]), dict(startupOnly=True), dict(variantHalf=True),
                      dict(runs=self.summary["runs"][:-1]), dict(repeat=True), dict(packages={})):
            with self.subTest(delta=delta), self.assertRaises(ValueError):
                handoff.check_desktop_mode({**self.summary, **delta})

    def test_cross_batch_rejected(self):
        for field in ("buildId", "receipt", "deployedBytes", "files"):
            summary = deepcopy(self.summary)
            summary["packages"]["dev-native"][field] = None
            with self.subTest(field=field), self.assertRaises(ValueError):
                handoff.bind_deployments(summary, self.matrix, self.root)
        swapped = deepcopy(self.summary)
        swapped["packages"]["dev-native"] = swapped["packages"]["ship-native"]
        with self.assertRaises(ValueError):
            handoff.bind_deployments(swapped, self.matrix, self.root)
        self.assertEqual(len(handoff.bind_deployments(self.summary, self.matrix, self.root)), 4)

    def test_same_size_tampering_swapped_receipt_and_restore(self):
        for name in ("app/test.wasm", "app/index.html", "receipt.json"):
            path = self.root / "shipping-managed" / name
            original = path.read_bytes()
            path.write_bytes((self.root / "development-managed" / name).read_bytes())
            with self.subTest(name=name), self.assertRaises(ValueError):
                handoff.bind_deployments(self.summary, self.matrix, self.root)
            path.write_bytes(original)
            self.assertEqual(len(handoff.bind_deployments(self.summary, self.matrix, self.root)), 4)

    def test_node_failure_and_partial_replay_both_rejected(self):
        bindings = handoff.bind_deployments(self.summary, self.matrix, self.root)
        node = self.root / "node.exe"
        node.touch()
        for status, message in ((1, b""), (0, b"Verified 1 Chrome runs")):
            with self.subTest(exit=status), patch.object(handoff.subprocess, "run") as invoke:
                invoke.return_value.returncode = status
                invoke.return_value.stdout = message
                invoke.return_value.stderr = b""
                with self.assertRaises(ValueError):
                    handoff.replay(self.root / "summary.json", "d" * 64, self.root, bindings, node, self.root, 4)
                command = invoke.call_args.args[0]
                self.assertEqual(command.count("--case"), 4)
                self.assertEqual(command.count("--pin"), 4)


if __name__ == "__main__":
    unittest.main()
