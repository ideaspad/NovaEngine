"""TEST-009-04 checks that each BUD-04 sample belongs to one frozen run group."""

import unittest

from identity import analyze


def record(**changes):
    # Startup is measured in milliseconds. Resident memory uses bytes.
    row = dict(device="phone-A", tier="A", build="r1", workload="scene-A",
               session="s1", metric="startup", unit="ms", artifact_sha256="ab09" * 16, value=0)
    row.update(changes)
    return row


class IdentityTests(unittest.TestCase):
    def test_single_record_zero_is_measured(self):
        result = analyze({"records": [record(artifact_sha256="AB09" * 16)]})
        self.assertIs(result["passed"], True)
        self.assertEqual((result["sessions"], result["metrics"]), (1, 1))

    def test_counts_distinct_sessions_and_metrics_in_interleaved_rows(self):
        rows = [record(), record(session="s2", value=1.25),
                record(metric="resident", unit="bytes", value=512), record(session="s3", value=7)]
        result = analyze({"records": rows})
        self.assertIs(result["passed"], True)
        self.assertEqual((result["sessions"], result["metrics"]), (3, 2))

    def test_frozen_inputs_cannot_change_across_sessions(self):
        for field in ("device", "tier", "build", "workload", "artifact_sha256"):
            other = "f" * 64 if field == "artifact_sha256" else "different"
            with self.subTest(field=field), self.assertRaises(ValueError):
                analyze({"records": [record(), record(session="s2", **{field: other})]})

    def test_duplicate_measurement_and_unit_drift(self):
        for last in (record(), record(value=1), record(session="s2", unit="seconds")):
            with self.subTest(last=last), self.assertRaises(ValueError):
                analyze({"records": [record(), record(metric="fps", unit="Hz"), last]})

    def test_missing_or_malformed_records(self):
        for sample in ({}, {"records": []}, {"records": "s"}, {"records": [None]},
                       {"records": [record(), 3]}, {"records": (record(),)}):
            with self.subTest(sample=sample), self.assertRaises(ValueError):
                analyze(sample)
        for field in record():
            row = record()
            del row[field]
            with self.subTest(missing=field), self.assertRaises(ValueError):
                analyze({"records": [row]})

    def test_invalid_labels_hashes_and_values(self):
        invalid = {field: ("", " \t", None, True, 1)
                   for field in ("device", "tier", "build", "workload", "session", "metric", "unit")}
        invalid["artifact_sha256"] = (None, 1, "a" * 63, "a" * 65, "g" * 64, "a" * 64 + "\n",
                                      "+" + "1" * 63, "0x" + "a" * 62)
        invalid["value"] = (None, True, False, -1, -0.01, "5", float("inf"), float("-inf"), float("nan"))
        for field, values in invalid.items():
            for value in values:
                with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                    analyze({"records": [record(**{field: value})]})
