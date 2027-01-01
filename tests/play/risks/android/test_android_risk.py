"""Offline negative controls. No SDK, signing tools, Chrome or phone required."""
import copy
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import audit
from capture import validate_late
from device import GENERATIONS, SEQUENCE


def sample():
    fixed = {name: name for name in audit.FIXED}
    offers = {v + "/" + f: v + "-" + f for v in ("B", "B2", "Missing") for f in ("Rule.dll", "manifest.json")}
    build = dict(fixed=fixed, package="probe", offers=offers, apk="test")
    events = []
    pid = 1
    for (version, step, reason, staged, error), generation in zip(SEQUENCE, GENERATIONS, strict=True):
        if step not in ("pause", "resume"):
            pid += 1
        events.append(dict(version=version, step=step, generation=generation, pid=pid, nonce=str(pid),
                           points=[9, 10, 11, 12], entry="Business.Reward",
                           module=fixed["baseline/Rule.dll"] if version == "A" else offers[version + "/Rule.dll"],
                           allowed=[] if step == "entry_failed" else [False, version == "A", version == "A", True],
                           staged=offers[staged + "/manifest.json"] if staged else None, error=error, reason=reason))
    return build, events


def transport(build):
    records = []

    def record(argv, stdout="", **kw):
        records.append(dict(argv=["tool"] * 5 + argv, stdout=stdout, **kw))

    private = ["shell", "-T", "run-as", build["package"]]
    record(["install", "-R", "-t", "--user", "0", "client.apk"])
    for _ in range(9):
        record(["shell", "-T", "sha256sum", "/base.apk"], "test  /base.apk")
        record(private + ["sha256sum"] + ["files/fixed/" + name for name in audit.FIXED],
               "\n".join(f"{name}  files/fixed/{name}" for name in audit.FIXED))
    for _ in range(20):
        record(["transfer"], payload="value")
    for generation in (5, 6, 5, 6, 9, 9):
        state = dict(Generation=generation)
        slot = "Pending" if generation == 5 else "Current"
        state[slot] = {"Manifest": build["offers"]["B2/manifest.json" if generation == 9 else "B/manifest.json"]}
        record(private + ["cat", "files/slots/state"], json.dumps(state))
    record(["uninstall", "--user", "0", build["package"]])
    return records


class AndroidRisk(unittest.TestCase):
    def test_authoring_order(self):
        e = [{"timeNs": i} for i in (1, 2, 3, 4, 7, 9)]
        audit.order(e, {"startUtcNs": 5}, {"timeNs": 6}, {"timeNs": 8}, 10)
        for index, instant in ((3, 6), (4, 4), (4, 6), (5, 7), (5, 8), (5, 10)):
            with self.subTest(index=index, instant=instant), self.assertRaises(AssertionError):
                changed = copy.deepcopy(e)
                changed[index]["timeNs"] = instant
                audit.order(changed, {"startUtcNs": 5}, {"timeNs": 6}, {"timeNs": 8}, 10)

    def test_different_phone_or_rule(self):
        build, events = sample()
        self.assertEqual(audit.outcome(events, build)["starts"], 9)
        for index, field, value in ((1, "pid", 87), (2, "nonce", "other"), (13, "error", None),
                                    (9, "staged", None), (6, "allowed", [True]), (17, "pid", 2),
                                    (10, "module", "A"), (18, "generation", 8),
                                    (18, "allowed", [0, 0, 0, 1]), (10, "allowed", [False, True, True, True])):
            with self.subTest(index=index, field=field), self.assertRaises(AssertionError):
                changed = copy.deepcopy(events)
                changed[index][field] = value
                audit.outcome(changed, build)

    def test_wrong_or_missing_evidence(self):
        build, _ = sample()
        records = transport(build)
        self.assertEqual(audit.custody(records, build)["journalReads"], [5, 6, 5, 6, 9, 9])
        for index in (0, 1, 2, 19, 39, 40, 41, 42, 43, 44, -1):
            with self.subTest(index=index), self.assertRaises(AssertionError):
                changed = copy.deepcopy(records)
                del changed[index]
                audit.custody(changed, build)

    def test_wrong_installer_payload_or_journal(self):
        build, _ = sample()
        records = transport(build)
        for index in (0, 1, 2, 41, -1):
            with self.subTest(index=index), self.assertRaises(AssertionError):
                changed = copy.deepcopy(records)
                if index in (0, -1):
                    changed[index]["argv"].append("unexpected")
                elif index == 41:
                    changed[index]["stdout"] = '{"Generation":5,"Pending":{"Manifest":"wrong"}}'
                else:
                    changed[index]["stdout"] = "wrong"
                audit.custody(changed, build)

    def test_wrong_late_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            late = root / "late"
            late.mkdir()
            for name in ("Score.cs", "B.cs"):
                (late / name).write_bytes(b"// placeholder only")
            request = dict(installed="A", sources=audit.snapshot(late))
            validate_late(root, request, "A")
            with self.assertRaises(AssertionError):
                validate_late(root, request, "different")
            (late / "B.cs").write_bytes(b"// changed")
            with self.assertRaises(AssertionError):
                validate_late(root, request, "A")
            (late / "B.cs").write_bytes(b"// placeholder only")
            (late / "extra").touch()
            with self.assertRaises(AssertionError):
                validate_late(root, request, "A")


if __name__ == "__main__":
    unittest.main()
