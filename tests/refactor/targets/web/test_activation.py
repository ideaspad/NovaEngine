"""Negative checks against a completed RFPORT-04-GESTURE archive. No browser."""
import argparse
import copy
from pathlib import Path
import unittest

from run import FLAGS, check_activation, read_rows, verify_run


class ActivationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.result = verify_run(cls.out, cls.pin)
        cls.events = read_rows(cls.out / "events.jsonl")
        cls.journal = read_rows(cls.out / "activation.jsonl")

    def test_no_human_claim(self):
        proof = self.result["activation"]
        self.assertEqual(self.result["task"], "RFPORT-04-GESTURE")
        self.assertIs(proof["human"], False)
        self.assertEqual((proof["mode"], proof["popup"], proof["windows"], proof["clicks"]),
                         ("browser-automation", "default", 2, 1))
        self.assertEqual((self.result["instances"], self.result["frames"]), (9, 10))
        self.assertNotIn("--disable-popup-blocking", FLAGS)

    def test_wrong_pin(self):
        with self.assertRaises(AssertionError):
            verify_run(self.out, "0" * 64)

    def reject(self, edit):
        events, journal = copy.deepcopy(self.events), copy.deepcopy(self.journal)
        edit(events, journal)
        with self.assertRaises(AssertionError):
            check_activation(events, journal)

    def test_launch_arguments(self):
        for flag in ("--disable-popup-blocking", "--disable-web-security", "--disable-background-timer-throttling"):
            self.reject(lambda e, j: e[3]["flags"].append(flag))
        self.reject(lambda e, j: e[3].update(checked=False))
        self.reject(lambda e, j: e[3].update(mode="human"))

    def test_disabled_and_untrusted_input(self):
        for key in ("trusted", "active", "visible", "accepted", "matched"):
            for value in (False, 1):
                self.reject(lambda e, j: e[19]["report"]["activation"].update({key: value}))
        self.reject(lambda e, j: j[1]["data"]["point"].update(clickCount=2))
        self.reject(lambda e, j: j[1]["data"]["point"].update(button="right"))
        self.reject(lambda e, j: j.insert(1, j[1]))
        self.reject(lambda e, j: j.pop(0))

    def test_before_first_frame(self):
        self.reject(lambda e, j: j[0]["data"]["receipt"].update(version="A"))
        self.reject(lambda e, j: j[0]["data"]["receipt"].update(attempt=None))
        self.reject(lambda e, j: j[0]["data"]["receipt"]["result"].update(frame=0))
        self.reject(lambda e, j: j[0]["data"]["receipt"]["result"].update(instance="other"))
        self.reject(lambda e, j: j[1]["data"].update(inputMs=0))

    def test_foreign_window(self):
        self.reject(lambda e, j: e[19]["report"]["activation"].update(origin="https://example.invalid"))
        self.reject(lambda e, j: j[-1]["data"].update(opener="1" * 32))
        self.reject(lambda e, j: j[-1]["data"].update(child=j[1]["data"]["main"]))
        self.reject(lambda e, j: j[1]["data"].update(main="2" * 32))

    def test_timing_and_recovery(self):
        for name in ("readyMs", "clickMs", "openMs", "receivedMs", "rejectedMs"):
            self.reject(lambda e, j: e[19]["report"]["activation"].update({name: 0}))
        for name in ("createdMs", "matchedMs", "closedMs"):
            self.reject(lambda e, j: j[-1]["data"].update({name: 0}))
        self.reject(lambda e, j: e[19]["report"]["rival"].update(navigationMs=0))
        self.reject(lambda e, j: e[19]["report"].update(rejection="ok"))
        self.reject(lambda e, j: e[20]["report"]["receipt"].update(version="B3"))
        self.reject(lambda e, j: e[21]["report"]["receipt"].update(version="A"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    args, rest = parser.parse_known_args()
    ActivationTests.out, ActivationTests.pin = args.out, args.pin
    unittest.main(argv=[__file__, *rest])
