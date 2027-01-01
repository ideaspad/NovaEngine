"""CPU-only counterexamples for PLROUND-02's Starfall reader."""
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest

from badge_flight import Flight, account_files, burst, denied_pixels, settlement
from rounds import PLAN, bind, continuity, recovery_health


def row(serial, gems, minimum):
    return dict(requestId=f"{serial:032x}", won=True, crystals=gems, minimum=minimum,
                state="claimed" if gems >= minimum else "rejected")


def outcome(request, count):
    paid = request["state"] == "claimed"
    badge = dict(status=request["state"], balance=int(paid), requests=count, requestId=request["requestId"])
    decision = dict(reason=badge["status"], accepted=paid, before=0, after=int(paid), target="badge",
                    request=badge["requestId"], measure="balance", action="claim", feedback=paid)
    return {"observation": dict(state=dict(badge=badge), targets=[], decision=decision)}


def launches():
    result = {}
    i = 0
    for case, route in PLAN.items():
        history = []
        for index, (version, card, expected) in enumerate(route):
            previous = history
            if expected in ("claimed", "rejected"):
                history = [*history, row(i + 1, {"six": 6, "seven": 7, "eight": 8}[card], 6 if version == "A" else 8)]
            result[f"{case}-{index}"] = dict(version=version, card=card, outcome=expected, requests=history,
                                             opening=previous, session=str(i), launchNs=2*i+1, endNs=2*i+2,
                                             saveRoot=case, contentRevision="same", imagePins=["same"])
            i += 1
    return result


class BadgeTests(unittest.TestCase):
    def test_corrected_business_requires_its_own_start_receipt(self):
        with tempfile.TemporaryDirectory() as tmp:
            local = Path(tmp).resolve()
            start = dict(application="starfall", profile="preview", version="D",
                         saveRoot=str(local / "Nova/starfall/preview"), divisor=1,
                         logicalWidth=960, logicalHeight=540, width=960, height=540)
            driver = SimpleNamespace(local=local, start=start)
            self.assertEqual(Flight(driver, local, "D").start["version"], "D")
            for actual, expected in (("B", "D"), ("D", "B"), ("A", "D"), ("C", "C"), ("X", "X")):
                driver.start = dict(start, version=actual)
                with self.subTest(actual=actual, expected=expected), self.assertRaisesRegex(ValueError, "business"):
                    Flight(driver, local, expected)

    def test_corrected_business_keeps_eight_threshold_and_prior_denials(self):
        denied, paid = row(1, 6, 8), row(2, 8, 8)
        self.assertEqual(settlement(outcome(denied, 1), [], "D", 6), [denied])
        self.assertEqual(settlement(outcome(paid, 2), [denied], "D", 8), [denied, paid])
        with self.assertRaisesRegex(ValueError, "decision"):
            settlement(outcome(row(1, 7, 6), 1), [], "D", 7)
        with self.assertRaisesRegex(ValueError, "version"):
            settlement(outcome(denied, 1), [], "C", 6)

    def test_b_six_and_seven_reject_then_eight_pays_only_once(self):
        requests = []
        for i, gems in enumerate((6, 7, 8), 1):
            r = row(i, gems, 8)
            before = requests
            requests = settlement(outcome(r, i), requests, "B", gems)
            self.assertEqual(requests, [*before, r])
        with self.assertRaisesRegex(ValueError, "eligible"):
            settlement(outcome(row(4, 8, 8), 4), requests, "B", 8)

    def test_no_reuse_or_reinterpreted_minimum(self):
        denied, paid = row(1, 6, 8), row(2, 8, 8)
        with self.assertRaises(ValueError):
            settlement(outcome(denied, 1), [], "A", 6)
        with self.assertRaises(ValueError):
            settlement(outcome(row(1, 8, 8), 2), [denied], "B", 8)
        with self.assertRaises(ValueError):
            settlement(outcome(paid, 1), [denied], "B", 8)
        for tickets in ([dict(denied, minimum=6)], [dict(paid, crystals=7)], [paid, denied],
                        [dict(denied, won=1)], [dict(paid, minimum=7)]):
            with self.subTest(tickets=tickets), self.assertRaises(ValueError):
                account_files(tickets)

    def test_rejecting_an_unrelated_decision(self):
        for change in (dict(feedback=True), dict(before=1), dict(request="f"*32), dict(action="check"),
                       dict(accepted=True), dict(measure="score")):
            frame = outcome(row(1, 7, 8), 1)
            frame["observation"]["decision"].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                settlement(frame, [], "B", 7)

    def test_cross_version_account_controls_all_three_original_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            auditor = Flight.__new__(Flight)
            auditor.folder, auditor.driver, auditor.ledgers = Path(tmp), None, {}
            history = [row(1, 6, 6)]
            expected = account_files(history)
            for kind, raw in expected.items():
                (Path(tmp) / f"opening.{kind}.json").write_bytes(raw)
                doc = json.loads(raw)
                pin, doc["checksum"] = doc["checksum"], ""
                self.assertEqual(sha256(json.dumps(doc, separators=(",", ":")).encode()).hexdigest(), pin)
            self.assertEqual(auditor.inspect("opening"), history)
            with self.assertRaisesRegex(ValueError, "stale"):
                auditor.inspect("opening", [row(1, 6, 8)])
            for kind, raw in expected.items():
                path = Path(tmp) / f"opening.{kind}.json"
                path.write_bytes(account_files([])[kind])
                with self.subTest(kind=kind), self.assertRaisesRegex(ValueError, "stale"):
                    auditor.inspect("opening")
                path.write_bytes(raw)

    def test_plate_colour_without_caption_is_not_enough(self):
        with self.assertRaisesRegex(ValueError, "caption"):
            denied_pixels(bytes((255, 152, 171)) * 960 * 540)
        with self.assertRaisesRegex(ValueError, "colour"):
            denied_pixels(bytes((131, 247, 187)) * 960 * 540)

    def test_second_ticket_credit_does_not_replay_the_rejected_id(self):
        transform = list(struct.unpack("<6I", struct.pack("<6f", 20, 0, 702, 0, 20, 161)))
        draws = [v for tag in range(3500, 3512) for v in [*transform, 255, tag, 5, 0]]
        badge = dict(credit=True, effect=dict(eventId=2, requested=12, accepted=12, live=12, drawn=12,
                                              clipped=0, budgetDropped=0, dropped=0))
        data = dict(rows=draws, receipt=dict(records=12), observation=dict(state=dict(badge=badge)))
        burst(data, 2)
        with self.assertRaisesRegex(ValueError, "serial"):
            burst(data, 1)
        draws[6] = 0
        with self.assertRaisesRegex(ValueError, "not emitted"):
            burst(data, 2)


