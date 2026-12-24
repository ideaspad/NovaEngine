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

    def test_deterministic_identity_and_records_digests(self):
        rows_a = [
            record(artifact_sha256="AB09" * 16, value=1),
            record(session="s2", value=1.25),
            record(metric="resident", unit="bytes", value=512),
        ]
        rows_b = [
            record(metric="resident", unit="bytes", value=512.0),
            record(session="s2", value=1.25, artifact_sha256="ab09" * 16),
            record(value=1.0),
        ]
        res_a = analyze({"records": rows_a})
        res_b = analyze({"records": rows_b})
        self.assertRegex(res_a["identity_sha256"], r"\A[0-9a-f]{64}\Z")
        self.assertRegex(res_a["records_sha256"], r"\A[0-9a-f]{64}\Z")
        self.assertEqual(res_a["identity_sha256"], res_b["identity_sha256"])
        self.assertEqual(res_a["records_sha256"], res_b["records_sha256"])
        # Changing a value changes records_sha256 but keeps identity_sha256.
        res_c = analyze({"records": [record(value=2), *rows_a[1:]]})
        self.assertEqual(res_a["identity_sha256"], res_c["identity_sha256"])
        self.assertNotEqual(res_a["records_sha256"], res_c["records_sha256"])
        # Changing a frozen field changes both digests.
        res_d = analyze({"records": [record(build="r2", value=1)]})
        self.assertNotEqual(res_a["identity_sha256"], res_d["identity_sha256"])
        self.assertNotEqual(res_a["records_sha256"], res_d["records_sha256"])

    def test_rejects_non_dict_negative_zero_and_unsafe_labels(self):
        for bad in (None, [], "identity", 0):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                analyze(bad)
        with self.assertRaises(ValueError):
            analyze({"records": [record(value=-0.0)]})
        for field in ("device", "tier", "build", "workload", "session", "metric", "unit"):
            for bad_label in ("val\x00x", "val\nx", "val\rx", " val", "val "):
                with self.subTest(field=field, bad_label=bad_label), self.assertRaises(ValueError):
                    analyze({"records": [record(**{field: bad_label})]})

    def test_rejects_dishonest_flags_and_provenance_drift(self):
        for flag_name in ("extrapolated", "mock", "simulated", "target_hardware_verified",
                          "physical_mobile_verified", "physical_wechat_verified"):
            with self.subTest(root_flag=flag_name), self.assertRaises(ValueError):
                analyze({"records": [record()], flag_name: True})
            with self.subTest(row_flag=flag_name), self.assertRaises(ValueError):
                analyze({"records": [record(**{flag_name: True})]})
        with self.assertRaises(ValueError):
            analyze({"records": [record(source="desktop"), record(session="s2", source="mobile")]})
        for forbidden in ("mock", "simulated", "synthetic", "extrapolated"):
            with self.subTest(forbidden=forbidden), self.assertRaises(ValueError):
                analyze({"records": [record(source=forbidden)]})
