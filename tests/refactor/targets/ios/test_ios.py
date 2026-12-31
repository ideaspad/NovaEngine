"""RFPORT-03-PREP. Exercise real managed processes and falsify offline evidence."""
import copy
import hashlib
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile
import unittest
from xml.etree import ElementTree

from check_receipts import load_trace, unique, verify

HERE = Path(__file__).resolve().parent
APP = HERE.parents[3] / "probes/refactor/targets/ios"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class UpdateTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if "NOVA_RFPORT03_OUT" in os.environ:
            cls.out = Path(os.environ["NOVA_RFPORT03_OUT"])
        else:
            temporary = tempfile.TemporaryDirectory(prefix="Nova RFPORT-03-PREP ")
            cls.addClassCleanup(temporary.cleanup)
            cls.out = Path(temporary.name) / "冷启动"
        cmd = [sys.executable, "-B", HERE / "run.py", "--out", cls.out]
        if "NOVA_RFPORT03_REF" in os.environ:
            cmd.extend(["--ios-ref", os.environ["NOVA_RFPORT03_REF"]])
        subprocess.run(cmd, check=True, timeout=900)
        cls.result = json.loads((cls.out / "result.json").read_bytes())
        cls.plan = json.loads((cls.out / "expected.json").read_bytes())
        cls.trace = cls.out / "data/Documents/receipts.jsonl"
        cls.rows = load_trace(cls.trace, cls.result["tracePin"])

    def test_target(self):
        project = ElementTree.parse(APP / "NovaIosUpdate.csproj")
        for key, value in dict(RuntimeIdentifier="ios-arm64", TargetFramework="net11.0-ios",
                               SupportedOSPlatformVersion="15.0", PublishAot="false",
                               PublishReadyToRunComposite="true", DynamicCodeSupport="true", TrimMode="copy").items():
            self.assertEqual(project.findtext("PropertyGroup/" + key), value)
        self.assertIsNone(project.find("PropertyGroup/UseInterpreter"))
        config = plistlib.loads((APP / "Info.plist").read_bytes())
        self.assertEqual(config["UIDeviceFamily"], [1, 2])
        self.assertFalse(config["UIApplicationSceneManifest"]["UIApplicationSupportsMultipleScenes"])
        if "NOVA_RFPORT03_REF" in os.environ:
            self.assertEqual(self.result["iosReference"], sha(Path(os.environ["NOVA_RFPORT03_REF"])))
            self.assertTrue((self.out / "build/reference/HostCheck/bin/Release/net11.0/Host.dll").is_file())

    def test_freeze_and_cold_start(self):
        events = load_trace(self.out / "events.jsonl")
        steps = [e["action"] for e in events]
        self.assertLess(steps.index("sealed"), steps.index("process"))
        self.assertLess(steps.index("process"), steps.index("candidates"))
        self.assertEqual([e["version"] for e in events if e["action"] == "process"], ["A", "Trial", "A", "B", "B"])
        self.assertEqual([e["pid"] for e in events if e["action"] == "killed"], [self.rows[6]["pid"]])
        self.assertEqual([r["allowed"][1] for r in self.rows if r["kind"] in ("started", "held")],
                         [True, False, True, False, False])
        self.assertEqual(self.result["planPin"], sha(self.out / "expected.json"))
        self.assertEqual(self.result["deviceExecution"], "not_run")
        self.assertFalse(self.result["distributionApproved"])
        for name, pin in self.result["frozen"].items():
            self.assertEqual(sha(self.out / "install" / name), pin)
        self.assertNotIn("baseline/Eligibility.dll", self.result["frozen"])
        for name, pin in self.plan["packages"].items():
            self.assertEqual(sha(self.out / "Candidates" / name), pin)
        self.assertFalse((self.out / "data/Documents/Candidates").exists())
        journal = json.loads((self.out / "data/store/selection.json").read_bytes())
        self.assertEqual(journal["Current"]["Manifest"], self.plan["manifests"]["B"])
        self.assertEqual(journal["Quarantined"], [self.plan["manifests"]["Trial"]])
        self.assertIsNone(journal["Attempt"])

    def test_reject_mutations(self):
        cases = [(0, "family", "iPhone"), (0, "pid", 0), (1, "detail", "missing_dependency"),
                 (2, "allowed", [0, 1, 1, 1]), (3, "detail", self.plan["manifests"]["B"]),
                 (4, "kind", "resumed"), (5, "boot", self.rows[6]["boot"]),
                 (6, "attempt", None), (7, "reason", None), (8, "module", self.plan["modules"]["B"]),
                 (9, "points", [9, 10, 12]), (10, "host", "0" * 64), (11, "binding", "0" * 64),
                 (12, "content", "0" * 64), (13, "boot", self.rows[12]["boot"]),
                 (13, "allowed", [False, True, True, True]), (13, "attempt", self.rows[12]["attempt"])]
        for index, field, value in cases:
            with self.subTest(event=index, field=field), self.assertRaises(ValueError):
                rows = copy.deepcopy(self.rows)
                rows[index][field] = value
                verify(self.plan, rows, "host")
        with self.assertRaises(ValueError):
            verify(self.plan, self.rows[:-1], "host")
        with self.assertRaises(ValueError):
            load_trace(self.trace, "0" * 64)
        with self.assertRaises(ValueError):
            json.loads('{"pid":1,"pid":1}', object_pairs_hook=unique)

    def test_device_records_are_offline_only(self):
        # Synthetic inputs exercise the parser only. They never enter the run directory.
        for family in ("iPhone", "iPad"):
            with self.assertRaises(ValueError):
                verify(self.plan, self.rows, family)
            plan = self.plan | dict(mode="mac", target="ios-arm64", signed=True, app="test.only")
            rows = [r | dict(family=family, rid="ios-arm64", os="15.0", app="test.only", dynamicCompiled=False)
                    for r in self.rows]
            report = verify(plan, rows, family)
            self.assertEqual(report["status"], "matched_offline_only")
            self.assertFalse(report["distributionApproved"])
            self.assertEqual(report["deviceExecution"], "not_run")
            with self.assertRaises(ValueError):
                verify(plan | {"signed": False}, rows, family)
            with self.assertRaises(ValueError):
                verify(plan, [r | {"os": "14.9"} for r in rows], family)


if __name__ == "__main__":
    unittest.main()
