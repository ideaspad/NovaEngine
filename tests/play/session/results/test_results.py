"""Offline regression tests. No new presentation, app launch or real account required."""
import base64
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import struct
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import proofs
import recordings
import traces


def digest(value):
    return sha256(value).hexdigest()


class LocalFiles(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.area = Path(folder.name)

    def test_sealed_route_and_reference(self):
        freeze = proofs.load_helper("reference", recordings.PLAY / "flow/oracle/freeze.py")
        doc = self.area / "expected.json"
        doc.write_bytes(freeze.encoded())
        reference = recordings.oracle(doc)
        plan = reference["starfall"]["plans"][recordings.ROUTE]
        self.assertEqual((plan["result"]["gems"], plan["awardA"]), (6, 1))
        self.assertEqual([row["step"] for row in plan["crossings"]], list(range(200, 2301, 300)))
        doc.write_bytes(doc.read_bytes() + b"\n")
        with self.assertRaisesRegex(ValueError, "Wrong independent reference"):
            recordings.oracle(doc)

    def test_star_timing_starts_at_creation(self):
        class InputClock:
            def __init__(self):
                self.elapsed = 0
                self.frames = {}
                self.calls = []

            def frame(self, name, elapsed=0, **kwargs):
                self.elapsed += elapsed
                self.frames[name] = self.elapsed
                ticks = self.elapsed // 10_000_000
                state = dict(ticks=ticks, gems=6, screen="Won" if ticks >= 2500 else "Playing")
                return dict(observation=dict(state=state), latestSeq=1)

            def tap(self, name, *args, **kwargs):
                return self.frame(name + "-down"), self.frame(name)

            def query(self, seq):
                self.calls.append(("query", seq))

            def supplement(self, seq):
                self.calls.append(("capture", seq))

        clock = InputClock()
        freeze = proofs.load_helper("reference", recordings.PLAY / "flow/oracle/freeze.py")
        with patch.object(recordings, "snapshots"):
            recordings.play_badge(clock, freeze.freeze()["starfall"]["plans"][recordings.ROUTE])
        stamps = clock.frames
        self.assertEqual(stamps["claim"], 25_010_000_000)
        self.assertEqual([stamps[f"burst-{i}"] - stamps["claim"] for i in range(1, 5)],
                         [125_000_000, 250_000_000, 375_000_000, 501_000_000])
        self.assertEqual(clock.calls, [("query", 1), ("capture", 1)] * 2 + [("query", 1)])

    def test_verify_and_recheck_never_repair_changed_evidence(self):
        entry = proofs.load_helper("runner", recordings.HERE / "run.py")
        raw = self.area / "recordings"
        original = raw / "session" / "frame.json"
        recordings.document(original, {"version": 1})
        inventory = recordings.inventory(raw)
        recorded = recordings.document(self.area / "recorded.json", inventory)
        report = recordings.document(self.area / "report.json",
                                     dict(queries={}, sessions={}, ok=True, case="all", recordings=inventory))
        original.write_bytes(b"changed")
        for verify, recheck, pin in ((self.area, None, report), (None, self.area, recorded)):
            args = SimpleNamespace(verify=verify, recheck=recheck, pin=pin, oracle=None, case="all", recordings=None)
            with patch.object(entry, "validate"), patch.object(entry, "oracle"), patch.object(entry, "record") as live:
                with self.assertRaisesRegex(ValueError, "Raw evidence changed"):
                    entry.execute(args)
                live.assert_not_called()
        self.assertEqual(original.read_bytes(), b"changed")

    def test_verify_checks_original_responses(self):
        entry = proofs.load_helper("runner", recordings.HERE / "run.py")
        query = {}
        for key in ("capture", "request", "response"):
            query[key + "Pin"] = recordings.document(self.area / "query" / (key + ".json"), {"kind": key})
        report = dict(queries={"query": query}, sessions={})
        entry.check_outputs(self.area, report)
        (self.area / "query" / "response.json").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "Changed query evidence"):
            entry.check_outputs(self.area, report)

    def test_distinguish_ledger_from_client_and_claim_counts(self):
        codec = proofs.load_helper("badge_codec", recordings.PLAY / "flow/badge/replay.py")
        request = "b" * 32
        ticket = dict(requestId=request, won=True, crystals=6, minimum=6, state="claimed")
        data = dict(balance=1, requests=[ticket])
        records = {k: codec.encode(k, data if k == "ledger" else ticket) for k in codec.KINDS}
        codec.stage(self.area, records)
        badge = self.area / "badge"
        result = proofs.ledger(badge, request)
        self.assertEqual(result, {k: digest(v) for k, v in records.items()})
        with self.assertRaises(ValueError):
            proofs.ledger(badge, "a" * 32)
        for kind, obj in (("ledger", dict(balance=1, requests=[ticket, ticket])),
                          ("ledger", dict(balance=0, requests=[ticket])),
                          ("progress", dict(ticket, crystals=7)), ("credential", dict(ticket, minimum=5))):
            with self.subTest(kind=kind, obj=obj):
                path = badge / codec.KINDS[kind]
                path.write_bytes(codec.encode(kind, obj))
                with self.assertRaises(ValueError):
                    proofs.ledger(badge, request)
                path.write_bytes(records[kind])
        (badge / codec.KINDS["ledger"]).write_bytes(records["ledger"] + b" ")
        with self.assertRaises(ValueError):
            proofs.ledger(badge, request)

    def test_client_checks_pixels_as_well_as_digest(self):
        rgba = bytes(range(64))
        (self.area / "output").mkdir()
        (self.area / "output" / "frame.rgba").write_bytes(rgba)
        rgb = b"".join(rgba[i:i + 3] for i in (0, 8, 32, 40))
        ppm = b"P6\n2 2\n255\n" + rgb
        row = dict(name="shot", filename="frame.rgba", file="screen.ppm", screen=digest(ppm), sha256=digest(rgba))
        screen = self.area / row["file"]
        screen.write_bytes(ppm)
        image = proofs.Image(self.area, row, (4, 4))
        image.match(self.area, row, divisor=2)
        screen.write_bytes(ppm[:-1] + b"\xff")
        with self.assertRaisesRegex(ValueError, "Client pixels changed"):
            image.match(self.area, row, divisor=2)
        row["screen"] = digest(screen.read_bytes())
        with self.assertRaisesRegex(ValueError, "Readback and shown pixels differ"):
            image.match(self.area, row, divisor=2)

    def test_repeated_or_invisible_stars(self):
        words = list(struct.unpack("<6I", struct.pack("<6f", 4, 0, 30, 0, 3, 40)))
        star = words + [0xffffffff, 3500, 5, 0]
        self.assertEqual(proofs.sparks(dict(rows=star)), {3500: (30, 40, 4, 3)})
        for malformed in (star + star, words + [0xffffff00, 3500, 5, 0], words + [255, 3500, 1, 0]):
            with self.assertRaises(ValueError):
                proofs.sparks(dict(rows=malformed))

    def test_witness_uses_checked_original(self):
        raw = b'{"sample":1}'
        file = self.area / "sample.json"
        file.write_bytes(raw)
        proof = traces.witness(file, digest(raw))
        self.assertEqual(base64.b64decode(proof["document64"]), raw)
        file.write_bytes(raw + b" ")
        with self.assertRaises(ValueError):
            traces.witness(file, digest(raw))

    def test_distinct_sessions_cannot_borrow_a_valid_witness(self):
        model = proofs.load_helper("synthetic", recordings.PLAY / "session/frames/test_frames.py")
        project, first, _ = model.sample()
        second = json.loads(json.dumps(first).replace(first["start"]["session"], "a" * 32))
        independent = []
        for original in (first, second):
            token = model.frames.witness_digest(original["start"], original["frames"], original["facts"][0])
            clip = model.frames.slice_capture(original, 80, 82)
            obs, events, request = model.frames.convert(project, clip, model.QUERY, witness_pin=token)
            self.assertEqual(model.trace(obs, request, events)["status"], "occurred")
            independent.append((clip, token))
        self.assertNotEqual(independent[0][1], independent[1][1])
        with self.assertRaisesRegex(model.frames.Gap, "witness_mismatch"):
            model.frames.convert(project, independent[0][0], model.QUERY, witness_pin=independent[1][1])

    def test_disconnect_and_disputed_credit_clips(self):
        # Use the protocol suite's tiny synthetic fixture and real conversion
        # functions. The results remain in this test's private temporary folder.
        model = proofs.load_helper("synthetic", recordings.PLAY / "session/frames/test_frames.py")
        project, log, done = model.sample(dropped=True, disconnected=True)
        log, done = json.loads(json.dumps([log, done]).replace('"enabled"', '"balance"'))
        model.query(log, done)
        model.query(log, done, supplement=True)
        release = log["frames"][-1]
        later = deepcopy(release)
        later.update(number=83, frame=83, clock=83 * 483, history=[], mouse=None, clientMouse=None, edges=[])
        later["receipt"].update(frame=85, completion=89, readback=1)
        later["gpu"] = dict(later["receipt"])
        later["observation"]["decision"] = None
        log["frames"].append(later)
        log.pop("facts", None)
        log.update(closed=True, exit=dict(frames=len(log["frames"])), returncode=0)
        record = dict(balance=1, initial=done["receipt"], supplement=log["queries"][1]["reply"]["capture"])
        for when, value in (("before", 0), ("after", 1)):
            file = self.area / when / "ledger/ledger.json"
            record[when] = dict(ledger=recordings.document(file, {"data": {"balance": value}}))
        saved = deepcopy(log)
        agent = traces.Agent.__new__(traces.Agent)
        agent.out = self.area
        agent.slice = model.frames.slice_capture
        agent.witness_digest = model.frames.witness_digest
        agent.reports = {}
        agent.args = []
        agent.manifest = project["buildId"]
        agent.module = project["desktop"]["host"]["moduleSha256"]
        agent.agent_pin = "e" * 64

        def synthetic_query(name, command, *args, expect):
            self.assertEqual(command, "trace")
            folder = self.area / name
            capture = folder / "capture.json"
            clip = json.loads(capture.read_bytes())
            query = json.loads((folder / "request.json").read_bytes())
            witness = args[args.index("--witness-pin") + 1] if "--witness-pin" in args else None
            try:
                obs, events, request = model.frames.convert(project, clip, query, witness_pin=witness)
                result = model.trace(obs, request, events)
                result["sourceReceiptDigest"] = events.get("originalDigest")
            except model.frames.Gap as gap:
                result = model.trace(None, query, {})
                result["reason"] = str(gap)
            self.assertEqual(expect, 3 if result["status"] == "insufficient" else 0, name)
            origin = dict(application="demo", version="A", **log["start"]["discovery"])
            origin.update(log["start"]["identity"])
            result.update(manifestPin=agent.manifest, moduleSha256=agent.module, capturePin=digest(capture.read_bytes()),
                          agentSDK=dict(installPin=agent.agent_pin), capturePinned=True, witnessPin=witness,
                          manifestPinned=True, hostBound=True, origin=origin)
            recordings.document(folder / "response.json", result)
            return result

        with patch.object(agent, "call", side_effect=synthetic_query):
            agent.badge(log, {"claim": release, "burst-4": later}, record, self.area)
        self.assertEqual(log, saved)
        self.assertEqual(len(agent.reports), 13)
        self.assertEqual(agent.reports["badge-after-expiry"]["status"], "occurred")
        self.assertEqual(agent.reports["badge"]["status"], "occurred")
        self.assertEqual(agent.reports["fixture-badge-missing-witness"]["reason"], "witness_pin_required")
        self.assertEqual(agent.reports["fixture-badge-swapped-document"]["reason"], "witness_mismatch")
        original = agent.reports["badge"]["witnessPin"]
        self.assertEqual(original, agent.reports["fixture-badge-swapped-document"]["witnessPin"])
        self.assertNotEqual(original, agent.reports["fixture-badge-zero-credit"]["witnessPin"])
        self.assertIsNone(agent.reports["fixture-badge-missing-witness"]["witnessPin"])
        with self.assertRaisesRegex(ValueError, "original closed recording"):
            agent.attest(agent.slice(log, 80, 82), release, "balance", 0, 1, {})
        self.assertEqual(agent.reports["fixture-badge-zero-credit"]["reason"], "false_success")
        self.assertEqual(agent.reports["badge-disconnected"]["reason"], "query_original")
        for name, report in agent.reports.items():
            for key in ("capture", "request", "response"):
                self.assertEqual(report[key + "Pin"], digest((self.area / name / (key + ".json")).read_bytes()))


if __name__ == "__main__":
    unittest.main()
