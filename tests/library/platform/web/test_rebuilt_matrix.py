"""Regression controls for new Web rebuilds, independent of the original frozen machine."""
from pathlib import Path
import tempfile
import unittest

import check_rebuilt_matrix as replay


def finding(name, match):
    return {"location": name, "match": match, "ruleId": "DEV_SOURCE_MAP_REF"}


class RebuiltMatrixTests(unittest.TestCase):
    def test_shipping_controls_and_recovery(self):
        native = [finding("nova.wasm", "sources.json")]
        managed = [finding("_framework/" + name + suffix, marker)
                   for name, marker in (("dotnet.native.zz12.wasm", "sources.json"),
                                        ("dotnet.runtime.ab12.js", "//# sourceMappingURL="))
                   for suffix in ("", ".gz")]
        for lang, entries in (("native", native), ("managed", managed)):
            key = "web/shipping/" + lang
            old = dict(status="FAILED", findings=entries)
            for invalid in (entries[:-1], entries + entries[:1], [dict(entries[0], ruleId="OTHER"), *entries[1:]],
                            [dict(entries[0], location="elsewhere"), *entries[1:]]):
                with self.subTest(lang=lang, invalid=invalid), self.assertRaises(ValueError):
                    replay.check_findings(key, dict(old, findings=invalid), historical=True)
            with self.assertRaises(ValueError):
                replay.check_findings(key, old, historical=False)
            replay.check_findings(key, old, historical=True)
            replay.check_findings(key, dict(status="PASSED", findings=[]), historical=False)

    def test_development_controls_required_in_both_builds(self):
        markers = [{"ruleId": name} for name in sorted(replay.DEV_MARKERS)]
        for historical in (True, False):
            for i in range(len(markers)):
                with self.assertRaises(ValueError):
                    replay.check_findings("web/development/native", dict(status="FAILED",
                        findings=markers[:i] + markers[i + 1:]), historical=historical)
            replay.check_findings("web/development/native", dict(status="FAILED", findings=markers),
                                  historical=historical)

    def test_pin_checked_before_parsing(self):
        with tempfile.TemporaryDirectory() as temp:
            matrix = Path(temp) / "matrix.json"
            matrix.write_bytes(b"not JSON")
            with self.assertRaisesRegex(ValueError, "digest mismatch"):
                replay.load(matrix, "0" * 64)


if __name__ == "__main__":
    unittest.main()
