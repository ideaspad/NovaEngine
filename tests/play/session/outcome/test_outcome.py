"""The test oracle is independent of the game's success message and the CLI exit code."""
from copy import deepcopy
from pathlib import Path
import sys
import unittest

from fixtures import reject, scenario, supplement

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools/qa_cli"))
from agent_outcome import trace


class Outcomes(unittest.TestCase):
    def setUp(self):
        self.obs, self.req, self.ev = scenario("Starfall")
        self.reply = self.ev["rows"][0]
        self.record = self.reply["state"]["outcome"]

    def evaluate(self, expected, *, obs=None, request=None, evidence=None):
        args = (self.obs if obs is None else obs, self.req if request is None else request,
                self.ev if evidence is None else evidence)
        frozen = deepcopy(args)
        result = trace(*args)
        self.assertEqual(expected, result["status"], result)
        self.assertIs(False, result["replay"])
        self.assertEqual(args, frozen)
        self.assertTrue("lookup" not in result or result["lookup"]["op"] == "query")
        return result

    def test_both_projects_and_repeated_receipts(self):
        for game, target in (("Starfall", 1), ("Starport", "ascending")):
            obs, req, events = scenario(game)
            first = self.evaluate("occurred", obs=obs, request=req, evidence=events)
            self.assertEqual(target, first["business"]["after"])
            events["rows"].append(dict(deepcopy(events["rows"][0]), op="query"))
            obs["frames"].append(dict(obs["frames"][-1], viewport="other", frame=314))
            self.assertEqual(first, self.evaluate("occurred", obs=obs, request=req, evidence=events))

    def test_visual_success_never_replaces_the_fact(self):
        self.reply["state"]["victoryText"] = "Claimed!"
        fact = self.record["facts"].pop()
        gap = self.evaluate("insufficient")
        self.assertEqual("insufficient", gap["stages"]["effect"])
        self.assertEqual("occurred", gap["stages"]["feedback"])
        self.assertEqual("occurred", gap["stages"]["presented"])
        self.record["facts"].append(dict(fact, after=0))
        refused = self.evaluate("not_occurred")
        self.assertEqual("occurred", refused["stages"]["accepted"])
        self.assertEqual("not_occurred", refused["stages"]["effect"])
        self.assertEqual("false_success", refused["reason"])
        self.record["facts"][0]["after"] = 2
        self.evaluate("not_occurred")

    def test_click_can_be_rejected_and_label_is_not_motion(self):
        obs, req, events = scenario("Starport")
        record = events["rows"][0]["state"]["outcome"]
        record["caption"] = "降落"
        record["facts"][0]["after"] = "grounded"
        self.evaluate("not_occurred", obs=obs, request=req, evidence=events)
        reject(events)
        report = self.evaluate("not_occurred", obs=obs, request=req, evidence=events)
        self.assertEqual("occurred", report["stages"]["action"])
        self.assertEqual("not_occurred", report["stages"]["accepted"])
        self.assertEqual("not_occurred", report["stages"]["request"])

    def test_bad_request_identity_or_false_receipt(self):
        for key, value in (("seq", 13), ("seq", True), ("command", "other"), ("protocol", 1),
                           ("mountGeneration", 4), ("generation", 3), ("runtimeId", 90),
                           ("contentRevision", "e" * 64), ("session", "0" * 32), ("buildId", "c" * 64)):
            with self.subTest(key=key):
                self.evaluate("insufficient", evidence=dict(self.ev, rows=[dict(self.reply, **{key: value})]))
        for key in ("sdkId", "sourceRevision"):
            self.evaluate("insufficient", obs=dict(self.obs, **{key: "5" * 64}))
        for key, value in (("readback", "pending"), ("present", 0), ("file", None), ("redrawn", True)):
            changed = dict(self.reply, receipt=dict(self.reply["receipt"], **{key: value}))
            self.evaluate("insufficient", evidence=dict(self.ev, rows=[changed]))

    def test_stale_or_ambiguous_press(self):
        for key, value in (("capture", 19), ("pointer", 2), ("surfaceGeneration", 5),
                           ("controlGeneration", 9), ("objectGeneration", 7), ("world", "other"),
                           ("load", "new"), ("instance", "i2"), ("point", [0, 0]),
                           ("frame", 12), ("submission", 1), ("present", 1)):
            with self.subTest(key=key):
                changed = deepcopy(self.ev)
                changed["rows"][0]["state"]["outcome"]["events"][1][key] = value
                self.evaluate("insufficient", evidence=changed)
        self.obs["frames"][1]["draws"].append(dict(self.obs["frames"][1]["draws"][0], input="block"))
        self.evaluate("insufficient")

    def test_missing_presentation_is_not_a_hit(self):
        self.evaluate("insufficient", obs=dict(self.obs, frames=[]))
        self.evaluate("insufficient", obs=dict(self.obs, host=dict(self.obs["host"], presentation="cpu")))
        self.evaluate("insufficient", request=dict(self.req, viewport="second"))
        for index in range(3):
            obs = deepcopy(self.obs)
            obs["frames"][index]["presented"] = False
            self.evaluate("insufficient", obs=obs)
        self.obs["frames"].append(deepcopy(self.obs["frames"][0]))
        self.evaluate("insufficient")

    def test_wrong_chain_and_fact_must_stop(self):
        for index, changes in ((2, dict(release=1)), (3, dict(accepted=1)), (3, dict(action=0)),
                               (3, dict(accepted=False)), (4, dict(decision=0)), (4, dict(deadline=13)),
                               (5, dict(requestId="else")), (5, dict(subject="other")),
                               (5, dict(id=84)), (5, dict(tick=8)), (6, dict(result=0)),
                               (6, dict(present=91))):
            with self.subTest(index=index, changes=changes):
                evidence = deepcopy(self.ev)
                evidence["rows"][0]["state"]["outcome"]["events"][index].update(changes)
                self.evaluate("insufficient", evidence=evidence)
        for changes in (dict(subject="other"), dict(measure="label"), dict(requestId="old"),
                        dict(after=True), dict(versionAfter=3), dict(before=1)):
            evidence = deepcopy(self.ev)
            evidence["rows"][0]["state"]["outcome"]["facts"][0].update(changes)
            self.evaluate("insufficient", evidence=evidence)
        self.record["facts"] *= 2
        self.evaluate("insufficient")

    def test_no_feedback_keeps_business_proof(self):
        self.record["events"].pop()
        report = self.evaluate("insufficient")
        self.assertEqual("occurred", report["stages"]["effect"])
        self.assertEqual("insufficient", report["stages"]["feedback"])

    def test_feedback_without_display_keeps_the_event_only(self):
        self.obs["frames"][-1]["presented"] = False
        stages = self.evaluate("insufficient")["stages"]
        self.assertEqual("occurred", stages["submitted"])
        self.assertEqual("occurred", stages["readback"])
        self.assertEqual("occurred", stages["effect"])
        self.assertEqual("occurred", stages["feedback"])
        self.assertEqual("insufficient", stages["presented"])

    def test_cached_replies_do_not_own_mutable_client_state(self):
        first = self.evaluate("occurred")
        first["original"]["tags"].clear()
        first["input"]["edges"][0]["point"][0] = -1
        self.ev["rows"].extend([dict(deepcopy(self.reply), op=op) for op in ("submit", "execute", "query")])
        again = self.evaluate("occurred")
        self.assertEqual(first["receiptDigest"], again["receiptDigest"])
        self.assertEqual([33], again["original"]["tags"])

    def test_history_reconnect_requires_same_identity_and_command(self):
        for changed in ({"session": "f" * 32}, {"seq": 13}, {"command": "other"}):
            query = dict(deepcopy(self.reply), op="query", **changed)
            rows = [self.reply, {"event": "disconnect"}, query]
            self.evaluate("insufficient", evidence=dict(self.ev, rows=rows))
        evicted = dict(self.reply, op="query", result="expired", reason="history", phase="idle",
                       execution="none", command=None, state=None, receipt=None, business="unknown")
        report = self.evaluate("insufficient", evidence=dict(self.ev, rows=[evicted]))
        self.assertEqual("history_expired", report["reason"])
        self.assertNotIn("lookup", report)

    def test_explicit_cancellation_vs_unknown(self):
        cancelled = dict(self.reply, op="query", phase="cancelled", execution="none", reason="disconnected",
                         receipt=None, state=None, business="unknown")
        self.evaluate("not_occurred", evidence=dict(self.ev, rows=[cancelled]))
        for row in (dict(cancelled, result="failed", execution="unknown", phase="unknown"),
                    dict(cancelled, execution="unknown", phase="running"),
                    dict(cancelled, phase="queued")):
            self.evaluate("insufficient", evidence=dict(self.ev, rows=[row]))

    def test_disconnect_and_deadline_only_query_the_original(self):
        for event in ("disconnect", "timeout"):
            rows = [self.reply, dict(event=event)]
            report = self.evaluate("insufficient", evidence=dict(self.ev, rows=rows))
            self.assertEqual(12, report["lookup"]["seq"])
            self.assertEqual(self.obs["session"], report["lookup"]["session"])
            self.evaluate("insufficient", evidence=dict(self.ev, rows=[*rows, self.reply]))
            self.evaluate("occurred", evidence=dict(self.ev, rows=[*rows, dict(self.reply, op="query")]))
        self.evaluate("insufficient", evidence=dict(self.ev, rows=[]))

    def test_history_limit_and_payload_immutability(self):
        self.evaluate("occurred", evidence=dict(self.ev, latestSeq=43))
        self.evaluate("insufficient", evidence=dict(self.ev, latestSeq=44))
        other = deepcopy(self.reply)
        other["state"]["outcome"]["facts"][0]["after"] = 2
        self.ev["rows"].append(other)
        self.assertEqual("receipt_changed", self.evaluate("insufficient")["reason"])

    def test_supplement_preserves_failure_and_state(self):
        obs, req, events = scenario("Starfall", failed=True)
        failed = self.evaluate("insufficient", obs=obs, request=req, evidence=events)
        self.assertTrue(failed["captureEligible"])
        self.assertEqual("occurred", failed["stages"]["effect"])
        self.assertEqual("not_occurred", failed["stages"]["readback"])
        supplement(obs, events)
        fixed = self.evaluate("occurred", obs=obs, request=req, evidence=events)
        self.assertEqual(failed["original"], fixed["original"])
        self.assertEqual(failed["receiptDigest"], fixed["receiptDigest"])
        self.assertEqual("available", fixed["supplement"]["readback"])
        self.assertFalse(fixed["captureEligible"])
        events["rows"].append(dict(deepcopy(events["rows"][-1]), op="query"))
        self.assertEqual(fixed, self.evaluate("occurred", obs=obs, request=req, evidence=events))
        events["rows"][-1]["capture"]["records"] += 1
        self.evaluate("insufficient", obs=obs, request=req, evidence=events)

    def test_supplement_requires_current_frame_control_and_capability(self):
        for case in ("stale", "no_control", "faulted", "unsupported", "original_ok"):
            obs, req, events = scenario("Starport", failed=case != "original_ok")
            supplement(obs, events)
            if case == "stale":
                obs["frames"].append(dict(obs["frames"][-1], frame=11, submission=21, presented=False))
            if case == "no_control":
                events["rows"][-1]["role"] = "read"
            if case == "faulted":
                events["faulted"] = True
            if case == "unsupported":
                events["supportsCapture"] = False
            self.evaluate("insufficient", obs=obs, request=req, evidence=events)

    def test_redraw_cannot_hide_state_change_or_first_read_only_capture(self):
        obs, req, events = scenario("Starfall", failed=True)
        supplement(obs, events)
        queried = dict(deepcopy(events["rows"][-1]), op="query", role="read")
        self.evaluate("insufficient", obs=obs, request=req, evidence=dict(events, rows=[queried]))
        events["rows"][-1]["state"]["outcome"]["facts"][0]["versionAfter"] += 1
        refusal = self.evaluate("insufficient", obs=obs, request=req, evidence=events)
        self.assertEqual("receipt_changed", refusal["reason"])

    def test_budget_caps_and_no_authority_in_request(self):
        for values in (dict(maxBytes=40), dict(maxEvents=8)):
            self.evaluate("insufficient", request=dict(self.req, **values))
        for values in (dict(maxBytes=0), dict(maxEvents=True), dict(approved=True),
                       dict(seq=True), dict(seq=2**53), dict(command="")):
            with self.assertRaises(ValueError):
                trace(self.obs, dict(self.req, **values), self.ev)
