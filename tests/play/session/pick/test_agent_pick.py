"""PLTRACE-01. Deterministic CPU fixtures, with no claim of device presentation."""
from base64 import b64encode
from copy import deepcopy
from pathlib import Path
import sys
import unittest


ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/qa_cli"))
try:
    from agent_pick import latest, select, validate
finally:
    del sys.path[0]


def instance(key, placement="18", load="hangar-1", generation=7):
    address = dict(rootGuid="c211000000000001", placements=[placement], node="9",
                   component="11", typeGuid="f211000000000001", field="speed", stableId="1")
    layers = [dict(layer="default", value=15), dict(layer="field", value=40, file="Assets/ship.json"),
              dict(layer="placement", value=80, file="Assets/hangar.json")]
    return dict(id=key, world="world-2", load=load, object="ship-" + placement, objectGeneration=generation,
                address=address, layers=layers, runtime=80, alive=True, runtimeOverride=False, dynamic=False)


def draw(key="third", **changes):
    return dict(instance=key, objectGeneration=7, rect=[0, 0, 60, 20],
                transform=[2, 0, 0, 2, 10, 30], clips=[], input="target", opacity=1) | changes


def frame(**changes):
    return dict(viewport="game", frame=19, submission=31, bounds=[10, 20, 200, 180],
                submitted=True, presented=True, draws=[draw()]) | changes


def request(**changes):
    return dict(viewport="game", frame=19, submission=31, point=[30, 54]) | changes


def observation():
    return dict(frames=[frame()], instances=[instance("third")], instancesComplete=True)


