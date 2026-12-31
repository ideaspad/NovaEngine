"""Synthetic CPU records only. No compiler, game or device needed."""
import gzip
from hashlib import sha256
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import run


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data if isinstance(data, bytes) else json.dumps(data).encode())
    return run.digest(path)


def fixture(root, version):
    app = root / "runtime/plain"
    for name in run.SERVICE | run.MANAGED | {"Consumer.dll", "data/catalog.json", "data/startup.pack"}:
        put(app / name, version if name in {"Nova.Ui.dll", "NovaGlyphs.dll"} else name)
    files = run.inventory(app)
    ui = put(root / run.REPORTS[2], dict(files=files, inputs={"sdk/presentation/ui/Nova.Ui.cs": version}))
    base = put(root / run.REPORTS[1], dict(files={"package": files}, ui=ui))
    script = put(root / "managed/sample/Players.cs", "test")
    inputs = {run.SAMPLE + "Players.cs": script}
    managed = put(root / run.REPORTS[0], dict(files=files, inputs=inputs, baseline=base))
    return put(root / "prepared.json", dict(task="RFFX-03", apps={"plain": files}, dotnet="same", runner={},
               contentRevision=files["data/catalog.json"], gpu={}, buildId=files["Consumer.dll"],
               reports={run.REPORTS[0]: managed}))


def trace(root, delta, changed=False):
    root.mkdir(exist_ok=True)
    with gzip.open(root / "frames.gz", "wb") as stream, (root / "counts.bin").open("wb") as raw:
        for tick in (1, 2):
            start = tick * 100
            raw.write(run.COUNT.pack(tick, start, start + 1, start + 2, start + 3, start + delta, start + delta))
            fx = dict(Input=dict(EventId=1, DeltaUs=125000), Right=dict(Report=dict(Tick=tick, Live=12)),
                      Left=dict(Report=dict(Live=0)))
            for value in (bytes(40), json.dumps(dict(Layout=dict(Frame=tick), changed=changed)).encode(),
                          json.dumps(fx).encode()):
                stream.write(struct.pack("<I", len(value)) + value)


class Check(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory()))
        self.pins = {k: fixture(self.root / k, k) for k in ("old", "new")}
        self.enterContext(patch.multiple(run, OLD=self.pins["old"], WARM=1, SAMPLES=1,
                                         COMMANDS=sha256(bytes(80)).hexdigest()))

    def test_isolation(self):
        source = self.root / "old/prepared.json"
        opts = run.argparse.Namespace(old=source, new=source, dotnet=source)
        with self.assertRaisesRegex(ValueError, "distinct"):
            run.capture(opts)
        with self.assertRaisesRegex(ValueError, "digest"):
            run.install(source.parent, self.pins["new"])
        with self.assertRaisesRegex(ValueError, "same installation"):
            run.analyze(self.root, {"old": self.pins["old"], "new": self.pins["old"]})

    def test_reject_different_input_and_stale_sdk(self):
        a, b = [run.install(self.root / k, pin) for k, pin in self.pins.items()]
        self.assertFalse(run.pair(a, b)["serviceIdentical"]["NovaGlyphs.dll"])
        for name in ("data/startup.pack", "Nova.Assets.dll"):
            with patch.dict(b[0]["apps"]["plain"], {name: "changed"}), self.assertRaises(ValueError):
                run.pair(a, b)
        with patch.dict(b[1], {run.SAMPLE + "Players.cs": "different"}), self.assertRaises(ValueError):
            run.pair(a, b)
        put(self.root / "new/runtime/plain/Nova.Ui.dll", "tampered")
        with self.assertRaisesRegex(ValueError, "deployment"):
            run.install(self.root / "new", self.pins["new"])

    def test_mismatch_and_truncation(self):
        old, new = self.root / "a", self.root / "b"
        trace(old, 4)
        trace(new, 4, changed=True)
        with self.assertRaisesRegex(ValueError, "frame 1"):
            run.compare(old, new)
        trace(new, 4)
        put(new / "counts.bin", b"")
        with self.assertRaisesRegex(ValueError, "truncated"):
            run.compare(old, new)

    def test_archive_replay(self):
        for name in run.HOST:
            put(self.root / "bin" / name, name)
        for tag in ("old", "new"):
            for name in run.MANAGED | run.SERVICE | run.HOST:
                src = self.root / "bin" if name in run.HOST else (
                    self.root / ("old" if name in run.SERVICE else tag) / "runtime/plain")
                put(self.root / "apps" / tag / name, (src / name).read_bytes())
            for side in "AB":
                folder = self.root / (tag + "-" + side)
                trace(folder, 10 if tag == "old" else 7)
                put(folder / "output.log", ["Nova.Ui.dll", "Nova.Composition.dll", "NovaUiBinding.dll",
                                            "NovaGlyphs.dll", "NovaFxLegacy.dll" if side == "A" else "NovaEffects.dll"])
        data = run.analyze(self.root, self.pins)
        self.assertEqual(data["sides"]["B"]["bytes"]["new"]["composition"], 4)
        report = dict(pins=self.pins, files=run.inventory(self.root), result=data)
        pin = put(self.root / "summary.json", report)
        self.assertEqual(run.verify(self.root, pin), report)
        report["result"]["sides"]["B"]["bytes"]["new"]["total"] = 0
        forged = put(self.root / "summary.json", report)
        with self.assertRaisesRegex(ValueError, "digest"):
            run.verify(self.root, pin)
        with self.assertRaisesRegex(ValueError, "result changed"):
            run.verify(self.root, forged)
        put(self.root / "new-A/counts.bin", b"tampered")
        with self.assertRaisesRegex(ValueError, "evidence"):
            run.verify(self.root, forged)


if __name__ == "__main__":
    unittest.main()
