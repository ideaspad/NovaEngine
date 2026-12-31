"""RFEDIT-01. Exercise live context guards without launching a preview."""
from copy import deepcopy
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import current


def first_frame():
    bindings = []
    for local, x in (("16", 180), ("17", 660)):
        button = dict(rootGuid="ui", placements=[local, "4"], view="UI", rect=[x, 238, 80, 64], color=0x60ffffff)
        sword = dict(rootGuid="scene", placements=[local, "4"], view="Scene", rect=[x + 8, 246, 24, 24],
                     color=0xffffffff, sourceDigest="a", authored=1, runtime=1, layer="default", dynamic=False,
                     node="9", component="11", field="opacity", override=dict(supplied=False))
        bindings.extend((button, sword))
    row = dict(session="one", activeDigest="a", layout=1, readback="image", receipt=dict(submission=1),
               instances=bindings, draws=deepcopy(bindings))
    return dict(session="one", layout=1, latest=1, sourceDigest="a", projectDigest="a", frames={1: row})


class DisplayTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        for folder in ("project", "work", "app"):
            path = self.root / folder
            path.mkdir()
            (path / "input").write_bytes(b"a")
        for name in current.RECORDS:
            (self.root / name).write_bytes(b"")
        self.session = SimpleNamespace(
            out=self.root, work=self.root / "work", files=current.inventory(self.root / "work"),
            report={"files": current.inventory(self.root / "app")}, saved=0, layout=1, seq=1, frame=1, shown=1,
            proc=SimpleNamespace(poll=lambda: None, stdin=SimpleNamespace(closed=False)), processes=lambda: 1)
        self.proof = first_frame()
        # Isolate the context checks from native capture and the independent frame validator.
        self.read = self.enterContext(patch.object(current, "_first", side_effect=lambda s: deepcopy(self.proof)))
        self.live = current.Display(self.session)

    def test_hold_rechecks_without_input(self):
        observed = self.live.observe()
        self.assertEqual(self.live.recheck(observed), observed)
        self.assertEqual(self.session.seq, 1)
        self.assertEqual(self.session.saved, 0)
        self.assertEqual(current.proof_pin(observed), self.live.pin)

    def test_other_session_or_submission(self):
        old = self.live.observe()
        old["session"] = "other"
        with self.assertRaisesRegex(ValueError, "stale proof"):
            self.live.recheck(old)
        old = self.live.observe()
        old["frames"][1]["receipt"]["submission"] = 2
        with self.assertRaisesRegex(ValueError, "stale proof"):
            self.live.recheck(old)
        self.assertEqual(self.live.observe(), self.proof)

    def test_dead_host_and_closed_handle(self):
        observed = self.live.observe()
        self.session.proc.poll = lambda: 0
        with self.assertRaisesRegex(ValueError, "closed host"):
            self.live.recheck(observed)
        self.session.proc.poll = lambda: None
        self.session.proc.stdin.closed = True
        with self.assertRaisesRegex(ValueError, "closed host"):
            self.live.observe()
        self.live._session = None
        with self.assertRaisesRegex(ValueError, "closed host"):
            self.live.recheck(observed)

    def test_host_exits_while_rechecking(self):
        def exit_during_read(session):
            session.proc.poll = lambda: 1
            return self.proof
        self.read.side_effect = exit_during_read
        with self.assertRaisesRegex(ValueError, "closed host"):
            self.live.recheck(self.proof)

    def test_advanced_or_partial_session(self):
        for name in ("seq", "layout", "frame", "shown", "saved", "processes"):
            old = getattr(self.session, name)
            setattr(self.session, name, (lambda: 2) if name == "processes" else 2)
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "advanced session"):
                self.live.recheck(self.proof)
            setattr(self.session, name, old)

    def test_changed_project_not_rewritten(self):
        for name in ("work/input", "project/input", "app/input", "events.jsonl", "commands.jsonl", "saves.jsonl"):
            path = self.root / name
            original = path.read_bytes()
            path.write_bytes(b"concurrent edit")
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "changed"):
                self.live.recheck(self.proof)
            self.assertEqual(path.read_bytes(), b"concurrent edit")
            path.write_bytes(original)

    def test_changed_binding_without_new_command(self):
        initial = self.live.observe()
        self.proof["frames"][1]["instances"][-1]["runtime"] = .5
        with self.assertRaisesRegex(ValueError, "changed view"):
            self.live.recheck(initial)

    def test_distinct_hit_and_visible_source(self):
        selected = current._right(self.proof)
        self.assertEqual(selected["address"]["rootGuid"], "scene")
        self.assertEqual(selected["hits"][0]["rootGuid"], "ui")
        self.assertEqual(selected["address"]["placements"], ["17", "4"])
        for index in (1, 3):
            for change in (dict(override=dict(supplied=True)), dict(dynamic=True),
                           dict(layer="placement"), dict(authored=.5, runtime=.5)):
                proof = deepcopy(self.proof)
                proof["frames"][1]["draws"][index].update(change)
                with self.subTest(index=index, change=change), self.assertRaisesRegex(ValueError, "original"):
                    current._right(proof)

    def test_closed_record_must_match_live_interval(self):
        summary = dict(task=current.TASK, hostClosed=True, commands=2, frames=1, saves=0, clicks=0,
                       before="a", after="a", livePin=self.live.pin, observedQpc=4, recheckedQpc=6)
        path = self.root / "summary.json"
        (self.root / "commands.jsonl").write_bytes(b'{"receivedQpc":3}\n{"sendQpc":7}\n')

        def verify(**changes):
            path.write_text(json.dumps({**summary, **changes}), "utf-8")
            return current.verify(self.root, current.digest(path))

        with patch.object(current.frame, "inspect_trace", return_value=self.proof):
            self.assertEqual(verify(), self.proof)
            for change in (dict(hostClosed=False), dict(after="b"), dict(livePin="other"),
                           dict(observedQpc=2), dict(observedQpc=7), dict(recheckedQpc=8)):
                with self.subTest(change=change), self.assertRaises(ValueError):
                    verify(**change)
        with self.assertRaisesRegex(ValueError, "changed summary"):
            current.verify(self.root, "wrong")


if __name__ == "__main__":
    unittest.main()
