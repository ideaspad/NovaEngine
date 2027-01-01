"""Unit tests for the comparison logic. Run run.py separately for the actual C# clients."""
from copy import deepcopy
from pathlib import Path
import sys
import unittest


sys.path.insert(0, str(Path(__file__).resolve().parent))
from scene_client import compare


class ClientReportTests(unittest.TestCase):
    def setUp(self):
        item = dict(placement="16/19", node="9", component="11", typeGuid="f222000000000001",
                    field="1", layer="field", sourceName="width", file="Assets/launch.json",
                    path="/children/0/components/0/fields/width", rootGuid="c222000000000001",
                    assetGuid="c222000000000002", value=378, state=0, dx=0,
                    layers=[dict(layer="default", value=378), dict(layer="field", value=378)])
        self.typed = dict(revision="a" * 64, catalog="b" * 64, items=[item])
        width = dict(deepcopy(item), componentId=1, objectId=2, placement=["16", "19"], resolved=378)
        del width["state"]
        state = dict(width, field="2", resolved=0, value=0)
        self.report = dict(revision=self.typed["revision"], catalog=self.typed["catalog"], key="starport:port",
                           profile="preview", scene=item["rootGuid"], frame=1, seconds=.5, instance=1,
                           generation=1, items=[width, state])

    def check(self, report):
        compare(report, self.typed, "preview", "starport:port")

    def test_matches_without_relying_on_output_order(self):
        self.check(self.report)
        self.report["items"].reverse()
        self.check(self.report)

    def test_equal_numeric_value_cannot_hide_source_mismatch(self):
        for key, value in (("sourceName", None), ("layer", "default"),
                           ("layers", [dict(layer="default", value=378)])):
            with self.subTest(key=key), self.assertRaises(ValueError):
                report = deepcopy(self.report)
                report["items"][0][key] = value
                self.check(report)

    def test_runtime_value_and_state_identity_must_match(self):
        for index, key, value in ((0, "resolved", 379), (0, "dx", 1), (1, "componentId", 2),
                                  (1, "objectId", 4), (1, "value", 1)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                report = deepcopy(self.report)
                report["items"][index][key] = value
                self.check(report)

    def test_ambiguous_or_stale_report_rejected(self):
        for issue in ("duplicate", "catalog", "revision", "profile", "frame"):
            with self.subTest(issue=issue), self.assertRaises(ValueError):
                report = deepcopy(self.report)
                if issue == "duplicate":
                    report["items"].append(report["items"][0])
                else:
                    report[issue] = None
                self.check(report)


if __name__ == "__main__":
    unittest.main()
