"""Offline RFFX-02 runner checks. No game, compiler or device required."""
import contextlib
import copy
import importlib.util
import io
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location("test_compose_runner", Path(__file__).with_name("run.py"))
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


def installation():
    apps = {mode: dict.fromkeys(runner.app_files(mode), "same") for mode in runner.MODES}
    apps["source"]["data/types.json"] = runner.TYPES
    apps["pack"].update({"Consumer.dll": "build", "Nova.Assets.dll": "pack"})
    return dict(task=runner.TASK, apps=apps, buildId="build", contentRevision="same",
                gpu=dict(contentRevision="same", delivery="same"))


def sample():
    frames = []
    for i, name in enumerate(runner.FRAMES):
        version = [1, 2, 4, 5, 6, 6, 6, 6, 6, 7, 8][i]
        tick = [1, 2, 3, 4, 5, 5, 5, 5, 5, 6, 7][i]
        live = 12 if 3 <= i < 10 else 0
        births = 12 if i == 3 else 0
        clock = [0, 1000, 2000, 3000, 4000, 129000, 379000, 504000][tick]
        receipt = dict(frame=i+1, submitted=1, readback=1, presented=1, status=0, records=2, drawCalls=1,
                       device=4, epoch=8, mount=16, vendor=1, adapter=2, completion=i+7)
        frames.append(dict(name=name, file=name+".rgba", version=version, submission=version, published=i < 5 or i > 8,
                           receipt=receipt, quads=[dict(guid=1, slice=1), dict(guid=1, slice=1)],
                           report=dict(generation=17, tick=tick, clockUs=clock, live=live, duplicate=tick == 5),
                           states=[dict(localId=2**53, requested=births, accepted=births, dropped=0, live=live)],
                           particles=[dict(localId=2**53) for _ in range(live)], leftLive=0, requests=min(i, 2),
                           grants=int(i >= 2), event=2 if i >= 2 else 0, bursts=int(i >= 3),
                           invoked=[False, True, True][i] if i < 3 else None))
    fault = dict(code=1, version=3, status="NotPresented", before=2, after=2, stale="Stale", input="Receive",
                 receipt=dict.fromkeys(receipt, 0))
    return dict(mode="source", buildId="build", contentRevision="same", width=960, height=540, requests=2,
                grants=1, bursts=1, fault=fault, frames=frames)


class Archive(unittest.TestCase):
    def test_closure(self):
        valid = installation()
        runner.check_apps(valid)
        for name, key in (("pack", "data/assets/panel.json"), ("source", "content/startup.pack"),
                          ("pack", "Nova.Assets.dll"), ("source", "NovaEffects.dll"), ("pack", "Consumer.dll"),
                          ("source", "data/types.json"), ("pack", "data/catalog.json")):
            with self.subTest(key=key), self.assertRaises(ValueError):
                broken = copy.deepcopy(valid)
                broken["apps"][name][key] = "same" if key == "Nova.Assets.dll" else "changed"
                runner.check_apps(broken)

    def test_output(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            protected = folder / "keep"
            protected.write_bytes(b"existing")
            with self.assertRaises(ValueError):
                runner.output(folder)
            with self.assertRaises(ValueError):
                runner.output(folder / "child", folder)
            self.assertEqual(b"existing", protected.read_bytes())
            self.assertFalse((folder / "child").exists())

    def test_external_pin(self):
        with tempfile.TemporaryDirectory() as temp:
            manifest = Path(temp) / "summary.json"
            pin = runner.write(manifest, dict(ready=True))
            self.assertTrue(runner.pinned(manifest, pin)["ready"])
            with self.assertRaises(FileExistsError):
                runner.write(manifest, {})
            manifest.write_bytes(b'{"ready":true}')
            with self.assertRaisesRegex(ValueError, "wrong pin"):
                runner.verify(Path(temp), pin)

    def test_incompatible_options(self):
        for args in (["--verify", "old"], ["--prepared", "old", "--prepare-only"],
                     ["--pin", "a", "--verify", "old", "--out", "changed"],
                     ["--types", "blank", "--dotnet11", "unused"], ["--prepared", "old", "--pin", "a"]):
            with self.subTest(args=args), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                runner.main(args)


class Observations(unittest.TestCase):
    def setUp(self):
        self.original = sample()
        self.manifest = installation()
        self.assertEqual(1, runner.check_evidence("source", self.original, self.manifest)["grants"])

    def reject(self, path, value):
        with self.subTest(path=path, value=value):
            doc = copy.deepcopy(self.original)
            cursor = doc
            for part in path[:-1]:
                cursor = cursor[part]
            cursor[path[-1]] = value
            with self.assertRaises(ValueError):
                runner.check_evidence("source", doc, self.manifest)

    def test_rejected_display(self):
        for key, value in (("after", 3), ("input", "Block"), ("stale", "Ok"), ("status", "Ok")):
            self.reject(("fault", key), value)
        self.reject(("fault", "receipt", "frame"), 3)
        self.reject(("frames", 2, "version"), 3)

    def test_receipt(self):
        for key, value in (("completion", 7), ("device", 7), ("epoch", 0), ("frame", 0), ("submitted", 0),
                           ("presented", 0), ("readback", 0), ("status", 1), ("records", 1), ("drawCalls", 2)):
            self.reject(("frames", 1, "receipt", key), value)
        self.reject(("frames", 4, "quads", 1, "slice"), 0)

    def test_single_grant(self):
        for index, key, value in ((0, "requests", 1), (1, "grants", 1), (2, "event", 3), (4, "invoked", True),
                                  (6, "bursts", 2), (7, "published", True), (8, "leftLive", 12)):
            self.reject(("frames", index, key), value)
        self.reject(("frames", 1, "grants"), False)

    def test_snapshot(self):
        for key, value in (("generation", 18), ("clockUs", 129001), ("tick", 6), ("duplicate", False)):
            self.reject(("frames", 5, "report", key), value)
        self.reject(("frames", 3, "states", 0, "localId"), 2**53 + 1)
        self.reject(("frames", 3, "states", 0, "accepted"), 11)
        self.reject(("frames", 4, "particles", 1, "localId"), 2**53 + 1)
        self.reject(("frames", 8, "particles", 0), {"localId": 2**53, "age": .25})
        self.reject(("frames", 10, "report", "live"), 1)

    def test_identity(self):
        self.reject(("mode",), "pack")
        self.reject(("buildId",), "other")
        self.reject(("contentRevision",), "older")
        self.reject(("frames", 7, "file"), "restore.rgba")
        self.reject(("frames", 8, "name"), "wrong")
        self.reject(("frames",), self.original["frames"][:-1])


if __name__ == "__main__":
    unittest.main()
