"""A link map can justify internal definitions only when both packages have been replayed."""
import contextlib
from copy import deepcopy
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import check_release_bundle_manifest as bundle
import replay_web_symbols as replay
from test_release_bundle_manifest import _make_variant_manifest, _sha_hex


class WebPackageReplayTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.inputs = (root, root / "matrix.json", _sha_hex("matrix"), root / "link.json", _sha_hex("link"))
        self.path = root / "manifest.json"
        self.manifest = _make_variant_manifest()
        self.rows = self.manifest["targets"]["web"]["variants"]
        self.expected = {}
        for row in self.rows:
            name = row["language"]
            row["symbolIsolation"]["exportedSymbols"] = (
                ["NovaWebStart", "NovaWebTick", "NovaWebStop"] if name == "native" else [])
            row["sourceEvidence"] = {
                "kitSha256": _sha_hex("kit"),
                "webLinkEvidence": {"linkMap": {
                    "symbols": {k: [name, i] for i, k in enumerate(bundle.PLATFORM_SPEC["web"]["requiredSymbols"])}}},
            }
            row["leakageCheck"]["shippingIsolationReport"].update(
                path="original/app", checkedFiles=4, formatMetadata={"module": "wasm"})
            row["evidence"] = {"deviceExecution": "not_run", "signed": False,
                               "receiptSha256": row["evidence"]["receiptSha256"]}
            self.expected[name] = deepcopy(row)
        self.path.write_bytes(json.dumps(self.manifest).encode())
        self.pin = hashlib.sha256(self.path.read_bytes()).hexdigest()

    def aggregate(self):
        with patch.object(replay, "capture", return_value=self.expected) as capture:
            result = bundle.aggregate_release_bundle(self.manifest, manifest_sha256=self.pin,
                                                     web_packages=self.inputs)
            capture.assert_called_once_with(*self.inputs)
        return result

    def test_report_alone_cannot_assert_a_definition_or_execution(self):
        bare = bundle.aggregate_release_bundle(self.manifest)
        self.assertEqual(bare["verdict"], "FAILED")
        self.assertEqual([f["ruleId"] for f in bare["findings"]], ["MISSING_REQUIRED_SHIPPING_SYMBOLS"] * 2)
        before = deepcopy(self.manifest)
        result = self.aggregate()
        self.assertEqual(result["findings"], [])
        self.assertEqual(result["verdict"], "BLOCKED")
        self.assertEqual(result["platforms"]["web"]["webLinkReplay"]["execution"], "not_run")
        self.assertEqual(self.manifest, before)

    def test_relocation_only_tolerates_the_scanner_path(self):
        for row in self.rows:
            row["leakageCheck"]["shippingIsolationReport"]["path"] = "新路径/app"
        self.assertEqual(self.aggregate()["findings"], [])
        report = self.rows[0]["leakageCheck"]["shippingIsolationReport"]
        for key in ("path", "checkedFiles", "formatMetadata"):
            old = report.pop(key)
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "leakageCheck"):
                replay.match(self.rows[0], self.expected)
            report[key] = old
        self.assertEqual(self.aggregate()["findings"], [])

    def test_synchronized_changes_to_both_reports_cannot_replace_package_evidence(self):
        for path, value in (
            ("assetDelivery.slots.p.contentRevision", _sha_hex("changed")),
            ("assetDelivery.slots.q.deliverySha256", _sha_hex("changed")),
            ("assetDelivery.slots.p.packs.startup.size", 2048),
            ("entrypoints.artifactBytes", 24),
            ("sourceEvidence.kitSha256", _sha_hex("old")),
            ("sourceEvidence.webLinkEvidence.linkMap.symbols.NovaLangBind", ["stale", 1]),
            ("symbolIsolation.exportedSymbols", list(bundle.PLATFORM_SPEC["web"]["requiredSymbols"])),
            ("leakageCheck.shippingIsolationReport.checkedFiles", 3),
            ("leakageCheck.shippingIsolationReport.formatMetadata.module", "js"),
            ("evidence.deviceExecution", "passed"),
        ):
            with self.subTest(field=path):
                before = deepcopy(self.rows)
                for row in self.rows:
                    obj = row
                    *parents, key = path.split(".")
                    for item in parents:
                        obj = obj[item]
                    obj[key] = value
                result = self.aggregate()
                self.assertEqual(result["verdict"], "FAILED")
                self.assertEqual(sum(f["ruleId"] == "WEB_REPLAY_MISMATCH" for f in result["findings"]), 2)
                self.rows[:] = before
        self.assertEqual(self.aggregate()["findings"], [])

    def test_cli_requires_the_manifest_and_all_pins_before_replay(self):
        args = ["--web-packages", *map(str, self.inputs), "--quiet"]
        matrix = self.inputs[1]
        matrix.write_bytes(b"{}")
        for prefix, reason in (
            (["--repo-root", str(self.path.parent)], "--manifest and --manifest-pin"),
            (["--manifest", str(self.path)], "--manifest-pin"),
            (["--manifest", str(self.path), "--manifest-pin", _sha_hex("other")], "mismatch"),
            (["--manifest", str(self.path), "--manifest-pin", self.pin], "Web package replay failed"),
        ):
            with self.subTest(reason=reason), contextlib.redirect_stderr(io.StringIO()) as err:
                self.assertEqual(bundle.main([*prefix, *args]), 1)
                self.assertIn(reason, err.getvalue())
        self.assertEqual(hashlib.sha256(self.path.read_bytes()).hexdigest(), self.pin)
        self.assertEqual(matrix.read_bytes(), b"{}")

    def test_wrong_link_or_matrix_pin_cannot_be_satisfied_by_a_manifest(self):
        root, matrix, digest, link, link_pin = self.inputs
        (root / "packages").mkdir()
        matrix.write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "pin"):
            replay.capture(root, matrix, "bad", link, link_pin)
        with self.assertRaisesRegex(ValueError, "mismatch"):
            replay.capture(root, matrix, digest, link, link_pin)
        matrix.write_bytes(json.dumps({
            "schema": "nova.platform.matrix.v1", "builds": {
                "web/shipping/" + lang: {"receipt": _sha_hex(lang)} for lang in self.expected}
        }).encode())
        digest = hashlib.sha256(matrix.read_bytes()).hexdigest()
        link.write_bytes(b"{}\n")
        with patch.object(replay.prepare.web_link, "capture", return_value={"unexpected": True}):
            with self.assertRaisesRegex(ValueError, "report digest mismatch"):
                replay.capture(root, matrix, digest, link, link_pin)
            with self.assertRaisesRegex(ValueError, "differs from the pinned packages"):
                replay.capture(root, matrix, digest, link, hashlib.sha256(link.read_bytes()).hexdigest())
        # Supplying only the manifest digest never supplies the link proof.
        with self.assertRaisesRegex(bundle.ReleaseBundleError, "pinned release manifest"):
            bundle.aggregate_release_bundle(self.manifest, web_packages=self.inputs)


if __name__ == "__main__":
    unittest.main()
