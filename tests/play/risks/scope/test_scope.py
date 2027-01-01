"""PLRISK-05 offline checks. The CLI must never write the candidate or accept a release."""
from copy import deepcopy
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("play_scope", HERE / "check.py")
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)

ITEM = {"game": "Starport", "target": "win", "channel": "direct", "field": "technical",
        "value": "示例复验材料", "source": "测试索引", "recordedOn": "2027-01-01"}


class ScopeTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "候选 A.json"
        self.original = check.load(check.REGISTER)

    def cli(self, *args, code=0):
        flags = ["-O"] if sys.flags.optimize else []
        proc = subprocess.run([sys.executable, *flags, "-I", "-B", "-S", "-X", "utf8", HERE / "check.py",
                               "--json", *args], cwd=self.path.parent, capture_output=True, timeout=20)
        self.assertEqual(proc.returncode, code, proc.stderr)
        result = json.loads(proc.stdout)
        self.assertIs(result["valid"], code == 0)
        self.assertIs(result["release"], False)
        return result

    def write(self, data):
        wire = json.dumps(data, ensure_ascii=False).encode("utf-8")
        self.path.write_bytes(wire)
        return wire

    def test_coverage_and_no_release(self):
        result = self.cli()
        self.assertEqual(result["historicalReview"], "2026-12-30")
        self.assertEqual(result["rowCount"], 20)
        self.assertEqual(len(result["rows"]), 20)
        pairs = {(row["game"], row["target"], row["channel"]) for row in result["rows"]}
        self.assertEqual(len(pairs), 20)
        for row in result["rows"]:
            self.assertIn(row["game"], ("Starfall", "Starport"))
            self.assertIs(row["release"], False)
            self.assertEqual(row["distribution"], "closed")
            for key in check.OPEN:
                self.assertIsNone(row[key])
            for ref in row["sources"]:
                self.assertRegex(ref, r"\.md#L[1-9][0-9]*$")
            if row["target"] in ("ipad", "iphone", "safari"):
                self.assertTrue(row["deviceGap"])
                self.assertEqual(row["scope"], "preparation_only")
            if row["target"] in ("gles", "vulkan"):
                self.assertTrue(row["failure"])

    def test_supplement_is_pending_only(self):
        # Even a claim of approval is just an unverified submission.
        items = [ITEM, ITEM | {"field": "authorization", "value": "测试声称已获批"}]
        wire = self.write(self.original | {"pending": items})
        result = self.cli("--register", self.path)
        self.assertEqual(result["pendingCount"], 2)
        for row in result["rows"]:
            self.assertIsNone(row["authorization"])
            self.assertIs(row["release"], False)
            expected = items if all(row[k] == ITEM[k] for k in ("game", "target", "channel")) else []
            self.assertEqual(row["pending"], expected)
        self.assertEqual(self.path.read_bytes(), wire)
        self.assertEqual(list(self.path.parent.iterdir()), [self.path])

    def test_bad_submission(self):
        for patch in ({"game": "other"}, {"channel": "play"}, {"target": "safari"},
                      {"source": " "}, {"value": False}, {"recordedOn": "2027-02-29"},
                      {"field": "reviewDate", "value": "20270101"}, {"field": "release"},
                      {"release": True}):
            with self.subTest(patch=patch):
                self.write(self.original | {"pending": [ITEM | patch]})
                with self.assertRaises(ValueError):
                    check.report(self.path)
        self.write(self.original | {"pending": [ITEM, ITEM]})
        with self.assertRaises(ValueError):
            check.report(self.path)

    def test_reject_and_restore(self):
        for change in (
            lambda r: r["targets"].pop("ipad"),
            lambda r: r["targets"]["win"]["channels"].remove("direct"),
            lambda r: r["unresolved"].update(authorization="approved"),
            lambda r: r["targets"]["chrome"].update(scope="local_games"),
            lambda r: r["targets"]["vulkan"].update(failure=None),
            lambda r: r["sources"].update(web=["missing.md", "x"]),
            lambda r: r.update(historicalReview="2027-01-01"),
            lambda r: r.update(release=True),
        ):
            changed = deepcopy(self.original)
            change(changed)
            self.write(changed)
            with self.assertRaises(ValueError):
                check.report(self.path)
        self.path.write_bytes(b'{"pending":[], "pending":[]}')
        self.cli("--register", self.path, code=1)
        self.write(self.original)
        self.assertEqual(self.cli("--register", self.path), self.cli())

    def test_baseline_semantics(self):
        # Exercise the semantic checks even if the repository itself has been edited.
        with patch.object(check, "REGISTER", self.path):
            for change in (
                lambda r: r["games"].pop("Starfall"),
                lambda r: r["targets"]["safari"].update(deviceGap=None),
                lambda r: r["targets"]["chrome"].update(sources=["safari"]),
                lambda r: r["targets"]["gles"].update(failure=None),
                lambda r: r["targets"]["ipad"].update(scope="probe_only"),
                lambda r: r["targets"]["win"].update(channels=["direct", "store", "store"]),
                lambda r: r["channels"]["play"].update(next=" "),
                lambda r: r["unresolved"].update(userAcquisition="手递"),
                lambda r: r["sources"].pop("history"),
                lambda r: r["targets"]["gles"]["sources"].remove("field"),
                lambda r: r["targets"]["chrome"]["sources"].remove("browser"),
                lambda r: r["sources"].update(Starfall=r["sources"]["Starport"]),
                lambda r: r["sources"].update(windows=r["sources"]["android"]),
                lambda r: r["channels"].update(store=r["channels"]["direct"]),
                lambda r: r["targets"]["chrome"]["sources"].append("safari"),
            ):
                changed = deepcopy(self.original)
                change(changed)
                self.write(changed)
                with self.assertRaises(ValueError):
                    check.report(self.path)
            self.write(self.original)
            self.assertEqual(check.report(self.path)["rowCount"], 20)

    def test_missing_and_stale_sources(self):
        self.cli("--register", self.path, code=1)
        with self.assertRaises(ValueError):
            check.sources({"stale": ["docs/TASKS.md", "this phrase is absent from the source"]})


if __name__ == "__main__":
    unittest.main()
