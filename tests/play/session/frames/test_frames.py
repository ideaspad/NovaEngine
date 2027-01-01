"""Synthetic window records for PLTRACE-03. No player input, GPU or ledger is emulated."""
from base64 import b64encode
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
from struct import pack
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools/qa_cli"))
import agent_frames as frames
from agent_outcome import trace
from agent_pick import select
from agent_protocol import ProtocolError


QUERY = dict(seq=8, command="toggle", viewport="main")
POINT = dict(viewport="main", point=[15, 20], frame=80, submission=85)


def sample(*, dropped=False, disconnected=False, rejected=False):
    versions = dict(sdkId="1" * 64, buildId="2" * 64, contentRevision="3" * 64, sourceRevision="4" * 64)
    host = dict(assembly="Demo.dll", kind="managed", presentation="device", sha256="5" * 64,
                moduleSha256="6" * 64, manifestSha256=versions["buildId"], baselineSha256="7" * 64,
                imagePins=[f"{i+1:064x}" for i in range(16)])
    project = dict(**versions, desktop=dict(host=deepcopy(host), application="demo", version="A"))
    identity = dict(session="b" * 32, runtimeId=715, generation=1, mountGeneration=2,
                    buildId=versions["buildId"], contentRevision=versions["contentRevision"])
    start = dict(ok=True, pid=715, session=identity["session"], host=host, discovery=versions, identity=identity,
                 application="demo", version="A", profile="preview",
                 logicalWidth=300, logicalHeight=400, width=150, height=200, divisor=2, phaseX=1, phaseY=0)

    address = dict(rootGuid="f" * 16, placements=["18"], node="9", component="11", typeGuid="b" * 16,
                   stableId="2", field="size")
    source = dict(address=address, layers=[dict(layer="field", value=64)],
                  runtime=64, dynamic=False, runtimeOverride=False)
    target = dict(id="control", action="toggle", generation=3, x=5, y=10, width=20, height=30, source=source)
    result = 0 if rejected else 1
    decision = dict(target="control", action="toggle", accepted=not rejected, reason="rejected" if rejected else "ok",
                    measure="enabled", request="req-1", before=0, after=result, feedback=True)

    def frame(n, button=None):
        words = [0] * 6 + [0xffffffff, 19, 0, 0]
        moment = dict(frame=n+2, device=72, epoch=7, completion=n+5, drawCalls=1, records=1, submitted=1,
                      readback=1, presented=1)
        final = button == "up"
        edge = dict(kind=2 if button == "down" else 3, x=15, y=20, code=1, hasPosition=True, injected=False)
        observation = dict(world=1, load=2, state=dict(revision=versions["contentRevision"],
                           measures=dict(enabled=result if final else 0)),
                           targets=[] if final else [deepcopy(target)], decision=decision if final else None)
        return dict(ok=True, number=n, session=identity["session"], frame=n, observation=observation,
                    contentRevision=versions["contentRevision"],
                    receipt=dict(moment, readback=int(not (dropped and final))), gpu=moment,
                    rows=words, history=[], latestSeq=8 if final else 7, cancelCount=0, imagePins=host["imagePins"][:],
                    edges=[edge] if button else [], held=button == "down", elapsed=483, clock=483 * n,
                    clientMouse=[button, 7, 10] if button else None, mouse=[button, 15, 20] if button else None,
                    supportsCapture=True, faulted=False)

    steps = [frame(80), frame(81, "down"), frame(82, "up")]
    receipt = dict(frame=82, submission=87, present=87, session=identity["session"], id=715,
                   drawSha256=sha256(pack("<10I", *steps[-1]["rows"])).hexdigest(),
                   runtimeGeneration=1, mount=2, build=versions["buildId"], revision=versions["contentRevision"],
                   applicationBuild=host["moduleSha256"], gameFrames=82, version=0, records=1, tags=[19],
                   width=300, height=400, device=72, target=1, targetGeneration=2, viewport=1, epoch=7, value=87,
                   redrawn=False, readback="failed" if dropped else "available", reason="capacity" if dropped else None,
                   file=None if dropped else "82.rgba", sha256=None if dropped else "e" * 64)
    submitted = dict(protocol=2, **identity, role="control", seq=8, op="submit",
                     phase="queued", execution="none", result="ok", reason="none", command="toggle",
                     business="unknown", state=None, receipt=None, capture=None)
    running = dict(submitted, op="execute", phase="running", execution="unknown")
    done = dict(running, phase="done", execution="applied", business="known",
                state=deepcopy(steps[-1]["observation"]), receipt=receipt)
    steps[-1]["history"] = [submitted, running, {"event": "disconnect"} if disconnected else deepcopy(done)]
    witness = b'{"enabled":1}'
    fact = dict(seq=8, session=identity["session"], frame=82, through=82, requestId="req-1",
                measure="enabled", before=0, after=1, target=1, feedback=True,
                document64=b64encode(witness).decode("ascii"), sha256=sha256(witness).hexdigest())
    return project, dict(start=start, frames=steps, queries=[], facts=[] if rejected else [fact]), done


