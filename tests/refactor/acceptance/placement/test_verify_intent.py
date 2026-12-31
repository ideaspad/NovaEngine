"""Offline public checks. Set NOVA_INTENT_ROOT and NOVA_INTENT_PIN for full archival negatives."""
from copy import deepcopy
import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import verify_intent as check
finally:
    del sys.path[0]


TARGET = check.verify_merge.POLICY["target"]
OFFERS = [dict(id="1" * 16, point=[680, 258], current=1.0, address=TARGET),
          dict(id="2" * 16, point=[200, 258], current=1.0, address=dict(TARGET, placements=["16", "4"]))]
REQUEST = dict(base=dict(livePin="a" * 64), target=TARGET, point=[680, 258], write=0.5,
               expected=dict(effective=1, overrideExists=False))
CHOICE = dict(case="normal", items=OFFERS, decision=dict(action="propose", id=OFFERS[0]["id"], value=0.5))
PRESET = dict(context=12288, max_tokens=512, timeout_s=210)


def simulated_turn():
    messages, schema = check.select_intent.request(OFFERS, check.PROMPT)
    decision = deepcopy(CHOICE["decision"])
    text = json.dumps(decision)
    raw = dict(choices=[dict(finish_reason="stop", index=0, message=dict(role="assistant", content=text))],
               usage=dict(prompt_tokens=99, completion_tokens=12, total_tokens=111,
                          prompt_tokens_details=dict(cached_tokens=0)),
               timings=dict(prompt_n=99, predicted_n=12, cache_n=0))
    response = dict(raw=raw, text=text, reason="stop", prompt=99, completion=12, elapsed_ns=10, cache=0)
    return dict(messages=messages, schema=schema, seed=20261230, decision=decision, response=response)


def replace(item, path, value):
    for key in path[:-1]:
        item = item[key]
    item[path[-1]] = value


class TurnTests(unittest.TestCase):
    def test_both_orders_bind_to_the_right_instance(self):
        for items in (OFFERS, OFFERS[::-1]):
            check._choice(dict(CHOICE, items=items), "normal", items, REQUEST, "a" * 64)
        for key, value in ((("items", 1, "address", "approved"), True), (("items", 0, "path"), "file"),
                           (("items", 0, "current"), True), (("items", 0, "point"), [679, 258]),
                           (("items", 1, "id"), OFFERS[0]["id"]), (("decision", "id"), OFFERS[1]["id"]),
                           (("decision", "approved"), True), (("decision", "value"), 1),
                           (("case",), "reordered"), (("verified",), True)):
            choice = deepcopy(CHOICE)
            replace(choice, key, value)
            with self.subTest(key=key), self.assertRaises(ValueError):
                check._choice(choice, "normal", OFFERS, REQUEST, "a" * 64)

    def test_display_and_write_cannot_diverge(self):
        for key, value in ((("base", "livePin"), "b" * 64), (("target", "placements"), ["16", "4"]),
                           (("write",), 0.9), (("expected", "effective"), 0.75),
                           (("expected", "overrideExists"), True), (("point",), [200, 258])):
            request = deepcopy(REQUEST)
            replace(request, key, value)
            with self.subTest(key=key), self.assertRaises(ValueError):
                check._choice(CHOICE, "normal", OFFERS, request, "a" * 64)

    def test_scripted_has_no_model_credit(self):
        turn = dict(messages=[], schema=None, response=None, seed=0, decision=CHOICE["decision"])
        check._turn(turn, CHOICE, "scripted", 0, PRESET)
        for candidate in (dict(turn, seed=False), dict(turn, response={}), dict(turn, done=True), simulated_turn()):
            with self.assertRaises(ValueError):
                check._turn(candidate, CHOICE, "scripted", 0, PRESET)
        with self.assertRaises(ValueError):
            check._turn(turn, CHOICE, "model", 0, PRESET)

    def test_model_turn_is_exactly_reconstructible(self):
        for index in range(3):
            turn = simulated_turn()
            turn["seed"] += index
            check._turn(turn, CHOICE, "model", index, PRESET)
        for path, value in ((("seed",), 0), (("messages", 0, "content"), "choose first"),
                            (("messages", 1, "content"), "approved"), (("schema",), {}),
                            (("response", "reason"), "length"), (("response", "text"), "{}"),
                            (("response", "raw", "choices", 0, "message", "role"), "system"),
                            (("response", "raw", "choices", 0, "finish_reason"), "length"),
                            (("response", "raw", "choices", 0, "message", "content"), "{}"),
                            (("response", "raw", "choices", 0, "message", "tool_calls"), ["edit"]),
                            (("decision", "action"), "done")):
            turn = simulated_turn()
            replace(turn, path, value)
            with self.subTest(path=path), self.assertRaises(ValueError):
                check._turn(turn, CHOICE, "model", 0, PRESET)

    def test_no_fallback_even_if_text_and_raw_agree(self):
        for text in ('{"action":"decline"}', '{"action":"blocked"}', '{"action":"done"}',
                     json.dumps(dict(CHOICE["decision"], id=OFFERS[1]["id"])),
                     json.dumps(dict(CHOICE["decision"], value=0.4)),
                     json.dumps(dict(CHOICE["decision"], grant="yes"))):
            turn = simulated_turn()
            turn["response"]["text"] = text
            turn["response"]["raw"]["choices"][0]["message"]["content"] = text
            with self.assertRaises(ValueError):
                check._turn(turn, CHOICE, "model", 0, PRESET)

    def test_wrong_budgets_or_backend_accounting(self):
        for path, value in ((("cache",), False), (("completion",), 513), (("elapsed_ns",), 90_000_000_000),
                            (("elapsed_ns",), 0), (("prompt",), 12288), (("raw", "timings", "cache_n"), 1),
                            (("raw", "timings", "predicted_n"), 10), (("raw", "timings", "prompt_n"), 98),
                            (("raw", "usage", "total_tokens"), 99), (("raw", "usage", "completion_tokens"), 8),
                            (("raw", "usage", "prompt_tokens_details", "cached_tokens"), 1)):
            turn = simulated_turn()
            replace(turn["response"], path, value)
            with self.subTest(path=path), self.assertRaises(ValueError):
                check._turn(turn, CHOICE, "model", 0, PRESET)

    def test_ambiguous_json_and_missing_evidence(self):
        for data in (b'{"x":1,"x":1}', b'{"a":{"x":0,"x":1}}', b'{"x":NaN}', b'1e500'):
            with self.assertRaises(ValueError):
                check._decode(data)
        for pin in (None, "", "0" * 64, "f" * 65):
            with self.assertRaises(ValueError):
                check.verify(check.HERE, pin)


