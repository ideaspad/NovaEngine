"""Small synthetic recordings for the sourcekit business verifier. No installed game needed."""

from copy import deepcopy
from hashlib import sha256
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from uuid import uuid4


spec = spec_from_file_location("sourcekit_states", Path(__file__).with_name("states.py"))
s = module_from_spec(spec)
spec.loader.exec_module(s)


def _fixture(folder, number):
    role = folder.name
    evidence = folder / "evidence"
    evidence.mkdir(parents=True)
    session, pid = str(uuid4()), 100 + number
    # Choose a non-integral ns/tick conversion to exercise rounding at both process boundaries.
    freq, start = 3000001, (number + 1) * 100000
    frames = []
    for step in s._steps(role):
        t = start + step.frame * 10
        receipt = dict(device=5, vendor=6, adapter=7, epoch=1, mount=0, texture=3,
                       frame=step.frame, completion=step.frame + 2, records=100, drawCalls=2,
                       status=0, submitted=1, presented=1, readback=1, beginQpc=t, endQpc=t + 1)
        counts = dict(requests=step.requests, grants=step.grants, bursts=step.grants)
        game = dict(world=1, scene=1, left=s._card(16, False), right=s._card(17, role == "play-b"), **counts)
        file = step.name + ".rgba"
        pixel = bytes((number, step.frame, 30, 255))
        (evidence / file).write_bytes(pixel)
        frames.append(dict(name=step.name, receipt=receipt, file=file, sha256=sha256(pixel).hexdigest(),
                           revision=s.B if role == "play-b" else s.A, game=game, mode=step.mode,
                           pressed=step.pressed, hover=step.hover, feedback=step.feedback,
                           live=step.live, inputCount=step.inputs, **counts))
    doc = dict(schema=1, pid=pid, session=session, width=960, height=540, inputs=s._inputs(role), frames=frames)
    argv = ["C:/sdk/dotnet.exe", "bin/Release/net10.0/Counter.dll", "--play", "--input",
            "project", "--out", str(evidence)]
    proc = dict(pid=pid, session=session, cwd="C:/shop", argv=argv, exit=0, frequency=freq,
                startedNs=(start + 10) * 10**9 // freq, finishedNs=receipt["endQpc"] * 10**9 // freq)
    (folder / "process.json").write_bytes(s.play.encode(proc))
    (evidence / "play.json").write_bytes(s.play.encode(doc))
    return proc, doc


class Controls(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(cls.enterClassContext(tempfile.TemporaryDirectory()))
        cls.enterClassContext(patch.object(s, "RGBA_BYTES", 4))
        cls.cases = {role: _fixture(cls.root / role, i) for i, role in enumerate(s.ROLES)}

    def test_five_processes(self):
        results = s.verify(self.root)
        self.assertEqual(list(results), ["play", "play-b", "gated", "sequence", "restored"])
        self.assertEqual([r["grantsBeforeReset"] for r in results.values()], [1, 1, 0, 2, 1])
        self.assertEqual([r["bursts"] for r in results.values()],
                         [["success"], ["success"], [], ["left", "right"], ["success"]])
        self.assertEqual(sum(r["frames"] for r in results.values()), 58)
        self.assertEqual(sum(r["inputs"] for r in results.values()), 76)
        frames = self.cases["sequence"][1]["frames"]
        self.assertEqual([f["receipt"]["frame"] for f in frames], [1, 2, 3, 4, 7, 10, 14, 15, 16,
                                                                  18, 19, 20, 22, 23, 24, 25, 26, 27])
        self.assertEqual([f["requests"] for f in frames[7:16]], [1, 1, 2, 2, 2, 3, 3, 3, 3])
        self.assertEqual([f["feedback"] for f in frames[5:16]],
                         ["领取失败，点击卡片可重试"] + ["请先领取左卡"] * 3
                         + ["领取成功，再选另一张卡吧"] * 3 + ["两份奖励都已领取，按 R 再玩一次"] * 4)
        extra = self.cases["sequence"][1]["inputs"][12:18]
        self.assertEqual([(r["message"], r["x"], r["y"]) for r in extra],
                         [(m, x, 262) for x in (224, 704, 704) for m in (513, 514)])

    def reject(self, role, changes):
        for path, value in changes:
            with self.subTest(role=role, path=path):
                proc, doc = deepcopy(self.cases[role])
                obj = proc if path.startswith("proc.") else doc
                path = path.removeprefix("proc.")
                *parts, last = [int(k) if k.isdigit() else k for k in path.split(".")]
                for key in parts:
                    obj = obj[key]
                self.assertNotEqual((type(obj[last]), obj[last]), (type(value), value))
                obj[last] = value
                with self.assertRaises(ValueError):
                    s._check(self.root / role, proc, doc)

    def test_sessions_and_time(self):
        self.reject("play", [("pid", 2), ("proc.session", str(uuid4())), ("proc.exit", False),
                             ("proc.startedNs", self.cases["play"][0]["startedNs"] + 1),
                             ("proc.finishedNs", self.cases["play"][0]["finishedNs"] - 1),
                             ("proc.frequency", True), ("frames.2.receipt.beginQpc", 100020),
                             ("frames.6.receipt.completion", 15), ("frames.5.receipt.frame", 9),
                             ("frames.8.receipt.epoch", 2), ("frames.1.receipt.texture", 4)])

    def test_reused_process(self):
        for field in ("session", "pid"):
            with self.subTest(field=field):
                cases = deepcopy(self.cases)
                for item in cases["restored"]:
                    item[field] = cases["play"][0][field]
                with patch.object(s.play, "decode", side_effect=[d for pair in cases.values() for d in pair]):
                    with self.assertRaisesRegex(ValueError, "reused " + field):
                        s.verify(self.root)

    def test_input_and_display(self):
        self.reject("sequence", [("inputs.12.x", 704), ("inputs.15.message", 513), ("inputs.16.serial", 16),
                                 ("inputs.10.injected", True), ("inputs.19.key", 117),
                                 ("frames.9.inputCount", 13), ("frames.10.receipt.presented", True),
                                 ("frames.11.receipt.mount", 1), ("frames.13.receipt.readback", 0),
                                 ("frames.14.sha256", "a" * 64), ("frames.1.file", "initial.rgba"),
                                 ("frames", self.cases["sequence"][1]["frames"][:-1])])

    def test_binding_and_revision(self):
        self.reject("play-b", [("frames.0.revision", s.A), ("frames.2.game.left.opacity", .5),
                               ("frames.3.game.right.layers.1.value", 1), ("frames.1.game.scene", True),
                               ("frames.4.game.right.placements.0", "16"), ("frames.6.game.right.instance", 3),
                               ("frames.9.game.world", 2), ("frames.9.game.right.componentInstance", 2)])

    def test_rule_and_restore(self):
        self.reject("gated", [("frames.5.feedback", "请先领取左卡"), ("frames.6.live", 12),
                              ("frames.7.game.grants", 1), ("frames.6.feedback", "领取失败，点击卡片可重试")])
        self.reject("sequence", [("frames.8.pressed", 17), ("frames.9.requests", 1), ("frames.10.live", 12),
                                 ("frames.12.game.bursts", 1), ("frames.14.hover", 17), ("frames.15.grants", 3),
                                 ("frames.15.requests", 4), ("frames.15.live", 12), ("frames.16.game.requests", 3)])
        self.reject("restored", [("frames.6.feedback", "请先领取左卡"), ("frames.7.bursts", 0),
                                 ("frames.8.live", 12), ("frames.9.revision", s.B)])


if __name__ == "__main__":
    unittest.main()
