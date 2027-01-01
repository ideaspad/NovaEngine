"""All populated inputs in these tests are artificial. Never submit them as evidence."""

from contextlib import redirect_stdout
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest

import register


SAMPLE = Path(__file__).with_name("registration.json")


def synthetic():
    return {
        "protocol": "PLVALUE-01@96b4899", "kind": "synthetic",
        "team": "synthetic/a", "release_goal": "测试发布目标",
        "project": "synthetic/b", "gameplay": "铺设轨道",
        "independent_external_author": True, "unseen_original": True,
        "independent_reviewer": "synthetic/c", "independence_ref": "synthetic/d",
        "targets": [{"device": "测试设备", "region": "测试区", "channel": "测试渠道",
                     "target_ref": "synthetic/e"}],
        "start": "2030-01-01", "first_delivery": "2030-01-02",
        "revisions": [{"change": "增加道岔", "due": "2030-01-03"},
                      {"change": "增加列车", "due": "2030-01-04"}],
        "review_date": "2030-01-04", "hours_per_solution": 0.5,
        "hard_requirements": "断开服务后仍能运行", "mature_solution": "测试对照",
        "agreement_ref": "synthetic/f",
        "blind": {"cases": 12, "rounds": 5, "arms": ["base", "plus"], "pairs": 60, "runs": 120},
    }


def raw(obj):
    return json.dumps(obj, ensure_ascii=False).encode("utf-8")


def cli(*args):
    output = io.StringIO()
    with redirect_stdout(output):
        code = register.main([str(arg) for arg in args])
    return code, json.loads(output.getvalue())