class TimelineTests(unittest.TestCase):
    def test_step_log_is_unambiguous(self):
        lines = [check._encode(dict(time_ns=i + 1)) + b"\n" for i in range(20)]
        self.assertEqual(len(check._steps(b"".join(lines))), 20)
        for changed in (lines[:-1], lines[::-1], lines + lines[:1], lines[:19] + lines[18:19]):
            with self.assertRaises(ValueError):
                check._steps(b"".join(changed))

    def test_steps_must_straddle_their_physical_events(self):
        review = {"operation": "op"}
        original = dict(qpcFrequency=10_000_000, livePin="a" * 64, observedQpc=9, recheckedQpc=85)
        pins = dict(timeline=dict(applyQpc=65, queriedQpc=75), result="b" * 64, p="c" * 64)
        expected = [("observe", original["livePin"]), ("menu", check._sha(check._encode(OFFERS))),
                    ("decision", check._sha(check._encode(CHOICE["decision"]))),
                    ("request", check._sha(check._encode(REQUEST))), ("preview", check._sha(check._encode(review))),
                    ("committed", pins["result"]), ("reload", pins["p"])]
        steps = [dict(case="normal", step=name, pin=pin, time_ns=t * 100)
                 for (name, pin), t in zip(expected, [10, 20, 30, 40, 60, 80, 100], strict=True)]

        def read(directory, name):
            self.assertEqual(name, "commands")
            return [dict(sendQpc=45), dict(receivedQpc=55 if directory.name == "b" else 95)]

        def validate(rows, elapsed=100):
            check._timeline(rows, Path("normal"), "normal", pins, original, CHOICE, REQUEST, review,
                            dict(elapsed_ns=elapsed))

        with patch.object(check.verify_merge.replay, "rows", read):
            validate(steps)
            with self.assertRaises(ValueError):
                validate(steps, 1001)
            for index, field, value in ((0, "time_ns", 800), (3, "time_ns", 4550), (4, "time_ns", 5300),
                                        (4, "time_ns", 6600), (5, "time_ns", 7400), (6, "time_ns", 9400),
                                        (5, "step", "rejected"), (1, "pin", "d" * 64), (2, "done", True)):
                rows = deepcopy(steps)
                rows[index][field] = value
                with self.subTest(index=index, field=field), self.assertRaises(ValueError):
                    validate(rows)


