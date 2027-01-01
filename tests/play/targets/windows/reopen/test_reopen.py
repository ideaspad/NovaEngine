"""Offline mutations of the evidence verifier. Never create a surface."""
from copy import deepcopy
import json
from pathlib import Path
from runpy import run_path
import tempfile
import unittest
from unittest.mock import patch


RUN = run_path(str(Path(__file__).with_name("run.py")))
verify = RUN["verify"]


class ReopenChecks(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.steps = [dict(mode="window", game="starfall", pid=200, thread=2, started=1)]
        self.meta = dict(pid=200, command=["net", "test", "window"], code=0, samples=[])
        self.images = {}
        for i, (name, ms, message, edge) in enumerate(RUN["plan"](True), 1):
            generation = 1 if i <= 3 else 2
            hwnd = 10 + generation
            local = i if i <= 3 else i - 3
            gpu = dict(epoch=generation, device=1, frame=local, completion=local, records=10, drawCalls=7,
                       submitted=1, presented=1, readback=1, adapter=20, vendor=10)
            sample = name in RUN["SAMPLES"]
            symbol = "held" if edge == 2 else "playing" if name == "playing" else "idle"
            self.steps.append(dict(label=name, message=message, edge=edge, ms=ms, round=generation, held=edge == 2,
                                   sequence=i, sample=sample, count=10, commands=symbol, hwnd=hwnd,
                                   x=480, y=490, divisor=1, gpu=gpu))
            if sample:
                self.images[name] = symbol
                self.meta["samples"].append(dict(label=name, pid=200, hwnd=hwnd, dpi=96, origin=[hwnd, 0],
                                                  size=[960, 540], observedNs=i, sha256=symbol))
            if i in (3, 26):
                self.steps.append(dict(closed=generation, hwnd=hwnd, cancel=i == 3, sequence=i))
        (self.work / "stderr").touch()

    def review(self, rows):
        (self.work / "stdout").write_text("\n".join(map(json.dumps, rows)))
        (self.work / "process.json").write_text(json.dumps(self.meta))
        # Only mock client pixels here. Real P6 rules run independently.
        with patch.dict(verify.__globals__, visual_checks=lambda *args: dict(ppm=self.images)):
            return verify(self.work, "Starfall", True)

    def test_require_new_epoch_and_display_for_every_step(self):
        self.assertEqual(self.review(self.steps)["epochs"], [1, 2])
        for key, value in (("epoch", 1), ("frame", 4), ("presented", 0), ("readback", 0),
                           ("submitted", 0), ("vendor", 0x1414), ("records", 0)):
            bad = deepcopy(self.steps)
            bad[5]["gpu"][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.review(bad)
        stale = deepcopy(self.steps)
        for row in stale:
            if "gpu" in row:
                row["gpu"]["epoch"] = 1
        with self.assertRaisesRegex(ValueError, "no new device"):
            self.review(stale)

    def test_new_epoch_may_use_a_different_unobscured_origin(self):
        self.assertEqual(self.review(self.steps)["epochs"], [1, 2])
        self.meta["samples"][-1]["origin"][0] += 1
        with self.assertRaisesRegex(ValueError, "client moved"):
            self.review(self.steps)

    def test_missing_close_or_stale_release(self):
        for index, change in ((3, dict(held=False)), (4, dict(cancel=False)), (6, dict(edge=3)),
                              (7, dict(commands="idle")), (8, dict(message=0)), (9, dict(edge=3))):
            bad = deepcopy(self.steps)
            bad[index].update(change)
            with self.subTest(index=index), self.assertRaises(ValueError):
                self.review(bad)
        self.meta["samples"][2]["hwnd"] = 11
        with self.assertRaises(ValueError):
            self.review(self.steps)

    def test_raster_pairs_are_required(self):
        RUN["compare"](self.images)
        for name in RUN["SAMPLES"]:
            with self.subTest(name=name), self.assertRaises(ValueError):
                altered = dict(self.images)
                altered[name] = "held" if name == "playing" else "wrong"
                RUN["compare"](altered)


if __name__ == "__main__":
    unittest.main()