class Registration(unittest.TestCase):
    def test_real_gaps_and_fixed_plan(self):
        code, record = cli("check", SAMPLE)
        self.assertEqual((code, record["state"], record["kind"]), (2, "blocked", "external"))
        self.assertEqual(len(record["issues"]), 23)
        self.assertIn("targets[0].channel.required", record["issues"])
        self.assertIn("independence_ref.required", record["issues"])
        self.assertEqual(record["planned_blind"], synthetic()["blind"])
        self.assertEqual(record["input_sha256"], hashlib.sha256(SAMPLE.read_bytes()).hexdigest())

    def test_synthetic_cannot_be_promoted_by_switching_kind_or_entering_a_verdict(self):
        study = synthetic()
        self.assertEqual(register.inspect(raw(study))["state"], "synthetic_only")
        for changes in ({"kind": "external"}, {"kind": "passed"}, {"approved": True},
                        {"result": "通过"}, {"score": 120}, {"protocol": "old"}):
            with self.subTest(changes=changes):
                self.assertEqual(register.inspect(raw(study | changes))["state"], "blocked")

    def test_all_fields_are_required(self):
        for field in synthetic():
            study = synthetic()
            del study[field]
            with self.subTest(field=field):
                self.assertEqual(register.inspect(raw(study))["state"], "blocked")

    def test_independence_and_public_projects(self):
        for name in ("星 港 B02", "ＳｔａｒＦａｌｌ", "Star-port", "PLHAND-02", "Orbit", "Circuit",
                     "star_dodger", "potion_workshop", "星辉商店", "StarlightShop"):
            for project in (name, "synthetic/" + name):
                self.assertIn("project.public_handoff", register.issues_for(synthetic() | {"project": project}))
        for changes in ({"independent_reviewer": "SYNTHETIC/A"}, {"unseen_original": False},
                        {"independent_external_author": 1}, {"independence_ref": "未定"},
                        {"agreement_ref": "  "}, {"team": "tbd"}, {"release_goal": "N/A"}):
            self.assertTrue(register.issues_for(synthetic() | changes))

    def test_synthetic_prefix_is_not_a_value_or_identity(self):
        for field in ("team", "project", "independence_ref", "agreement_ref"):
            for suffix in ("", "未定", "N/A", " ＴＢＤ "):
                self.assertTrue(register.issues_for(synthetic() | {field: "synthetic/" + suffix}))
        study = synthetic() | {"team": "synthetic/Lime", "independent_reviewer": "Lime"}
        self.assertIn("independent_reviewer.same_team", register.issues_for(study))

    def test_all_targets_and_revision_order(self):
        study = synthetic()
        for field in study["targets"][0]:
            bad = study["targets"][0] | {field: "未定"}
            self.assertTrue(register.issues_for(study | {"targets": study["targets"] + [bad]}))
        revs = study["revisions"]
        for bad in ([], revs[:1], revs + revs, [revs[0]] * 2, revs[::-1], [revs[0], None],
                    [revs[0], revs[1] | {"due": "2030-02-29"}]):
            self.assertTrue(register.issues_for(study | {"revisions": bad}))
        for changes in ({"targets": []}, {"review_date": "2030-01-03"}, {"start": "20300101"},
                        {"first_delivery": "2030-01-05"}, {"review_date": []}):
            self.assertTrue(register.issues_for(study | changes))

    def test_hours_and_denominators(self):
        for value in (0, -1, False, True, [], "1", float("nan"), float("inf")):
            self.assertEqual(register.inspect(raw(synthetic() | {"hours_per_solution": value}))["state"],
                             "blocked")
        for field, value in (("cases", 12.0), ("rounds", 4), ("arms", ["base", "base"]),
                             ("runs", 119), ("pairs", 55), ("passed", 120)):
            study = synthetic()
            study["blind"][field] = value
            self.assertIn("blind.fixed_denominator_required", register.issues_for(study))

    def test_json_errors_never_echo_private_values(self):
        for data in (b"\xff", b'{"private":"secret", "private":"other"}', b'{"a":NaN}',
                     b'{"n":1e999}', b'"\\ud800"', b'{'):
            result = register.inspect(data)
            self.assertEqual(result["issues"], ["invalid_json"])
            self.assertNotIn("secret", str(result))
        self.assertEqual(register.inspect(b"[]")["state"], "blocked")

    def test_snapshot_preserves_first_error_and_links_recheck(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            source, first, second = folder / "entry", folder / "first", folder / "second"
            original = b'\xef\xbb\xbf{"unterminated":\r\n'
            source.write_bytes(original)
            code, report = cli("freeze", source, "--out", first)
            self.assertEqual((code, report["issues"]), (2, ["invalid_json"]))
            self.assertEqual((first / "input.json").read_bytes(), original)
            self.assertEqual(source.read_bytes(), original)
            saved = (first / "report.json").read_bytes()
            source.write_bytes(raw(synthetic()))
            code, record = cli("freeze", source, "--out", second, "--previous", first,
                               "--previous-sha256", hashlib.sha256(saved).hexdigest())
            self.assertEqual((code, record["state"]), (0, "synthetic_only"))
            self.assertEqual(record["previous_report_sha256"], hashlib.sha256(saved).hexdigest())
            self.assertEqual(cli("freeze", source, "--out", first)[0], 1)
            self.assertEqual((first / "report.json").read_bytes(), saved)
            self.assertEqual((first / "input.json").read_bytes(), original)

    def test_mixed_and_edited_history_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            source, first, out = folder / "entry", folder / "first", folder / "new"
            source.write_bytes(raw(synthetic()))
            self.assertEqual(cli("freeze", source, "--out", first)[0], 0)
            pin = hashlib.sha256((first / "report.json").read_bytes()).hexdigest()
            args = ("--previous", first, "--previous-sha256", pin)
            self.assertEqual(cli("freeze", SAMPLE, "--out", out, *args)[0], 1)
            self.assertEqual(cli("freeze", source, "--out", out, "--previous", first)[0], 1)
            self.assertEqual(cli("freeze", source, "--out", out, "--previous-sha256", pin)[0], 1)
            for name in ("input.json", "report.json"):
                target = first / name
                old = target.read_bytes()
                target.write_bytes(old + b" ")
                self.assertEqual(cli("freeze", source, "--out", out, *args)[0], 1)
                self.assertFalse(out.exists())
                target.write_bytes(old)

    def test_damaged_input_preserves_kind_and_cannot_hide_a_changed_parent(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            source, first, bad, next_dir = (folder / s for s in ("entry", "first", "bad", "next"))
            source.write_bytes(raw(synthetic()))
            self.assertEqual(cli("freeze", source, "--out", first)[0], 0)
            pin = hashlib.sha256((first / "report.json").read_bytes()).hexdigest()
            source.write_bytes(b"{")
            code, record = cli("freeze", source, "--out", bad, "--previous", first,
                               "--previous-sha256", pin.upper())
            self.assertEqual((code, record["kind"]), (2, "synthetic"))
            report = bad / "report.json"
            pin2 = hashlib.sha256(report.read_bytes()).hexdigest()
            args = ("--out", next_dir, "--previous", bad, "--previous-sha256", pin2)
            self.assertEqual(cli("freeze", SAMPLE, *args)[0], 1)
            report.write_bytes(report.read_bytes().replace(pin.encode(), b"f" * 64))
            source.write_bytes(raw(synthetic()))
            self.assertEqual(cli("freeze", source, *args)[0], 1)
            self.assertFalse(next_dir.exists())

    def test_output_must_be_new_and_external(self):
        self.assertEqual(cli("freeze", SAMPLE, "--out", SAMPLE.parent)[0], 1)
        self.assertEqual(cli("check", SAMPLE.with_suffix(".missing"))[0], 1)