class TransitionTests(unittest.TestCase):
    def test_cold_launch_is_bound_to_prior_requests_and_content(self):
        records = launches()
        continuity(records)
        for change in (dict(opening=[]), dict(outcome="claimed"), dict(saveRoot="new"),
                       dict(session="0"), dict(launchNs=1), dict(contentRevision="substitute")):
            broken = deepcopy(records)
            broken["owned-1"].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                continuity(broken)

    def test_fallback_requires_actual_quarantine(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            item = dict(schema="nova.business.health.v1", application="starfall", profile="preview",
                        version="A", generation=4, recovery="confirmed_changed", attempt=None)
            (folder / "health.json").write_text(json.dumps(item))
            self.assertEqual(recovery_health(folder), item)
            for change in (dict(version="B"), dict(generation=0), dict(recovery="unconfirmed"),
                           dict(attempt="stale")):
                (folder / "health.json").write_text(json.dumps(dict(item, **change)))
                with self.subTest(change=change), self.assertRaises(ValueError):
                    recovery_health(folder)

    def test_staging_must_happen_within_running_a_and_before_next_frame(self):
        host = dict(sha256="host", presentation="device", assembly="Nova.Desktop.dll",
                    baselineSha256="base", manifestSha256="a", moduleSha256="module", imagePins=["original"])
        identity = dict(buildId="a", session="s", runtimeId=1, contentRevision="scene")
        health = dict(pid=1, version="A", manifestSha256="a", baselineSha256="base", moduleSha256="module",
                      entry="Project.Game", submission=3, recovery=None)
        start = dict(host=host, identity=identity, session="s", application="starfall", profile="preview",
                     pid=1, saveRoot="local", version="A", recovery=None)
        probe = dict(pid=1, profile="preview", ports=dict(tcp4=0, tcp6=0, udp4=0, udp6=0),
                     modulePins={"starfall.exe": "exe", "nova.desktop.dll": "host", "coreclr.dll": "r",
                                 "novasurface.dll": "s", "novadirectpreview.dll": "p"},
                     modules={"d3d12.dll": "graphics", "dxgi.dll": "dx"})
        frames = [dict(observed=i, receipt=dict(completion=3), contentRevision="scene", imagePins=["original"])
                  for i in (10, 20)]
        data = dict(start=start, frames=frames, exePin="exe", health=health, pid=1, launchNs=5, endNs=30,
                    probe=probe, probeEnd=probe)
        inputs = dict(application="starfall", profile="preview", exePin="exe", hostPin="host", baselinePin="base",
                      A=dict(version="A", modulePin="module", manifestPin="a"))
        good = dict(beginNs=11, endNs=19)
        self.assertEqual(bind(data, inputs, "A", health, good)["version"], "A")
        for begin, end in ((1, 2), (9, 12), (12, 21), (20, 25), (15, 14)):
            with self.subTest(begin=begin, end=end), self.assertRaisesRegex(ValueError, "staged"):
                bind(data, inputs, "A", health, dict(beginNs=begin, endNs=end))
        probe["ports"]["tcp4"] = 1
        with self.assertRaisesRegex(ValueError, "endpoints"):
            bind(data, inputs, "A", health, good)


if __name__ == "__main__":
    unittest.main()
