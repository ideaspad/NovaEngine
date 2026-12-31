"""RFEDIT-03-INTENT. Offline only. Set NOVA_REF_PAIR_ROOT and NOVA_REF_PAIR_PIN
to the public RFEDIT-02 pair and its independently supplied summary digest.
"""

from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parents[2] / "tools/qa_cli")]
try:
    import test_proposal as fixture
    import placement_intent as intent
finally:
    del sys.path[:2]


def proposal(token, value=.5):
    return dict(action="propose", id=token, value=value)


class DecisionTests(unittest.TestCase):
    def test_exact_shape_without_control_or_completion(self):
        for bad in (None, [], "propose", {}, {"action": "decline"}, {"action": "blocked"},
                    {"action": "done"}, {"action": "apply"}, {"id": "token", "value": .5},
                    proposal("token") | {"action": "done"}, proposal("token") | {"approved": True},
                    proposal("token") | {"complete": True}, proposal("token") | {"point": [0, 0]},
                    proposal("token") | {"file": "example"}, proposal("token") | {"address": {}},
                    proposal(""), proposal(1), proposal([])):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                intent._proposal(bad)

    def test_numeric_value(self):
        for bad in (False, None, "0.5", [], {}, float("nan"), float("inf")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                intent._proposal(proposal("token", bad))
        self.assertEqual(intent._proposal(proposal("token", 0)), ("token", 0))


class PairTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root, pin = (os.environ.get("NOVA_REF_PAIR_" + name) for name in ("ROOT", "PIN"))
        if not root and not pin:
            raise unittest.SkipTest("requires public RFEDIT-02 pair")
        if not root or not pin:
            raise ValueError("need pair root and independent pin")
        cls.root = Path(root)
        data = (cls.root / "summary.json").read_bytes()
        if sha256(data).hexdigest() != pin:
            raise ValueError("changed pair")
        cls.cases = json.loads(data)["cases"]
        cls.proofs = {k: fixture.frame.inspect_trace(cls.root / k / "a", pin=cls.cases[k]["a"])
                      for k in ("normal", "reordered")}

    def display(self, name="normal"):
        return fixture.Recorded(self.root / name / "a", self.proofs[name])

    def menu(self, host, locate=fixture.frame.locate):
        return intent.PlacementMenu(host, host.observe(), locate=locate)

    def test_two_orders_reproduce_original_requests(self):
        ids = set()
        for name in ("normal", "reordered"):
            host = self.display(name)
            menu = self.menu(host)
            self.assertEqual(len(menu.items), 2)
            tokens = [i["id"] for i in menu.items]
            self.assertEqual(tokens, sorted(set(tokens)))
            self.assertTrue(ids.isdisjoint(tokens))
            ids.update(tokens)
            for item in menu.items:
                self.assertEqual(item.keys(), {"id", "address", "point", "current"})
                self.assertEqual(item["address"].keys(), set(intent.impact.ADDRESS))
                self.assertEqual(item["current"], 1)
            by_point = {tuple(i["point"]): i for i in menu.items}
            self.assertEqual(set(by_point), {(200, 258), (680, 258)})
            self.assertEqual(by_point[200, 258]["address"]["placements"], ["16", "4"])
            chosen = by_point[680, 258]
            self.assertEqual(chosen["address"], fixture.ADDRESS)
            request = menu.prepare(proposal(chosen["id"]))
            data = (self.root / name / "request.json").read_bytes()
            self.assertEqual(sha256(data).hexdigest(), self.cases[name]["request"])
            self.assertTrue(intent.impact.same(request, json.loads(data)))

    def test_independent_list_and_same_file_wrong_instance(self):
        host = self.display()
        menu = self.menu(host)
        original = menu.items
        exposed = menu.items
        other, = (i for i in exposed if i["address"] != fixture.ADDRESS)
        other.update(address=deepcopy(fixture.ADDRESS), point=list(fixture.POINT))
        exposed.reverse()
        exposed[0]["address"]["placements"].clear()
        exposed.append(dict(id="invented"))
        self.assertEqual(menu.items, original)
        with patch.object(intent.preview, "prepare_request") as prepare:
            for token in (other["id"], "invented"):
                with self.assertRaises(ValueError):
                    menu.prepare(proposal(token))
            prepare.assert_not_called()

    def test_no_policy_leak_or_fixed_side(self):
        host = self.display()
        menu = self.menu(host)
        left, = (i for i in menu.items if i["address"]["placements"][0] == "16")
        host.policy.update(target=left["address"], region=[188, 246, 212, 270], point=left["point"], write=.25)
        updated = self.menu(host)
        self.assertEqual(menu.items, updated.items)
        decision = proposal(left["id"], .25)
        with self.assertRaises(ValueError):
            menu.prepare(decision)
        self.assertEqual(updated.prepare(decision)["target"], left["address"])

    def test_stale_and_refused_without_preview(self):
        for change in ("other", "expired", "closed", "changed-policy", "bad-old", "wrong-value"):
            host = self.display()
            if change == "bad-old":
                host.policy["expected"]["effective"] = True
            menu = self.menu(host)
            chosen, = (i for i in menu.items if i["address"] == fixture.ADDRESS)
            decision = proposal(chosen["id"])
            if change == "other":
                menu = self.menu(self.display("reordered"))
            if change == "expired":
                host.proof["session"] += "-new"
            if change == "closed":
                host.fail = host.stage
            if change == "changed-policy":
                host.policy["tolerance"] = 1 - host.policy["tolerance"]
            if change == "wrong-value":
                decision["value"] = .25
            with self.subTest(change=change), patch.object(intent.preview, "prepare_request") as prepare:
                with self.assertRaises(ValueError):
                    menu.prepare(decision)
                prepare.assert_not_called()

    def test_incomplete_or_stale_observation(self):
        for change in ("missing-receipt", "submitted", "presented", "source", "readback", "bindings"):
            host = self.display()
            row = host.proof["frames"][host.proof["latest"]]
            if change == "missing-receipt":
                row["receipt"] = None
            if change in ("submitted", "presented"):
                row["receipt"][change] = False
            if change == "source":
                row["activeDigest"] = "0" * 64
            if change == "readback":
                row["readback"] = "0" * 64
            if change == "bindings":
                row["instances"].pop()
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.menu(host)

    def test_locator_evidence_is_rechecked(self):
        change = None

        def locate(*args, **kwargs):
            result = deepcopy(fixture.frame.locate(*args, **kwargs))
            if change == "zero":
                result["address"]["contribution"] = 0
            elif change == "masked":
                result["address"]["runtimeOverride"] = True
            elif change == "instance":
                result["address"]["instance"] = "unrelated"
            elif change == "ambiguous":
                result["contributors"].append(result["address"])
            elif change == "point":
                result["point"][0] += 1
            elif change == "stale":
                result["generation"] += 1
            return result

        for fault in ("zero", "masked", "instance", "ambiguous", "point", "stale"):
            change = None
            menu = self.menu(self.display(), locate)
            chosen, = (i for i in menu.items if i["address"] == fixture.ADDRESS)
            change = fault
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                menu.prepare(proposal(chosen["id"]))


if __name__ == "__main__":
    unittest.main()