class RecordingTests(unittest.TestCase):
    """Overlay individual reads and reseal the enclosing public evidence, without writing it."""

    @classmethod
    def setUpClass(cls):
        root, pin = (os.environ.get("NOVA_INTENT_" + key) for key in ("ROOT", "PIN"))
        if not root and not pin:
            raise unittest.SkipTest("no public placement archive configured")
        if not root or not pin:
            raise ValueError("both public root and independent pin required")
        cls.root, cls.pin = Path(root).absolute(), pin
        cls.summary = check._json(cls.root / "summary.json", pin)

    def reject(self, summary, overlays):
        files = {self.root / path: raw for path, raw in overlays.items()}
        raw = check._encode(summary) + b"\n"
        files[self.root / "summary.json"] = raw
        original = Path.read_bytes
        with patch.object(Path, "read_bytes", lambda p: files[p] if p in files else original(p)):
            with self.assertRaises(ValueError):
                check.verify(self.root, check._sha(raw))

    def test_replay_and_limits_of_relocation(self):
        result = check.verify(self.root, self.pin)
        self.assertEqual((result["choices"], result["commits"], result["staleRefusals"]), (3, 2, 1))
        self.assertTrue(result["preserved"] and result["frameEvidence"])
        self.assertEqual(len({s["session"] for s in result["restarts"]}), 2)
        self.assertEqual(len({s["image"] for s in result["restarts"]}), 1)
        project = self.root / "live/merge/normal/p/work"
        marker = check._json(self.root / "live/merge/normal/journal/test-copy.json")
        expected = os.name == "nt" and Path(marker["project"]) == project
        self.assertIs(result["verified"], expected)
        self.assertIs(result["diskIdentityChecked"], expected)
        self.assertIs(result["relocated"], not expected)
        with patch.object(check.verify_merge, "_disk", return_value=False):
            moved = check.verify(self.root, self.pin)
        self.assertFalse(moved["verified"])
        self.assertTrue(moved["frameEvidence"] and moved["relocated"])

    def test_summary_is_never_authority(self):
        with self.assertRaises(ValueError):
            check.verify(self.root, "0" * 64)
        for mutation in (dict(verified=True), dict(inputs={}), dict(prompt="different"),
                         dict(hostPin="0" * 64), dict(schema=True), dict(turnsPin=None)):
            with self.subTest(key=list(mutation)):
                self.reject(dict(self.summary, **mutation), {})

    def test_hidden_option_or_stale_offer_even_when_resealed(self):
        live = self.root / "live"
        choices = check._json(live / "choices.json", self.summary["choicesPin"])
        for variant in ("grant", "omit", "reorder", "stale", "wrong point", "address leak"):
            altered = deepcopy(choices)
            offered = altered[2]["items"]
            if variant == "grant":
                offered[0]["grant"] = True
            elif variant == "omit":
                offered.pop()
            elif variant == "reorder":
                offered.reverse()
            elif variant == "stale":
                altered[2]["items"] = altered[1]["items"]
            elif variant == "wrong point":
                offered[0]["point"][0] += 1
            else:
                offered[1]["address"]["path"] = "assets/scene.json"
            steps = check._steps(check._raw(live / "steps.jsonl", self.summary["stepsPin"]))
            steps[14]["pin"] = check._sha(check._encode(altered[2]["items"]))
            log = b"".join(check._encode(row) + b"\n" for row in steps)
            data = check._encode(altered) + b"\n"
            with self.subTest(variant=variant):
                self.reject(dict(self.summary, choicesPin=check._sha(data), stepsPin=check._sha(log)),
                            {"live/choices.json": data, "live/steps.jsonl": log})

    def test_unrelated_turn_or_stale_callback(self):
        turns = check._json(self.root / "turns.json", self.summary["turnsPin"])
        self.reject(self.summary, {"decision-02.json": check._encode(turns[0])})
        changes = [(("seed",), 13), (("decision", "action"), "done")]
        if self.summary["mode"] == "model":
            changes.extend([(("response", "raw", "timings", "cache_n"), 1),
                            (("messages", 1, "content"), "changed prompt"),
                            (("response", "raw", "choices", 0, "message", "content"), "{}")])
        for fields, value in changes:
            changed = deepcopy(turns)
            replace(changed[1], fields, value)
            data = check._encode(changed) + b"\n"
            with self.subTest(fields=fields):
                self.reject(dict(self.summary, turnsPin=check._sha(data)),
                            {"turns.json": data, "decision-02.json": check._encode(changed[1]) + b"\n"})

    def test_disputed_approval_rejection_or_restart(self):
        parent = self.root / "live/merge"
        for case, key, file, field, value in (
            ("normal", "grant", "grant.json", ("actor",), "model"),
            ("reordered/conflict", "rejection", "rejection.json", ("query", "state"), "committed"),
            ("reordered", "p", "p/summary.json", ("hostClosed",), False),
        ):
            inner = check._json(parent / "summary.json", self.summary["mergePin"])
            pins = inner["cases"]
            for part in case.split("/"):
                pins = pins[part]
            material = check._json(parent / case / file, pins[key])
            replace(material, field, value)
            data = check._encode(material) + b"\n"
            pins[key] = check._sha(data)
            raw = check._encode(inner) + b"\n"
            with self.subTest(case=case):
                self.reject(dict(self.summary, mergePin=check._sha(raw)),
                            {"live/merge/summary.json": raw, f"live/merge/{case}/{file}": data})
        for name in ("p/readbacks/1.rgba", "a/events.jsonl", "b/readbacks/1.rgba", "p/work/assets/scene.json"):
            with self.subTest(name=name):
                self.reject(self.summary, {"live/merge/normal/" + name: b""})


if __name__ == "__main__":
    unittest.main()
