"""Set NOVA_REF_MERGE_ROOT and NOVA_REF_MERGE_PIN to replay sealed A/B/P runs."""
from copy import deepcopy
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import verify_merge as check
finally:
    del sys.path[0]


class ApprovalTests(unittest.TestCase):
    def test_decision_must_follow_preview(self):
        trial = {"timesA": [1, 2, 3, 4, 20], "timesB": [5, 6, 7, 8]}
        ticks = dict(applyQpc=9, approvedQpc=10, recheckedQpc=11, mergedQpc=12, repeatedQpc=13, queriedQpc=14)
        check._timeline(ticks, trial, False)
        for key, value in (("applyQpc", 6), ("recheckedQpc", 9), ("queriedQpc", 21),
                           ("approvedQpc", True), ("repeatedQpc", 11)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                check._timeline({**ticks, key: value}, trial, False)

    def test_no_implicit_approval_or_wrong_actor(self):
        proposal = {"request": {"point": [680, 258]}}
        base = dict(schema=1, action="apply", scope="test-copy", versions={}, proposal=proposal,
                    writeSet={check.SCENE: "1" * 64})
        op = check._pin(base)
        review = dict(base, operation=op)
        grant = dict(operation=op, action="approve", actor=check.TASK, reviewPin=check._pin(review))
        record = dict(request=proposal["request"], review=review, report=proposal, grant=grant)
        self.assertEqual(check._authorize(record, proposal, "1" * 64), op)
        for altered in (None, {}, dict(grant, actor=""), dict(grant, reviewPin=op),
                        dict(grant, action="preview"), dict(grant, allowAll=True)):
            with self.subTest(grant=altered), self.assertRaises(ValueError):
                check._authorize(dict(record, grant=altered), proposal, "1" * 64)


class RecordingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root, pin = (os.environ.get("NOVA_REF_MERGE_" + part) for part in ("ROOT", "PIN"))
        if not root and not pin:
            raise unittest.SkipTest("no merge evidence configured")
        if not root or not pin:
            raise ValueError("both external root and independent pin required")
        cls.root, cls.pin = Path(root), pin
        cls.summary = check._read(cls.root / "summary.json", pin)

    def test_success_and_reordered_retry(self):
        result = check.verify(self.root, pin=self.pin)
        sessions, operations = set(), {result["conflict"]["operation"]}
        self.assertTrue(result["conflict"]["preserved"])
        for key, site in (("normal", 330), ("reordered", 217)):
            row = result[key]
            preview = row["comparison"]
            self.assertEqual(row["state"], "committed")
            self.assertEqual((preview["offset"], preview["size"]), (site, 104))
            self.assertEqual(preview["changedPixels"], 576)
            self.assertGreater(row["restart"]["presentedQpc"], preview["timesA"][-1])
            sessions.update(preview["sessions"] + [row["restart"]["session"]])
            operations.add(row["operation"])
            if os.name == "nt" and self.root.absolute() / key / "p/work" == Path(row["originalPath"]):
                self.assertTrue(row["diskIdentityChecked"])
        self.assertEqual((len(sessions), len(operations)), (6, 3))

    def reject(self, summary, files):
        read = Path.read_bytes
        raw = check._canonical(summary)
        overlays = {self.root / "summary.json": raw, **files}
        with patch.object(Path, "read_bytes", lambda path: overlays[path] if path in overlays else read(path)):
            with self.assertRaises(ValueError):
                check.verify(self.root, pin=check.sha(raw))

    def alter(self, trial, name, fields, value):
        path = self.root / trial / f"{name}.json"
        obj = check.replay.decode(path.read_bytes())
        parent = obj
        for key in fields[:-1]:
            parent = parent[key]
        self.assertNotEqual(parent[fields[-1]], value)
        parent[fields[-1]] = value
        raw = check._canonical(obj)
        summary = deepcopy(self.summary)
        pins = summary["cases"]
        for key in trial.split("/"):
            pins = pins[key]
        pins[name] = check.sha(raw)
        self.reject(summary, {path: raw})

    def test_wrong_approval_and_scope_even_with_resealed_manifest(self):
        for name, key, value in (
            ("request", ("base", "frame"), 2), ("request", ("point",), [681, 258]),
            ("report", ("writesAuthorized",), True), ("report", ("after", "pid"), 0),
            ("report", ("edit", "start"), 217), ("grant", ("actor",), "different"),
            ("review", ("writeSet",), {}), ("review", ("versions", "files", "types.json", "id"), "0" * 32),
            ("result", ("after", "files", "assets/card.json", "usn"), 1),
            ("repeat", ("operation",), "0" * 64), ("query", ("state",), "unknown"),
        ):
            with self.subTest(name=name, key=key):
                self.alter("normal", name, key, value)

    def test_conflict_must_not_be_committed_or_overwritten(self):
        for key, value in ((("query", "state"), "committed"), (("status",), "ready"),
                           (("preserved", "files", check.SCENE, "sha256"), "f" * 64),
                           (("edited", "files", check.SCENE, "modified"), 1)):
            with self.subTest(key=key):
                self.alter("reordered/conflict", "rejection", key, value)

    def test_restart_bound_to_third_session(self):
        summary = deepcopy(self.summary)
        case = summary["cases"]["normal"]
        path = self.root / "normal/p/summary.json"
        job = check._read(path, case["p"])
        for key, value in (("candidatePin", case["a"]), ("operation", "0" * 64),
                           ("observedQpc", 1), ("project", "another-copy"), ("hostClosed", False)):
            raw = check._canonical({**job, key: value})
            case["p"] = check.sha(raw)
            with self.subTest(key=key):
                self.reject(summary, {path: raw})

    def test_readback_disk_and_journal_must_match(self):
        op = check.replay.decode((self.root / "normal/result.json").read_bytes())["operation"]
        for name in ("a/readbacks/1.rgba", "b/readbacks/1.rgba", "p/readbacks/1.rgba",
                     "p/work/assets/scene.json", "p/project/types.json", "journal/test-copy.json",
                     f"journal/{op}/result.json", f"journal/{op}/intent.json"):
            with self.subTest(name=name):
                self.reject(self.summary, {self.root / "normal" / name: b"{}"})

    def test_staged_identity_even_if_contents_match(self):
        op = check.replay.decode((self.root / "normal/result.json").read_bytes())["operation"]
        path = self.root / "normal/journal" / op / "intent.json"
        intent = check.replay.decode(path.read_bytes())
        del intent["pin"]
        intent["staged"]["id"] = intent["before"]["files"][check.SCENE]["id"]
        intent["pin"] = check._pin(intent)
        self.reject(self.summary, {path: check._canonical(intent)})

    def test_invalid_application_timeline(self):
        for key in ("approvedQpc", "mergedQpc", "queriedQpc"):
            summary = deepcopy(self.summary)
            tick = summary["cases"]["normal"]["timeline"]
            tick[key] = tick["applyQpc"] - 1
            with self.subTest(key=key):
                self.reject(summary, {})


if __name__ == "__main__":
    unittest.main()