class PickTests(unittest.TestCase):
    def setUp(self):
        self.obs = observation()
        self.shown = self.obs["frames"][0]
        self.target = self.obs["instances"][0]

    def refused(self, reason, **changes):
        item = select(self.obs, request(**changes))
        self.assertEqual(item["status"], "refused")
        self.assertIn(reason, item["reasons"])
        self.assertIsNone(item["selected"])
        self.assertIsNone(item["address"])
        self.assertIs(item["writesAuthorized"], False)
        return item

    def test_same_point_and_explicit_query_return_the_same_detached_snapshot(self):
        original = deepcopy(self.obs)
        self.assertIs(validate(self.obs), self.obs)
        plain = select(self.obs, request())
        explicit = select(self.obs, request(instance="third", address=self.target["address"]))
        self.assertEqual(plain, explicit)
        self.assertEqual(plain["status"], "selected")
        self.assertEqual(plain["reasons"], [])
        self.assertIs(plain["writesAuthorized"], False)
        self.assertEqual(plain["shared"], ["third"])
        self.assertEqual(plain["address"]["placements"], ["18"])
        self.assertEqual(plain["selected"]["objectGeneration"], 7)
        self.assertEqual([item["value"] for item in plain["selected"]["layers"]], [15, 40, 80])
        self.assertEqual(plain["hitStack"][0]["local"], [10, 12])
        self.assertEqual(plain["contributors"][0]["contribution"], 1)
        plain["selected"]["layers"].clear()
        plain["address"]["placements"].reverse()
        self.assertEqual(self.obs, original)
        self.assertEqual(explicit["selected"], self.target)

    def test_no_receipt_no_screen_result(self):
        self.obs.update(instances=[], frames=[])
        self.assertIs(validate(self.obs), self.obs)
        self.refused("unpresented")
        self.obs["frames"] = [frame(presented=False, readback=True)]
        self.refused("unpresented")
        self.obs["frames"] = [frame(submitted=False)]
        self.refused("invalid_receipt")
        with self.assertRaisesRegex(ValueError, "invalid_receipt"):
            validate(self.obs)

    def test_select_last_confirmed_frame_in_requested_viewport(self):
        self.obs["frames"].extend([
            frame(viewport="tool", frame=110, submission=280, draws=[]),
            frame(frame=20, submission=32, presented=False, draws=[]),
            frame(frame=18, submission=30, draws=[])])
        self.assertEqual(select(self.obs, request())["status"], "selected")
        self.refused("stale_frame", frame=20, submission=32)
        self.refused("stale_frame", frame=18, submission=30)
        self.refused("stale_frame", submission=99)
        self.refused("unpresented", viewport="absent")
        self.refused("no_hit", viewport="tool", frame=110, submission=280)
        self.obs["frames"].append(frame(submission=33))
        self.refused("ambiguous_frame")

    def test_latest_frame_and_active_generation_are_not_interchangeable(self):
        self.obs["frames"].append(frame(frame=20, submission=32))
        self.refused("stale_frame")
        self.obs["frames"].pop()
        self.obs["generation"] = 2
        self.shown["generation"] = 1
        self.refused("stale_binding")
        self.shown["generation"] = 2
        self.target["objectGeneration"] = 8
        self.refused("stale_instance")
        self.target["objectGeneration"] = 7
        self.target["alive"] = False
        self.refused("stale_instance")
        self.target["alive"] = True
        del self.shown["draws"][0]["objectGeneration"]
        self.refused("stale_instance")

    def test_discovery_and_selection_use_the_same_receipt_rules(self):
        self.obs["frames"].append(frame(frame=20, submission=32, presented=False))
        self.assertEqual(latest(self.obs, "game"), (self.shown, []))
        self.assertEqual(latest(self.obs, "other"), (None, ["unpresented"]))
        self.obs["frames"].append(frame(frame=18, submission=34))
        self.assertEqual(latest(self.obs, "game"), (None, ["ambiguous_frame"]))
        self.refused("ambiguous_frame")
        self.obs["frames"].pop()
        self.shown["session"] = "old"
        self.assertEqual(latest(self.obs, "game"), (None, ["stale_binding"]))
        self.refused("stale_binding")

    def test_rotation_reflection_screen_clips_and_half_open_edges(self):
        self.shown["draws"] = [draw(transform=[0, 2, -3, 0, 90, 30],
                                    clips=[[36, 36, 44, 45], [20, 40, 50, 30]])]
        item = select(self.obs, request(point=[60, 50]))
        self.assertEqual(item["hitStack"][0]["local"], [10, 10])
        self.assertEqual(item["status"], "selected")
        for point in ([35, 42], [40, 39], [70, 40], [36, 70]):
            with self.subTest(point=point):
                hidden = self.refused("no_hit", point=point)
                self.assertEqual(hidden["contributors"], [])
        self.refused("outside_viewport", point=[210, 50])
        self.shown["draws"] = [draw(transform=[-2, 0, 0, 1, 170, 30])]
        self.assertEqual(select(self.obs, request(point=[170, 30]))["status"], "selected")
        self.refused("no_hit", point=[50, 30])
        self.refused("no_hit", point=[60, 50])

    def test_width_change_uses_only_the_presented_layout(self):
        self.shown.update(bounds=[0, 0, 1080, 1800],
                          draws=[draw(rect=[621, 1460, 378, 140], transform=[1, 0, 0, 1, 0, 0])])
        candidate = deepcopy(self.shown)
        candidate.update(frame=20, submission=32, presented=False)
        candidate["draws"][0]["rect"] = [600, 1460, 420, 140]
        self.obs["frames"].append(candidate)
        self.refused("no_hit", point=[1010, 1530])
        candidate["presented"] = True
        item = select(self.obs, request(frame=20, submission=32, point=[1010, 1530]))
        self.assertEqual(item["status"], "selected")
        self.refused("no_hit", frame=20, submission=32, point=[1020, 1530])

    def test_pass_through_decoration_does_not_erase_visible_owner(self):
        self.shown["draws"] = [draw(None, input="pass"), draw(opacity=0.5),
                               draw(None, input="pass", opacity=0.25)]
        item = select(self.obs, request())
        self.assertEqual(item["status"], "selected")
        self.assertEqual([hit["order"] for hit in item["hitStack"]], [2])
        layers = [(d["order"], d["contribution"]) for d in item["contributors"]]
        self.assertEqual(layers, [(3, 0.25), (2, 0.375), (1, 0.375)])
        self.shown["draws"][-1]["opacity"] = 1
        result = self.refused("occluded")
        self.assertEqual(result["candidates"], [self.target])
        self.shown["draws"][-1] = draw(input="pass")  # Action label uses its button's owner.
        self.assertEqual(select(self.obs, request())["status"], "selected")

    def test_modal_blocker_unknown_input_and_unsupported_blend(self):
        for policy, reason in (("block", "blocked"), ("unknown", "unknown_input")):
            with self.subTest(policy=policy):
                self.shown["draws"] = [draw(), draw(None, input=policy, opacity=0)]
                denied = self.refused(reason)
                self.assertEqual([d["instance"] for d in denied["hitStack"]], [None, "third"])
                self.assertTrue(denied["hitStack"][1]["blocked"])
                self.assertEqual(denied["contributors"][0]["instance"], "third")
        self.shown["draws"] = [draw(known=False)]
        self.assertEqual(self.refused("unknown_input")["candidates"], [self.target])
        self.shown["draws"] = [draw(blend="additive")]
        self.assertEqual(self.refused("unknown_contribution")["contributors"], [])

    def test_transparent_texel_and_alpha_composition(self):
        mask = dict(width=2, height=2, alpha=b64encode(bytes([255, 128, 0, 64])).decode())
        self.shown["draws"] = [draw(mask=mask, opacity=0.5)]
        self.refused("occluded", point=[30, 54])  # Lower left texel is transparent.
        sample = select(self.obs, request(point=[70, 54]))["contributors"][0]
        self.assertEqual(sample["texel"], [1, 1])
        self.assertAlmostEqual(sample["contribution"], 32 / 255)
        mask["alpha"] = "AQ=="
        with self.assertRaisesRegex(ValueError, "invalid_mask"):
            validate(self.obs)

    def test_stacked_targets_preserve_candidates_and_explicit_lower_is_blocked(self):
        self.obs["instances"].append(instance("first", placement="16"))
        self.shown["draws"].append(draw("first", opacity=0.5))
        denied = self.refused("ambiguous_target")
        self.assertEqual([row["id"] for row in denied["candidates"]], ["first", "third"])
        self.assertEqual(denied["shared"], [])
        self.refused("occluded", instance="third")
        winner = select(self.obs, request(instance="first"))
        self.assertEqual(winner["address"]["placements"], ["16"])
        self.refused("instance_mismatch", instance="absent")
        self.refused("address_mismatch", instance="first", address=self.target["address"])

    def test_shared_source_requires_instance_even_when_second_is_offscreen(self):
        other = instance("second-load", load="hangar-2")
        other["address"]["field"] = "velocity"  # Alias retains the stable field identity.
        self.obs["instances"].append(other)
        denied = self.refused("shared_source")
        self.assertEqual(denied["candidates"], [self.target, other])
        self.assertEqual(denied["shared"], ["third", "second-load"])
        self.refused("instance_mismatch", instance="second-load")
        winner = select(self.obs, request(instance="third"))
        self.assertEqual(winner["status"], "selected")
        self.assertEqual(winner["shared"], denied["shared"])
        self.assertIs(winner["writesAuthorized"], False)
        other["alive"] = False
        self.assertEqual(select(self.obs, request())["shared"], ["third"])

    def test_instance_set_and_runtime_masks(self):
        del self.obs["instancesComplete"]
        self.refused("incomplete_instances")
        self.obs["instancesComplete"] = True
        self.target["runtimeOverride"] = True
        self.refused("runtime_override")  # Masking the same number still matters.
        self.target.update(runtimeOverride=False, runtime=81)
        self.refused("runtime_mismatch")
        self.target.update(runtime=80, dynamic=True)
        self.refused("dynamic_source")
        self.target.update(dynamic=False, layers=[])
        self.refused("missing_layers")
        self.target.update(address=None)
        self.assertEqual(self.refused("missing_source")["candidates"], [self.target])
        self.obs["instances"].clear()
        self.refused("unknown_instance")

    def test_float_projection_and_removal_of_the_last_binding(self):
        self.target["layers"][-1]["value"] = 0.30000001192092896
        self.target["runtime"] = 0.3
        self.assertEqual(select(self.obs, request())["status"], "selected")
        self.target["runtime"] = 0.3000001
        self.refused("runtime_mismatch")
        del self.target["runtime"]
        self.refused("missing_runtime")

    def test_object_reuse_and_old_version_do_not_rebind(self):
        self.obs["instances"].append(instance("new", generation=8))
        self.refused("inconsistent_generation", instance="third")
        self.obs["instances"].pop()
        self.obs["contentRevision"] = "1" * 64
        self.shown["contentRevision"] = "2" * 64
        self.refused("stale_binding")

    def test_invalid_ids_transforms_and_forged_authorization_are_not_accepted(self):
        for req in (request(frame=True), request(point=[0, float("inf")]), request(approve=True),
                    request(address=self.target["address"] | {"stableId": 1})):
            with self.subTest(request=req), self.assertRaises(ValueError):
                select(self.obs, req)
        for change in (dict(transform=[1, 2, 2, 4, 0, 0]), dict(clips=[[0, 0, -1, 2]]),
                       dict(opacity=True), dict(rect=[0, 0, float("nan"), 12])):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.shown["draws"] = [draw(**change)]
                validate(self.obs)
        self.shown["draws"] = [draw()]
        self.obs["instances"].append(deepcopy(self.target))
        with self.assertRaisesRegex(ValueError, "duplicate_instance"):
            validate(self.obs)


if __name__ == "__main__":
    unittest.main()
