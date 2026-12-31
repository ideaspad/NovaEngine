"""Public paired-card fixtures only. No server or game process is started."""
from copy import deepcopy
import json
import unittest
from unittest.mock import Mock

from select_intent import TurnError, choose, decode, request


PROMPT = "请只将指定实例的不透明度改为 0.5。"
ADDRESS = dict(rootGuid="c300000000000021", placements=["16", "4"], node="9", component="11",
               typeGuid="d100000000000001", stableId="2", field="opacity")
ITEMS = [
    dict(address=ADDRESS, id="e34a6d7b92ca5103", point=[200, 258], current=1),
    dict(address=dict(ADDRESS, placements=["17", "4"]), id="aba572546096b821", point=[680, 258], current=1),
]
PROPOSAL = dict(action="propose", id=ITEMS[1]["id"], value=0.5)


def answer(text):
    return dict(text=text, reason="stop", prompt=57, completion=29, cache=0, elapsed_ns=373,
                raw={"choices": [{"message": {"role": "assistant", "content": text}, "finish_reason": "stop"}]})


class Select(unittest.TestCase):
    def test_symmetric_menu(self):
        listed = [item["id"] for item in ITEMS]
        for menu in (ITEMS, ITEMS[::-1]):
            messages, schema = request(menu, PROMPT)
            self.assertEqual([m["role"] for m in messages], ["system", "user"])
            self.assertEqual(json.loads(messages[1]["content"]), dict(items=menu, prompt=PROMPT))
            for word in (*listed, "200", "680", "0.5", "左", "右"):
                self.assertNotIn(word, messages[0]["content"])
            self.assertEqual(set(schema), {"anyOf"})
            propose, decline, blocked = schema["anyOf"]
            self.assertEqual(propose["properties"]["id"], dict(type="string", enum=[i["id"] for i in menu]))
            self.assertEqual(propose["properties"]["value"], {"type": "number"})
            for option, action in ((propose, "propose"), (decline, "decline"), (blocked, "blocked")):
                self.assertEqual(option["properties"]["action"]["enum"], [action])
                self.assertFalse(option["additionalProperties"])
                self.assertEqual(option["required"], list(option["properties"]))
                self.assertEqual(set(option["required"]), set(PROPOSAL) if action == "propose" else {"action"})
            self.assertEqual(decode(json.dumps(PROPOSAL), menu), PROPOSAL)
        self.assertEqual(request(ITEMS, PROMPT)[0][0], request(ITEMS[::-1], "另一项请求")[0][0])

    def test_model_call_and_reconstruction(self):
        response = answer(json.dumps(PROPOSAL))
        model = Mock()
        model.complete.return_value = response
        turn = choose(model, ITEMS, PROMPT, 13, 2.75)
        messages, schema = request(ITEMS, PROMPT)
        model.complete.assert_called_once_with(messages, schema, 13, 2.75)
        self.assertIs(turn["response"], response)
        self.assertEqual(turn, dict(seed=13, messages=messages, schema=schema, response=response, decision=PROPOSAL))
        self.assertEqual(turn["decision"], decode(turn["response"]["text"], ITEMS))

    def test_both_options_and_values_are_proposals_only(self):
        for item in ITEMS:
            for number in (1, 0, -0.25, 0.875):
                decision = dict(PROPOSAL, id=item["id"], value=number)
                self.assertEqual(decode(json.dumps(decision), ITEMS), decision)

    def test_stops_have_no_parameters(self):
        for action in ("decline", "blocked"):
            self.assertEqual(decode(json.dumps(dict(action=action)), ITEMS), dict(action=action))
            with self.assertRaises(ValueError):
                decode(json.dumps(dict(action=action, reason="extra")), ITEMS)
        self.assertEqual(len(request([], PROMPT)[1]["anyOf"]), 2)
        with self.assertRaises(ValueError):
            decode(json.dumps(PROPOSAL), [])

    def test_invalid_or_privileged_options_do_not_reach_model(self):
        source = ITEMS[0]
        model = Mock()
        for bad in [dict(source, policy="grant"), dict(source, address=dict(ADDRESS, path="file")),
                    dict(source, address=dict(ADDRESS, placements=["16", {"permission": True}])),
                    dict(source, id="/path"), dict(source, point=[1, True]), dict(source, current=False),
                    dict(source, current=float("nan")), dict(source, address=dict(ADDRESS, placements=[]))]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                choose(model, [bad], PROMPT, 19, 1)
        for duplicate in (dict(ITEMS[1], id=source["id"]), dict(source, id="duplicate_address")):
            with self.assertRaises(ValueError):
                choose(model, [source, duplicate], PROMPT, 19, 1)
        model.complete.assert_not_called()

    def rejected(self, response):
        model = Mock()
        model.complete.return_value = response
        original = deepcopy(response)
        with self.assertRaises(TurnError) as raised:
            choose(model, ITEMS, PROMPT, 7, 30)
        messages, schema = request(ITEMS, PROMPT)
        model.complete.assert_called_once_with(messages, schema, 7, 30)
        self.assertEqual(raised.exception.turn, dict(seed=7, messages=messages, schema=schema,
                                                    response=original, decision=None))

    def test_invalid_json_and_extra_decisions(self):
        for output in ["[]", "null", "{}", "{", "true", "完成", '{"action":"done"}',
                       '{"action":"blocked","action":"blocked"}', '{"action":"decline"} {}',
                       'json\n{"action":"decline"}', "[" * 2500]:
            with self.subTest(output=output[:28]):
                self.rejected(answer(output))

    def test_unknown_id_or_approval_not_recovered(self):
        for change in (dict(id=42), dict(id="previous"), dict(path="demo"), dict(approved=True),
                       dict(action="apply"), dict(result="done"), dict(value="0.5"), dict(value=True),
                       dict(value=None), dict(value=float("nan")), dict(value=float("inf"))):
            with self.subTest(change=change):
                self.rejected(answer(json.dumps(dict(PROPOSAL, **change))))
        self.rejected(answer(json.dumps(PROPOSAL).replace("0.5", "1e999")))

    def test_raw_response_retained_on_invalid_finish(self):
        original = answer(json.dumps(PROPOSAL))
        for changed in (dict(reason="length"), dict(reason=None), dict(text=None), dict(cache=True),
                        dict(cache=1), dict(completion=0), dict(prompt=-1), dict(raw=None)):
            self.rejected(dict(original, **changed))
        self.rejected({"text": original["text"], "reason": "stop"})

    def test_snapshot_frozen_during_request(self):
        options = deepcopy(ITEMS)

        def observe(*args):
            options[1]["id"] = "later"
            return answer(json.dumps(PROPOSAL))

        model = Mock()
        model.complete.side_effect = observe
        turn = choose(model, options, PROMPT, 0, 3)
        self.assertEqual(turn["decision"], PROPOSAL)
        with self.assertRaises(ValueError):
            decode(turn["response"]["text"], options)

    def test_no_request_after_bad_input(self):
        model = Mock()
        for prompt, seed, timeout in (("", 1, 2), (PROMPT, True, 2), (PROMPT, -1, 2), (PROMPT, 2**31, 2),
                                      (PROMPT, 1, 0), (PROMPT, 1, float("inf"))):
            with self.assertRaises(ValueError):
                choose(model, ITEMS, prompt, seed, timeout)
        model.complete.assert_not_called()

    def test_transport_error_propagates_without_retry(self):
        model = Mock()
        failure = TimeoutError("synthetic")
        model.complete.side_effect = failure
        with self.assertRaises(TimeoutError) as raised:
            choose(model, ITEMS, PROMPT, 1, 5)
        self.assertIs(raised.exception, failure)
        model.complete.assert_called_once()


if __name__ == "__main__":
    unittest.main(verbosity=2)
