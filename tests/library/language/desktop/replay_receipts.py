"""Replay the packaged logs, verify their provenance, and challenge the event assertions offline."""
import argparse
import copy
import json
from pathlib import Path
import unittest

from exercise import digest, read, records, validate


class TestReceipts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.receipt = read(work / "summary.json")
        cls.build = read(build / "summary.json")
        cls.captures = []
        for row in cls.receipt["attempts"]:
            if row["exit"] == 0:
                raw = (work / (row["name"] + ".log")).read_bytes()
                cls.captures.append((records(raw), row["name"] != "native", row["pid"]))

    def parse(self, events, managed, pid):
        return validate(events, self.build["buildId"], managed, pid)

    def test_digests(self):
        self.assertEqual(digest(build / "summary.json"), self.receipt["build"])
        self.assertEqual(self.receipt["buildId"], self.build["buildId"])
        rows = (work / "attempts.jsonl").read_text(encoding="utf-8").splitlines()
        self.assertEqual(self.receipt["attempts"], [json.loads(line) for line in rows])
        self.assertEqual(digest(Path(__file__).with_name("exercise.py")), self.receipt["exercise"])
        for key, filename in (("source", "sources.json"), ("sdk", "inputs.json"),
                              ("runtime", "runtime.json"), ("artifacts", "artifacts.json")):
            self.assertEqual(digest(build / filename), self.build[key])
        for name, sha in read(build / "artifacts.json").items():
            self.assertEqual(digest(build / name), sha)
        for row in self.receipt["attempts"]:
            self.assertEqual(digest(work / (row["name"] + ".log")), row["digest"])
            trace = work / (row["name"] + ".trace")
            self.assertEqual(digest(trace) if trace.exists() else None, row["trace"])

    def test_exact_lanes(self):
        self.assertEqual(len(self.captures), 6)
        self.assertEqual(sum(lane for _, lane, _ in self.captures), 5)
        for data, lane, pid in self.captures:
            self.assertEqual(self.parse(data, lane, pid), self.receipt["control"])
            with self.assertRaises(RuntimeError):
                self.parse(data, not lane, pid)
            with self.assertRaises(RuntimeError):
                self.parse(data, lane, pid + 1)

    def test_rejection_before_start(self):
        rejected = {
            "missing-fxr": 2, "missing-config": 4, "missing-assembly": 7, "missing-entry": 7,
        }
        self.assertEqual([row["name"] for row in self.receipt["attempts"]],
                         ["native", "managed"] + [item for n in rejected for item in (n, "after-" + n)])
        # The archive may have been relocated. Check all invocations against the original launch directory.
        staging = Path(self.receipt["attempts"][0]["argv"][0]).parent
        self.assertTrue(staging.is_absolute())
        self.assertEqual(staging.name, "应用 pack")
        fxr = Path(read(build / "runtime.json")["hostfxr"])
        for row in self.receipt["attempts"]:
            name = row["name"]
            stage = rejected.get(name, 0)
            self.assertEqual((row["exit"], row["stage"]), (3 if stage else 0, stage))
            self.assertIs(type(row["pid"]), int)
            self.assertGreater(row["pid"], 0)
            self.assertEqual(row["trace"] is None, name in ("native", "missing-fxr"))
            if name == "native":
                expected = [staging / "native.exe"]
            else:
                expected = [staging / "managed.exe", fxr, staging / "Desktop.runtimeconfig.json",
                            staging / "Desktop.dll", "Enter"]
                if name in rejected:
                    index = list(rejected).index(name) + 1
                    expected[index] = ("MissingEntry" if index == 4 else
                                       staging.parent / "absent" / expected[index].name)
            self.assertEqual(row["argv"], list(map(str, expected)))
        for name, stage in rejected.items():
            raw = (work / (name + ".log")).read_bytes()
            items = records(raw)
            self.assertEqual(len(items), 1)
            self.assertEqual(items[0][0], "LOAD")
            self.assertEqual((items[0][1]["status"], items[0][1]["stage"]), (10, stage))

    def test_missing_duplicate_and_changed(self):
        checks = 0
        for data, lane, pid in self.captures:
            for index, (kind, row) in enumerate(data):
                for replacement in ([], [data[index], data[index]]):
                    with self.assertRaises(RuntimeError):
                        self.parse(data[:index] + replacement + data[index + 1:], lane, pid)
                    checks += 1
                for key in row:
                    if key == "detail":
                        continue
                    corrupted = copy.deepcopy(data)
                    corrupted[index][1][key] = -1 if isinstance(row[key], int) else "wrong"
                    with self.assertRaises(RuntimeError, msg=f"missed {kind}.{key}"):
                        self.parse(corrupted, lane, pid)
                    checks += 1
            self.assertEqual(self.parse(data, lane, pid), self.receipt["control"])
        print(f"{checks} changed, removed or duplicated events rejected")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    build, work = args.build.resolve(strict=True), args.work.resolve(strict=True)
    unittest.main(argv=["replay_receipts.py", "-v"])
