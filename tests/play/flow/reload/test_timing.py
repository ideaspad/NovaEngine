"""CPU-only ordering and image counterexamples. Fixture clocks are not performance results."""
from copy import deepcopy
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import edit_timing as timing
from reload_case import PORT, digest, save
from test_reload import approved, manual, project


def sample(names, offset=0):
    steps, frames = [], []
    count = 0
    for number, name in enumerate(names, 1):
        t = offset + 100 * number
        if name.startswith("timed-") or name == "reload":
            count += 1
            steps.append(dict(action="F5", beginNs=t+1, endNs=t+8))
        receipt = dict(frame=number, completion=number+10, submitted=1, presented=1, readback=1)
        file = name + ".ppm"
        frames.append(dict(name=name, frame=number, number=number, receipt=receipt, gpu=receipt.copy(),
                           refresh=count, observed=t+10, sample=True, mouse=None, file=file, screen=name,
                           clock=0, contentRevision=str(count), session=str(count), sha256="gpu"+name))
        steps.append(dict(action="capture", file=file, sha256=name, beginNs=t+12, observedNs=t+23, endNs=t+30))
    return dict(launchNs=offset+1, endNs=offset+500, frames=frames, steps=steps)


class TimingTests(unittest.TestCase):
    def test_only_approved_commit_is_timed(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            cli = approved.CLI(SimpleNamespace(out=out, copy=out, agent="tool", agent_pin="sdk",
                                               manifest_pin="manifest", timing=True))
            failed = SimpleNamespace(returncode=2, stderr=b"",
                                     stdout=b'{"ok":false,"error":{"code":"approval_required"}}')
            ok = SimpleNamespace(returncode=0, stderr=b"", stdout=b'{"ok":true}')
            with patch.object(approved.subprocess, "run", side_effect=[failed, ok, ok]), \
                    patch.object(timing, "perf_counter_ns", side_effect=[100, 130]):
                cli.call("initial-commit-wrong-approval", "commit", approve="stale", error="approval_required")
                cli.call("initial-commit", "commit", approve="valid")
                cli.call("initial-status", "status")
            self.assertEqual(cli.calls, [dict(binding=dict(command="initial-commit", operation="valid"),
                                              beginNs=100, endNs=130)])

    def test_actual_write_bounded_without_setup_or_reread(self):
        with tempfile.TemporaryDirectory() as folder:
            s = manual.Session.__new__(manual.Session)
            s.app = Path(folder)
            file = s.app / PORT
            file.parent.mkdir(parents=True)
            raw = project("starport", PORT)
            file.write_bytes(raw)
            s.edits, s.calls, s.count, s.live = [], [], 7, True
            s.changed = {PORT: raw}
            replacement = manual.scene(raw, "starport", 420)
            def tick():
                return 10 if file.read_bytes() == raw else 15

            with patch.object(timing, "perf_counter_ns", tick):
                s.replace(PORT, replacement, measure=True)
            self.assertEqual(s.calls, [dict(binding=s.edits[0], beginNs=10, endNs=15)])
            self.assertEqual(s.calls[0]["binding"]["after"], digest(file))
            self.assertEqual(s.edits[0]["beforeFrame"], 8)
            s.replace(PORT, raw)
            self.assertEqual(len(s.calls), 1)

    def test_unmeasured_legacy_record_and_unchanged_cli(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            pin = save(folder / "report.json", dict(passed=True))
            self.assertEqual(timing.output(folder, pin, False), pin)
            value = json.loads(timing.output(folder, pin, True))
            self.assertEqual(value["timing"]["status"], "unmeasured")
            self.assertNotIn("samples", value["timing"])

    def test_clock_reversal_or_unrelated_receipt_is_rejected(self):
        good = sample(["before", "timed-edit"])
        self.assertEqual(timing.chronology(good)["timed-edit"]["screenNs"], 223)
        for section, index, update in (
                ("steps", 1, dict(endNs=190)), ("steps", 1, dict(beginNs=129)),
                ("steps", 2, dict(observedNs=211)), ("steps", 2, dict(sha256="other")),
                ("frames", 1, dict(gpu={})), ("frames", 1, dict(observed=208)),
                ("frames", 1, dict(observed=True)), ("frames", 1, dict(number=3))):
            with self.subTest(change=update), self.assertRaises(ValueError):
                bad = deepcopy(good)
                bad[section][index].update(update)
                timing.chronology(bad)

    def test_manual_edit_and_undo_bind_their_own_frame_and_file(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            (out / "window").mkdir()
            capture = sample(["before", "timed-edit", "timed-undo"])
            edits = [dict(beforeFrame=n, file=PORT, before=str(n), after=str(n+1)) for n in (2, 3)]
            report = dict(game="starport", capture=save(out/"window/capture.json", capture), edits=edits)
            calls = [dict(beginNs=t, endNs=t+10, binding=e) for t, e in zip((160, 260), edits)]
            save(out / timing.FILE, calls)
            with patch.object(timing, "witness", side_effect=lambda d, g, c, f, v: f):
                result = timing.summarize(out, report, agent=False)
                edit = result["samples"]["edit"]
                self.assertEqual((edit["callDurationNs"], edit["returnToF5Ns"], edit["f5ToReplyNs"],
                                  edit["f5ToScreenNs"], edit["returnToScreenNs"]), (10, 31, 9, 22, 53))
                self.assertEqual(result["samples"]["undo"]["verifiedFrame"], 3)
                self.assertIsNone(result["physicalPresentationNs"])
                self.assertIsNone(result["humanWaitNs"])
                with self.assertRaisesRegex(ValueError, "another capture"):
                    timing.summarize(out, dict(report, capture="changed"), agent=False)
                calls[0]["endNs"] += 1
                (out / timing.FILE).write_text(json.dumps(calls))
                with self.assertRaisesRegex(ValueError, "timing replay"):
                    timing.equal(timing.summarize(out, report, agent=False), result)
                for change in (dict(endNs=160), dict(endNs=201), dict(beginNs=100),
                               dict(binding=edits[1]), dict(binding=dict(edits[0], file="wrong"))):
                    with self.subTest(change=change), self.assertRaises(ValueError):
                        bad = [dict(calls[0], **change), calls[1]]
                        (out / timing.FILE).write_text(json.dumps(bad))
                        timing.summarize(out, report, agent=False)

    def test_agent_approval_and_post_commit_old_frame_are_required(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            report = dict(game="starport", operations=["approved", "reversed"],
                          versions=[dict(selected=dict(frame=1)) for _ in range(2)], artifacts={})
            calls = []
            for i, stage in enumerate(("initial", "edited")):
                name = f"{stage}/capture.json"
                (out/stage).mkdir()
                offset = 1000*i
                rec = sample(["ready", "unchanged", "reload"], offset)
                report["artifacts"][name] = save(out/name, rec)
                calls.append(dict(beginNs=offset+140, endNs=offset+170,
                                  binding=dict(command=stage+"-commit", operation=report["operations"][i])))
            save(out / timing.FILE, calls)
            with patch.object(timing, "witness", side_effect=lambda d, g, c, f, v: f):
                result = timing.summarize(out, report, agent=True)
                self.assertEqual(result["samples"]["edit"]["returnToF5Ns"], 131)
                with self.assertRaises(ValueError):
                    timing.summarize(out, dict(report, operations=["wrong", "reversed"]), agent=True)
                calls[0]["endNs"] = 231
                (out / timing.FILE).write_text(json.dumps(calls))
                with self.assertRaisesRegex(ValueError, "out of order"):
                    timing.summarize(out, report, agent=True)


class ScreenTests(unittest.TestCase):
    def test_both_edges_must_move_and_the_outside_must_stay_clear(self):
        rgb = bytearray(216*360*3)
        def mark(x):
            rgb[(306*216 + x//5)*3] = 255
        mark(635)
        mark(980)
        timing.edges(rgb, 378)
        mark(1010)
        with self.assertRaises(ValueError):
            timing.edges(rgb, 420)
        mark(610)
        timing.edges(rgb, 420)
        mark(1020)
        with self.assertRaises(ValueError):
            timing.edges(rgb, 420)

    def test_hulls_need_exact_translation_per_placement(self):
        def image(offsets):
            rgb = bytearray(960*540*3)
            for y, x in zip((126, 270, 414), offsets):
                rgb[(y*960 + 320+x)*3] = 255
            return rgb
        zero = image([0, 0, 0])
        timing.hulls(zero, image([40, 20, 20]), 80)
        for moved in ([20, 40, 20], [39, 20, 20], [40, 20, 21], [0, 0, 0]):
            with self.subTest(moved=moved), self.assertRaises(ValueError):
                timing.hulls(zero, image(moved), 80)


if __name__ == "__main__":
    unittest.main()