def query(clip, done, *, supplement=False):
    reply = deepcopy(done)
    reply["op"] = "capture" if supplement else "query"
    if supplement:
        reply["capture"] = dict(reply["receipt"], present=88, value=88, readback="available",
                                redrawn=True, reason=None, file="82.rgba", sha256="9" * 64)
    clip["queries"].append(dict(op=reply["op"], seq=8, after=82, latestSeq=8, reply=reply, session=done["session"]))


def fixture_pin(original):
    """Model a separate producer of known synthetic facts before testing a clip."""
    return frames.witness_digest(original["start"], original["frames"], original["facts"][0])


def extend(original):
    later = deepcopy(original["frames"][-1])
    n = later["number"] + 1
    later.update(number=n, frame=n, clock=n * 483, history=[], mouse=None, clientMouse=None, edges=[])
    later["receipt"].update(frame=n+2, completion=n+6, readback=1)
    later["gpu"] = dict(later["receipt"])
    later["observation"]["decision"] = None
    original["frames"].append(later)
    return later


# Deliberately independent of the clip passed to evaluate(), including when
# callers remove, edit or replace any fields in that clip.
STANDARD_PIN = fixture_pin(sample()[1])
LOST_PIN = fixture_pin(sample(dropped=True, disconnected=True)[1])


