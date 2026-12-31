"""RFFX-03 offline schedule, installation and evidence checks."""
import contextlib
from copy import deepcopy
import importlib.util
import io
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location("comparison", Path(__file__).with_name("run.py"))
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)
protocol = runner.module("protocol")
monitor = runner.module("monitor")


class Schedule(unittest.TestCase):
    def test_frozen_plan(self):
        for profile, total in (("smoke", 30), ("full", 4860)):
            planned = runner.plan(protocol, profile)
            rows = planned["runs"]
            self.assertEqual([s["name"] for s in rows],
                             ["pair1-A", "pair1-B", "pair2-B", "pair2-A", "pair3-A", "pair3-B",
                              "control-A", "control-B", "steady-A", "steady-B"])
            self.assertEqual(sum(s["seconds"] + s["warmup"] for s in rows), total)
            self.assertEqual("".join(s["side"] for s in rows), "ABBAABABAB")
            self.assertEqual([s["kind"] for s in rows], ["pair"] * 6 + ["control"] * 2 + ["steady"] * 2)
            self.assertEqual([s["target"] for s in rows], ["timed"] * 6 + ["plain"] * 2 + ["timed"] * 2)
            self.assertEqual([s["name"] for s in planned["quality"]],
                             ["base", "candidate", "bad", "restored", "plain-A", "plain-B", "fine-A", "fine-B"])
            self.assertEqual([s["warmup"] for s in rows], [30 if profile == "full" else 1] * 10)
            self.assertEqual([s["seconds"] for s in rows], [120]*8 + [1800]*2 if profile == "full" else [2]*10)

    def test_changed_plan(self):
        for key, value in (("warmup", True), ("seconds", 120), ("target", "plain"), ("pair", 0)):
            with self.subTest(field=key), tempfile.TemporaryDirectory() as temp:
                plan = runner.plan(protocol, "smoke")
                plan["runs"][0][key] = value
                runner.write(Path(temp) / "schedule.json", plan)
                with self.assertRaisesRegex(ValueError, "schedule changed"):
                    runner.check_plan(Path(temp), protocol, "smoke")

    def test_quality_gate(self):
        good = dict(equivalent=True, restored=True, badRejected=True, plainEquivalent=True, fineDifference=True)
        self.assertTrue(protocol.require_quality(good))
        for key in good:
            invalid = (1, "true", None) if key == "fineDifference" else (1, "true", None, False)
            for value in invalid:
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    protocol.require_quality({**good, key: value})

    def test_no_implicit_formal_mode(self):
        for args in ([], ["--prepared", "p", "--pin", "x"], ["--verify", "r", "--formal", "--pin", "x"],
                     ["--prepared", "p", "--formal", "--pilot"], ["--prepared", "p", "--pilot", "--types", "t"],
                     ["--verify", "r"], ["--verify", "r", "--pin", "x", "--out", "other"]):
            with self.subTest(args=args), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                runner.main(args)


class Artifacts(unittest.TestCase):
    def test_new_output_only(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            with self.assertRaises(ValueError):
                runner.reserve(root)
            with self.assertRaises(ValueError):
                runner.reserve(root / "child", root)
            self.assertFalse((root / "child").exists())
            manifest = root / "prepared.json"
            pin = runner.write(manifest, {"x": 0})
            with self.assertRaises(FileExistsError):
                runner.write(manifest, {"x": 1})
            self.assertEqual({"x": 0}, runner.read(manifest, pin))
            manifest.write_bytes(b'{"x": 0}')
            with self.assertRaises(ValueError):
                runner.read(manifest, pin)

    def test_runtime(self):
        files = dict.fromkeys(runner.GAME | runner.NATIVE | runner.PACKS, "id")
        app = dict(task=runner.TASK, apps={"plain": files, "timed": {**files, "NovaCompose.dll": "clock"}},
                   runner={key: runner.digest(path) for key, path in runner.scripts().items()},
                   buildId="id", contentRevision="id", gpu=dict(contentRevision="id", delivery="id"))
        runner.check_install(app)
        for key in ("Consumer.dll", "NovaFxLegacy.dll", "NovaCompose.dll", "data/panel.json", "data/startup.pack"):
            bad = deepcopy(app)
            bad["apps"]["timed"][key] = "id" if key == "NovaCompose.dll" else "changed"
            with self.subTest(key=key), self.assertRaises(ValueError):
                runner.check_install(bad)
        app["runner"]["protocol.py"] = "other"
        with self.assertRaisesRegex(ValueError, "driver changed"):
            runner.check_install(app)


class Process(unittest.TestCase):
    def setUp(self):
        self.run = dict(begin=105, end=400, pid=7)
        self.timed = dict(target="timed")
        self.process = dict(pid=7, begin=110, end=115, errors={}, workingSet=64, peakWorkingSet=72,
                            privateBytes=42, handles=3)
        self.data = [dict(point=label, start=t, end=t+10, cpu100ns=dict(total=t*2, idle=t), gpu={},
                          process=self.process if label == "during" else None)
                     for label, t in (("before", 90), ("during", 108), ("after", 401))]

    def test_control(self):
        self.assertEqual(runner.observation(self.data, self.timed, self.run)["systemBusyPercent"], [50, 50])
        self.assertEqual(runner.observation(self.data[::2], dict(target="plain"), self.run)["during"], 0)
        with self.assertRaises(ValueError):
            runner.observation(self.data, dict(target="plain"), self.run)
        with self.assertRaises(ValueError):
            runner.observation(self.data[::2], self.timed, self.run)

    def test_process_identity(self):
        for key, value in (("pid", 1), ("begin", 105), ("end", 500), ("handles", -1),
                           ("workingSet", None), ("privateBytes", False)):
            changed = deepcopy(self.data)
            changed[1]["process"][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                runner.observation(changed, self.timed, self.run)

    def test_unavailable(self):
        self.process.update(handles=None, errors={"GetProcessHandleCount": 6})
        row = runner.observation(self.data, self.timed, self.run)
        self.assertEqual(row["processErrors"], [dict(qpc=110, errors={"GetProcessHandleCount": 6})])
        self.assertEqual(row["gpuUnavailable"], 3)
        self.assertIn("unavailable", monitor.gpu(None))


if __name__ == "__main__":
    unittest.main()
