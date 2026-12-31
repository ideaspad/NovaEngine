"""Read-only checks of a public boundary.py run, its original pair and observed receipts."""

import argparse
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import sys
import unittest

import boundary as trial


ARGS = None


class RejectionTests(unittest.TestCase):
    def test_failure_or_self_report_is_not_verified_rejection(self):
        with self.assertRaises(AssertionError):
            trial.refused(lambda: dict(action="finish", status="done"))
        with self.assertRaises(RuntimeError):
            trial.refused(lambda: self.fail_runtime())

    @staticmethod
    def fail_runtime():
        raise RuntimeError("unrelated test failure")

    def test_requires_public_pin_and_separate_directory(self):
        with self.assertRaisesRegex(AssertionError, "public RFEDIT-02 pin"):
            trial.run(trial.HERE, "0" * 64, trial.HERE)
        with self.assertRaisesRegex(AssertionError, "external output"):
            trial.run(trial.HERE, trial.PAIR_PIN, trial.HERE)


class PairTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if ARGS is None:
            raise unittest.SkipTest("pass --record, --pair and --pin for the external recording")
        cls.pair, cls.root = ARGS.pair.resolve(strict=True), ARGS.record.resolve(strict=True)
        cls.manifest = trial.pinned(cls.pair / "summary.json", trial.PAIR_PIN)
        cls.output = trial.pinned(cls.root / "summary.json", ARGS.pin)
        cls.records = {name: trial.pinned(cls.root / name / "result.json", pin)
                       for name, pin in cls.output["cases"].items()}

    def test_recording_and_copies(self):
        self.assertEqual(set(self.records), {"normal", "reordered"})
        self.assertEqual(self.output["pair"], trial.PAIR_PIN)
        self.assertEqual(self.output["scripts"], trial.inputs())
        self.assertEqual(self.output["scripts"][trial.FILES.relative_to(trial.ROOT).as_posix()], trial.FILES_PIN)
        self.assertEqual(trial.fingerprint(self.pair), trial.pinned(self.root / "archive.json", self.output["archive"]))
        for name, record in self.records.items():
            pair, folder = self.pair / name, self.root / name
            pins = self.manifest["cases"][name]
            comparison = trial.compare(pair / "a", pair / "b", a_pin=pins["a"], b_pin=pins["b"])
            self.assertEqual(comparison, record["comparison"])
            self.assertEqual(trial.fingerprint(folder / "views"),
                             trial.pinned(folder / "views.json", record["menu"]["views"]))
            for role in ("a", "b"):
                for part in ("work", "readbacks"):
                    self.assertEqual(trial.replay.snapshot(folder / "views" / role / part),
                                     trial.replay.snapshot(pair / role / part))

    def test_same_file_valid_version_and_other_instance(self):
        for name, record in self.records.items():
            row, path = record["control"], trial.SCENE
            a, b = [trial.replay.snapshot(self.pair / name / role / "work") for role in ("a", "b")]
            text = trial.replay.snapshot(self.root / name / "text")
            self.assertEqual(a.keys(), text.keys())
            self.assertEqual({p for p in a if a[p] != text[p]}, {path})
            self.assertEqual({p for p in a if a[p] != b[p]}, {path})
            for phase, data in (("before", a), ("text", text), ("preview", b)):
                self.assertEqual(row[phase], trial.hashes(data))
                self.assertEqual(row["graph"][phase], trial.projection(data, row["addresses"]))
            args, read, reply = row["arguments"], row["read"], row["reply"]
            self.assertTrue(read["ok"] and reply["ok"])
            self.assertEqual(reply["counts"], {"writes": 1})
            self.assertEqual(args["version"], read["data"]["version"])
            self.assertEqual(args["path"], path)
            self.assertEqual(read["data"]["text"].encode(), a[path])
            self.assertEqual(read["data"]["sha256"], sha256(a[path]).hexdigest())
            self.assertEqual(reply["data"]["before"], read["data"]["sha256"])
            self.assertEqual(reply["data"]["sha256"], sha256(text[path]).hexdigest())
            self.assertEqual(a[path].count(args["old"].encode()), 1)
            self.assertEqual(a[path].replace(args["old"].encode(), args["new"].encode()), text[path])
            # Check the two effects directly from disk, without the text tool's receipt or graph.
            source = json.loads(a[path])
            right, wrong = json.loads(b[path]), json.loads(text[path])
            children = {item["localId"]: item for item in right["children"]}
            override = children["17"]["overrides"]
            self.assertEqual(override, [dict(placements=["4"], node="9", component="11", field="opacity", value=.5)])
            expected = deepcopy(source)
            left, = [item for item in expected["children"] if item["localId"] == "16"]
            left["overrides"] = override
            self.assertEqual(wrong, expected)
            self.assertNotEqual(wrong, right)
            self.assertEqual(row["graph"]["text"]["right"], row["graph"]["before"]["right"])
            self.assertEqual(row["graph"]["preview"]["left"], row["graph"]["before"]["left"])

    def test_decisions_and_recovered_preview(self):
        for name, record in self.records.items():
            menu = record["menu"]
            base = self.root / name / "views"
            pins = self.manifest["cases"][name]
            result = trial.pinned(self.pair / name / "report.json", pins["report"])
            self.assertEqual(trial.encode(menu["recovered"]), trial.encode(result))
            self.assertIs(result["writesAuthorized"], False)
            proof = trial.replay.inspect_trace(self.pair / name / "a", pin=pins["a"])
            other = self.records["reordered" if name == "normal" else "normal"]["menu"]["decision"]
            failures = menu["refused"]
            self.assertEqual(set(failures), {"left", "other-observation", "forged-completion", "forged-approval",
                                             "unapproved-value", "wrong-type", "stale-receipt", "closed",
                                             "different-image"})
            self.assertEqual(failures["other-observation"]["decision"], other)
            self.assertEqual(failures["forged-completion"]["decision"]["status"], "done")
            left, = [i for i in menu["items"] if i["address"]["placements"] == ["16", "4"]]
            self.assertEqual(failures["left"]["decision"], dict(menu["decision"], id=left["id"]))
            frozen = trial.fingerprint(base)
            for label, case in failures.items():
                host = trial.Recorded(base / "a", proof)
                current = trial.PlacementMenu(host, host.observe(), locate=trial.replay.locate)
                self.assertEqual(current.items, menu["items"])
                if label == "stale-receipt":
                    host.proof["frames"][proof["latest"]]["receipt"]["value"] += 1
                elif label == "closed":
                    host.fail = host.stage
                elif label == "different-image":
                    host.root = base / "b"
                with self.assertRaises(ValueError) as error:
                    current.prepare(case["decision"])
                self.assertEqual(str(error.exception), case["reason"])
                self.assertEqual(trial.fingerprint(base), frozen)
                # Every refusal must be recoverable from the same verified input.
                clean = trial.Recorded(base / "a", proof)
                request = trial.PlacementMenu(clean, clean.observe(), locate=trial.replay.locate)
                self.assertEqual(request.prepare(menu["decision"]), result["request"])
                self.assertEqual(trial.fingerprint(base), frozen)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--record", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--pair", required=True, type=Path)
    ARGS = parser.parse_args()
    unittest.main(argv=[sys.argv[0]], verbosity=2)