class ApplicationFrames(unittest.TestCase):
    def evaluate(self, project, clip, expected="occurred", request=QUERY, *, pin=STANDARD_PIN):
        snapshot = deepcopy((project, clip, request))
        obs, evidence, req = frames.convert(project, clip, request, witness_pin=pin)
        result = trace(obs, req, evidence)
        self.assertEqual(result["status"], expected, result)
        self.assertFalse(result["replay"])
        self.assertEqual(snapshot, (project, clip, request))
        return result

    def test_interaction_snapshot_hides_unrelated_history(self):
        project, clip, _ = sample()
        submitted = frames.slice_capture(clip, 80, 80)
        obs = frames.observe(project, submitted)
        selection = select(obs, POINT)
        self.assertEqual(selection["address"]["placements"], ["18"])
        self.assertEqual(selection["status"], "selected")
        self.assertFalse(selection["writesAuthorized"])
        self.assertFalse(select(obs, dict(POINT, point=[25, 20]))["hitStack"])
        self.assertEqual(frames.observe(project, clip)["instances"], [])

    def test_hit_uses_layout_before_each_edge(self):
        project, clip, done = sample()
        result = self.evaluate(project, clip)
        self.assertEqual([80, 81], [edge["frame"] for edge in result["input"]["edges"]])
        self.assertEqual(result["business"]["after"], 1)
        query(clip, done)
        self.assertEqual(result, self.evaluate(project, clip))
        self.assertEqual(self.evaluate(project, clip, "insufficient", dict(QUERY, viewport="other"))["reason"],
                         "wrong_viewport")

    def test_one_tick_click_or_split_gesture(self):
        project, clip, _ = sample()
        _, down, up = clip["frames"]
        up["edges"].insert(0, down.pop("edges")[0])
        down.update(edges=[], held=False, mouse=None, clientMouse=None)
        up.update(mouse=["click", 15, 20], clientMouse=["click", 7, 10])
        result = self.evaluate(project, deepcopy(clip), pin=fixture_pin(clip))
        self.assertEqual([81, 81], [edge["frame"] for edge in result["input"]["edges"]])

    def test_independent_failure_or_unknown(self):
        project, clip, _ = sample()
        fact = clip["facts"].pop()
        missing = self.evaluate(project, clip, "insufficient", pin=None)
        self.assertEqual(missing["stages"]["feedback"], "occurred")
        self.assertEqual(missing["stages"]["effect"], "insufficient")
        clip["facts"] = [dict(fact, after=0)]
        disputed = self.evaluate(project, deepcopy(clip), "not_occurred", pin=fixture_pin(clip))
        self.assertEqual(disputed["reason"], "false_success")
        clip["facts"] = [dict(fact, feedback=False)]
        hidden = self.evaluate(project, deepcopy(clip), "insufficient", pin=fixture_pin(clip))
        self.assertEqual(hidden["reason"], "missing_feedback")
        project, clip, _ = sample(rejected=True)
        self.assertEqual(self.evaluate(project, clip, "not_occurred", pin=None)["reason"], "game_rejected")
        clip["facts"] = [fact]
        with self.assertRaisesRegex(frames.Gap, "contradictory_rejection"):
            frames.convert(project, clip, QUERY)

    def test_disconnect_recovery_and_redraw_keep_original_receipt(self):
        project, clip, done = sample(dropped=True, disconnected=True)
        missing = self.evaluate(project, clip, "insufficient", pin=LOST_PIN)
        self.assertEqual(missing["lookup"]["op"], "query")
        self.assertEqual(missing["lookup"]["seq"], 8)
        query(clip, done)
        recovered = self.evaluate(project, clip, "insufficient", pin=LOST_PIN)
        self.assertTrue(recovered["captureEligible"])
        query(clip, done, supplement=True)
        fixed = self.evaluate(project, clip, pin=LOST_PIN)
        self.assertEqual(fixed["receiptDigest"], recovered["receiptDigest"])
        self.assertEqual(fixed["original"], recovered["original"])
        self.assertEqual(fixed["supplement"]["present"], 88)
        self.assertEqual(len(frames.slice_capture(clip, 80, 81)["queries"]), 0)
        self.assertEqual(len(frames.slice_capture(clip, 80, 82)["queries"]), 2)

    def test_frozen_decision_not_torn_between_steps_or_queries(self):
        for key, value in (("applicationBuild", "7" * 64), ("tags", [23]), ("device", 88), ("submission", 90),
                           ("sha256", "a" * 64)):
            project, clip, done = sample()
            query(clip, done)
            clip["queries"][0]["reply"]["receipt"][key] = value
            with self.subTest(key=key), self.assertRaises(frames.Gap):
                frames.convert(project, clip, QUERY)
        project, clip, _ = sample()
        clip["frames"][2]["history"][-1]["state"]["decision"]["reason"] = "unexpected"
        with self.assertRaisesRegex(frames.Gap, "decision_changed"):
            frames.convert(project, clip, QUERY)

    def test_handled_wrong_input(self):
        for path, value in ((("session",), "a" * 32), (("cancelCount",), 1), (("edges", 0, "kind"), 3),
                            (("edges", 0, "injected"), True), (("clientMouse", 1), 8), (("held",), False),
                            (("receipt", "presented"), 0), (("gpu", "completion"), 10),
                            (("imagePins", 0), "f" * 64), (("observation", "state", "revision"), "a" * 64)):
            project, clip, _ = sample()
            row = clip["frames"][1]
            for key in path[:-1]:
                row = row[key]
            row[path[-1]] = value
            with self.subTest(path=path), self.assertRaises(frames.Gap):
                frames.convert(project, clip, QUERY)

    def test_changed_target_and_covered_release(self):
        for what in ("generation", "covered"):
            project, clip, _ = sample()
            targets = clip["frames"][1]["observation"]["targets"]
            if what == "generation":
                targets[0]["generation"] += 1
            else:
                targets.append(dict(targets[0], id="cover", source=None))
            with self.subTest(what=what):
                self.evaluate(project, clip, "insufficient")

    def test_wrong_host_and_version_refused(self):
        for field in ("sha256", "manifestSha256", "moduleSha256", "baselineSha256", "assembly"):
            project, clip, _ = sample()
            clip["start"]["host"][field] = "c" * 64
            with self.subTest(field=field), self.assertRaisesRegex(ProtocolError, "host_mismatch"):
                frames.convert(project, clip, QUERY)
        project, clip, _ = sample()
        clip["start"]["discovery"]["sourceRevision"] = "0" * 64
        with self.assertRaisesRegex(ProtocolError, "version_mismatch"):
            frames.observe(project, clip)

    def test_requires_origin_edition_profile_and_capture_context(self):
        for key, value, error in (("application", "another", "application_mismatch"),
                                  ("version", "future", "application_mismatch"),
                                  ("profile", "pack", "application_mismatch"),
                                  ("logicalHeight", 403, "invalid_viewport"),
                                  ("discovery", None, "missing_discovery")):
            project, clip, _ = sample()
            clip["start"][key] = value
            with self.subTest(key=key), self.assertRaisesRegex(ProtocolError, error):
                frames.bind(project, clip)

    def test_tags_alone_do_not_identify_a_frame(self):
        project, clip, _ = sample()
        # Same tag, changed placement.
        clip["frames"][-1]["rows"][2] = 0x40300000
        with self.assertRaisesRegex(frames.Gap, "receipt_mismatch"):
            frames.convert(project, clip, QUERY)
        project, clip, done = sample(dropped=True)
        query(clip, done, supplement=True)
        clip["queries"][0]["reply"]["capture"]["drawSha256"] = "2" * 64
        with self.assertRaisesRegex(frames.Gap, "capture_changed"):
            frames.convert(project, clip, QUERY)

    def test_same_rectangle_changed_placement_is_stale(self):
        project, clip, _ = sample()
        clip["frames"][1]["observation"]["targets"][0]["source"]["address"]["placements"] = ["17"]
        with self.assertRaisesRegex(frames.Gap, "source_changed"):
            frames.convert(project, clip, QUERY)

    def test_omitted_unreadable_and_changed_witness_bytes(self):
        for data, reason in ((None, "missing_document"), ("%%%=", "invalid_document"),
                             ("", "invalid_document"), ("YQ==", "document_mismatch"),
                             ("Z" * (4 * ((256 * 1024 + 2) // 3)), "invalid_document")):
            project, clip, _ = sample()
            clip["facts"][0]["document64"] = data
            with self.subTest(reason=reason), self.assertRaisesRegex(frames.Gap, reason):
                frames.convert(project, clip, QUERY)
        project, clip, _ = sample()
        witness = b"X" * (256 * 1024)
        clip["facts"][0].update(document64=b64encode(witness).decode(), sha256=sha256(witness).hexdigest())
        self.evaluate(project, deepcopy(clip), pin=fixture_pin(clip))

    def test_pin_must_come_from_outside_the_clip(self):
        project, clip, _ = sample()
        clip.update(witnessPin=STANDARD_PIN, witness_pin=STANDARD_PIN)
        with self.assertRaisesRegex(frames.Gap, "^witness_pin_required$"):
            frames.convert(project, clip, QUERY)
        for pin in ("", "0" * 64, True, 1, [STANDARD_PIN], STANDARD_PIN.upper(),
                    clip["facts"][0]["sha256"], LOST_PIN):
            with self.subTest(pin=pin), self.assertRaisesRegex(frames.Gap, "^witness_mismatch$"):
                frames.convert(project, clip, QUERY, witness_pin=pin)
        self.evaluate(project, clip)

    def test_replacing_both_document_and_hash_cannot_keep_credit(self):
        project, clip, _ = sample()
        other = b'{"enabled":0}'
        clip["facts"][0].update(document64=b64encode(other).decode("ascii"), sha256=sha256(other).hexdigest())
        with self.assertRaisesRegex(frames.Gap, "^witness_mismatch$"):
            frames.convert(project, clip, QUERY, witness_pin=STANDARD_PIN)
        clip["facts"][0]["document64"] = "YQ=="
        with self.assertRaisesRegex(frames.Gap, "^document_mismatch$"):
            frames.convert(project, clip, QUERY, witness_pin=STANDARD_PIN)

    def test_truncating_the_recording_cannot_shorten_the_observation_period(self):
        project, raw, _ = sample()
        extend(raw)["observation"]["state"]["progress"] = 0.5
        extend(raw)["observation"]["state"]["progress"] = 1
        raw["facts"][0]["through"] = 84
        for _ in range(65):
            extend(raw)
        pin = fixture_pin(raw)
        full = frames.slice_capture(raw, 80, 84)
        self.evaluate(project, full, pin=pin)
        short = frames.slice_capture(raw, 80, 82)
        short["facts"][0]["through"] = 82
        with self.assertRaisesRegex(frames.Gap, "^witness_mismatch$"):
            frames.convert(project, short, QUERY, witness_pin=pin)
        for i in (2, 3, 4):
            changed = deepcopy(full)
            changed["frames"][i]["observation"]["state"]["progress"] = -1
            if i == 2:
                changed["frames"][i]["history"][-1]["state"] = deepcopy(changed["frames"][i]["observation"])
            with self.subTest(index=i), self.assertRaisesRegex(frames.Gap, "^witness_mismatch$"):
                frames.convert(project, changed, QUERY, witness_pin=pin)

    def test_header_command_and_each_fact_claim_are_bound(self):
        _, original, _ = sample()
        for key, value in (("seq", 9), ("session", "d" * 32), ("frame", 81), ("through", 83),
                           ("requestId", "other"), ("measure", "another"), ("before", 3), ("after", 2),
                           ("target", 0), ("feedback", False), ("sha256", "e" * 64)):
            replacement = deepcopy(original)
            replacement["facts"][0][key] = value
            with self.subTest(key=key):
                try:
                    changed_pin = fixture_pin(replacement)
                except frames.Gap:
                    continue
                self.assertNotEqual(changed_pin, STANDARD_PIN)
        replaced = deepcopy(original)
        replaced["frames"][2]["history"][0]["command"] = "another"
        self.assertNotEqual(fixture_pin(replaced), STANDARD_PIN)
        replaced = deepcopy(original)
        replaced["start"]["discovery"]["sourceRevision"] = "e" * 64
        self.assertNotEqual(fixture_pin(replaced), STANDARD_PIN)
        replaced = deepcopy(original)
        del replaced["facts"][0]["document64"]
        self.assertEqual(fixture_pin(replaced), STANDARD_PIN)

    def test_witness_rejects_ambiguous_types_and_duplicate_frames(self):
        for field, value in (("seq", 8.0), ("frame", "82"), ("through", 82.0), ("before", False),
                             ("after", True), ("target", 1.0), ("feedback", 1), ("requestId", []),
                             ("measure", True), ("sha256", 3), ("session", None), ("witnessPin", "x")):
            _, raw, _ = sample()
            raw["facts"][0][field] = value
            with self.subTest(field=field), self.assertRaisesRegex(frames.Gap, "^unrelated_fact$"):
                fixture_pin(raw)
        _, raw, _ = sample()
        raw["frames"].append(deepcopy(raw["frames"][-1]))
        with self.assertRaisesRegex(frames.Gap, "^invalid_witness_frames$"):
            fixture_pin(raw)
        raw["frames"].pop()
        raw["frames"][-1]["history"][0]["seq"] = 8.0
        with self.assertRaisesRegex(frames.Gap, "^invalid_witness_command$"):
            fixture_pin(raw)

    def test_reattach_new_process_and_read_only_cannot_recapture(self):
        project, clip, done = sample(dropped=True)
        query(clip, done)
        clip["queries"][0]["session"] = "a" * 32
        with self.assertRaisesRegex(frames.Gap, "query_mismatch"):
            frames.convert(project, clip, QUERY)
        project, clip, done = sample(dropped=True)
        clip["frames"][-1].update(supportsCapture=False, history=[dict(done, role="read", op="query")])
        read_pin = fixture_pin(clip)
        unknown = self.evaluate(project, clip, "insufficient", pin=read_pin)
        self.assertFalse(unknown["captureEligible"])
        query(clip, done, supplement=True)
        clip["queries"][0]["reply"]["role"] = "read"
        self.assertEqual(self.evaluate(project, clip, "insufficient", pin=read_pin)["reason"], "control_required")
        project, clip, done = sample(dropped=True)
        clip["frames"][-1]["supportsCapture"] = False
        disabled_pin = fixture_pin(clip)
        query(clip, done, supplement=True)
        self.assertEqual(self.evaluate(project, clip, "insufficient", pin=disabled_pin)["reason"],
                         "capture_unavailable")

    def test_unrelated_fact_or_duplicated_receipts(self):
        for field, value in (("requestId", "other"), ("measure", "answer"), ("session", "d" * 32),
                             ("through", 83), ("before", 1), ("after", True), ("sha256", "f")):
            project, clip, _ = sample()
            clip["facts"][0][field] = value
            with self.subTest(field=field), self.assertRaises(frames.Gap):
                frames.convert(project, clip, QUERY)
        project, clip, _ = sample()
        clip["facts"] *= 2
        with self.assertRaisesRegex(frames.Gap, "ambiguous_fact"):
            frames.convert(project, clip, QUERY)

    def test_delayed_witness_only_same_measure_and_original_capture(self):
        project, clip, _ = sample(dropped=True)
        later = extend(clip)
        clip["facts"][0]["through"] = 83
        failed = self.evaluate(project, deepcopy(clip), "insufficient", pin=fixture_pin(clip))
        self.assertEqual(failed["reason"], "readback_failed")
        self.assertFalse(failed["captureEligible"])
        later["observation"]["state"]["measures"]["enabled"] = 0
        with self.assertRaisesRegex(frames.Gap, "result_superseded"):
            frames.convert(project, clip, QUERY)

    def test_first_supplement_must_be_current_but_cached_result_can_be_read(self):
        project, clip, done = sample(dropped=True)
        original = fixture_pin(clip)
        query(clip, done, supplement=True)
        updated = self.evaluate(project, clip, pin=original)
        extend(clip)
        cached = deepcopy(clip["queries"][0])
        cached.update(op="query", after=83)
        cached["reply"]["op"] = "query"
        clip["queries"].append(cached)
        self.assertEqual(self.evaluate(project, clip, pin=original), updated)
        clip["queries"][0]["after"] = 83
        with self.assertRaisesRegex(frames.Gap, "capture_expired"):
            frames.convert(project, clip, QUERY)

    def test_limits_and_history_expiry(self):
        project, clip, _ = sample()
        with self.assertRaisesRegex(ProtocolError, "invalid_frame_range"):
            frames.slice_capture(clip, 1, 65)
        with self.assertRaisesRegex(ProtocolError, "missing_frame"):
            frames.slice_capture(clip, 79, 81)
        missing = self.evaluate(project, clip, "insufficient", dict(QUERY, maxEvents=2))
        self.assertEqual(missing["reason"], "event_limit")
        for frame in clip["frames"]:
            frame["latestSeq"] += 32
        self.assertEqual(self.evaluate(project, clip, "insufficient")["reason"], "history_expired")
