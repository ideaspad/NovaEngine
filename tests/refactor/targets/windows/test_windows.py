"""RFPORT-01. Exercise the oracle independently of a Windows game or a GPU."""
import importlib.util
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location("rfport_windows", Path(__file__).with_name("run.py"))
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        self.receipt = dict(buildId="app", languageBuildId="sdk", runtime=dict(version="10.0.16"),
                            content=dict(p=dict(buildId="pack", contentRevision="rev")))
        self.host = dict(
            START=[dict(pid="17", mode="managed", backend="d3d12", vm="1", build="app",
                        languageBuild="sdk", id="4", runtimeGeneration="1")],
            UNAVAILABLE=[dict(frame=str(i), submitted="1", status="3") for i in (1, 2)],
            RECEIPT=[dict(serial=str(i), frame="2", result="game", id="4", runtimeGeneration="1")
                     for i in (1, 2)])
        self.decisions = [dict(pid=17, version="B", module="moduleB", entry="Business.Reward",
                               ruleId="rule", runtime="10.0.16", attempt="key", generation=2, reason=None,
                               frame=i, timeNs=100 * i, points=[9, 10, 11, 12], allowed=[False] * 3 + [True],
                               confirmed=i == 2, control="wrong", helperId="right") for i in (1, 2)]

    def check(self):
        probe.check_frames(self.host, self.decisions, 17, self.receipt, "B", "moduleB", None,
                           control=True, pending=True, interrupted=False)

    def test_independent_rules_and_loader(self):
        self.check()
        for change in (dict(pid=34), dict(version="A"), dict(module="moduleA"), dict(ruleId="changed"),
                       dict(allowed=[False, True, True, True]), dict(allowed=[0, 0, 0, 1]),
                       dict(helperId=None), dict(helperId="wrong"), dict(control=None),
                       dict(attempt="stale"), dict(confirmed=False)):
            with self.subTest(change=change), self.assertRaises(AssertionError):
                self.decisions[1].update(change)
                self.check()
            self.setUp()

    def test_failed_or_unrelated_frame(self):
        self.decisions[0]["confirmed"] = True
        with self.assertRaises(AssertionError):
            self.check()
        self.decisions[0]["confirmed"] = False
        self.host["UNAVAILABLE"][0]["submitted"] = "0"
        with self.assertRaises(AssertionError):
            self.check()
        self.host["UNAVAILABLE"][0]["submitted"] = "1"
        self.host["RECEIPT"][1]["runtimeGeneration"] = "2"
        with self.assertRaises(AssertionError):
            self.check()

    def test_presentation_when_available(self):
        del self.host["UNAVAILABLE"]
        self.host["PRESENT"] = [dict(frame=str(i), nowNs=str(100 * i), id="4", runtimeGeneration="1",
                                    records="5", revision="rev", build="pack", present=str(i), submission=str(i),
                                    edges=str((i - 1) * 2), r="255", g="0", b="0", a="255") for i in (1, 2)]
        self.check()
        self.host["PRESENT"][0].update(r="0", g="255")
        with self.assertRaises(AssertionError):
            self.check()

    def test_private_desktop_still_requires_clean_shutdown(self):
        self.host["STOP"] = [dict(ok="1", vm="1", released="1", closed="1", open="0", run="0", stop="0",
                                  dropped="0", samples="0", sourceReferences="0", inputs="2", receipts="2", frames="2")]
        self.host["INPUT"] = [dict(action=k, code="2", status="0", serial=str(i))
                              for i, k in enumerate(("press", "release"), 1)]
        probe.check_private_exit(self.host, 0)
        with self.assertRaises(AssertionError):
            probe.check_private_exit(self.host, 5)
        self.host["STOP"][0]["frames"] = "3"
        with self.assertRaises(AssertionError):
            probe.check_private_exit(self.host, 0)


if __name__ == "__main__":
    unittest.main()
