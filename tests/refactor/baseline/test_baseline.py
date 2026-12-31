"""RFBASE-01 checks for the log reader only. These inputs are not device evidence."""
import json
from pathlib import Path
import tempfile
import unittest

import run
import windows


RECEIPT = dict(profile="development", buildId="host", languageBuildId="sdk",
               content={"p": dict(buildId="art", contentRevision="revision")})
START = ("WIN_START pid=42 mode=managed vm=1 backend=d3d12 profile=development build=host "
         "languageBuild=sdk id=1 runtimeGeneration=1\nWIN_MEMORY phase=open\n")
STOP = ("WIN_MEMORY phase=stop\nWIN_STOP ok=1 released=1 closed=1 vm=1 open=0 run=0 stop=0 "
        "sourceReferences=0 dropped=0")
KEYS = ["Right", "Right", "Z"]


def frame_log():
    lines = [START]
    for frame, key in enumerate([None, 2, 2, 5], 1):
        if key:
            for i, action in enumerate(("press", "release"), (frame - 2) * 2 + 1):
                lines.append(f"WIN_INPUT action={action} code={key} serial={i} status=0")
                lines.append(f"WIN_RECEIPT serial={i} frame={frame} result=game id=1 runtimeGeneration=1")
        fields = (f"frame={frame} present={frame} width=640 height=360 generation=1 version=0 "
                  f"submission={frame} mount=1 elapsedNs=4")
        lines.append(f"WIN_PRESENT {fields} id=1 runtimeGeneration=1 build=art revision=revision "
                     f"records=96 edges={2 if key else 0} nowNs={10 * frame} doneNs={10 * frame + 2}")
        lines.append(f"WIN_SAMPLE {fields} readback=1 startNs={10 * frame} tickNs=2")
    return "\n".join([*lines, STOP + " frames=4 samples=4 inputs=6 receipts=6"])


class BaselineTests(unittest.TestCase):
    def test_replay(self):
        self.assertEqual(json.loads(run.FIXTURE.read_bytes())["keyPairs"], KEYS)
        result = windows.validate(frame_log(), 0, 42, RECEIPT, KEYS)
        self.assertEqual(result["receiptFrames"], [2, 2, 3, 3, 4, 4])

    def test_tampered_frames(self):
        original = frame_log()
        for before, after in (
            ("submission=4 ", "submission=742 "), ("mount=1 ", "mount=17 "),
            ("edges=2 ", "edges=1 "), ("WIN_SAMPLE frame=4 ", "WIN_SAMPLE frame=999 "),
            ("present=4 ", "present=14 "), ("readback=1 ", "readback=0 "),
            ("generation=1 ", "generation=2 "), ("tickNs=2", "tickNs=3"),
            ("serial=3 frame=3", "serial=3 frame=2"), ("result=game", "result=ignored"),
            ("pid=42 ", "pid=41 "), ("runtimeGeneration=1", "runtimeGeneration=2"),
            ("revision=revision", "revision=stale"), ("languageBuild=sdk", "languageBuild=other"),
            ("released=1 ", "released=0 "), ("status=0", "status=0 status=0"),
        ):
            with self.subTest(before=before):
                changed = original.replace(before, after, 1)
                self.assertNotEqual(changed, original)
                with self.assertRaises(ValueError):
                    windows.validate(changed, 0, 42, RECEIPT, KEYS)

    def test_zero_frames_only_prove_startup(self):
        idle = START + "WIN_FOCUS focused=0 suspended=1\n" + STOP + " frames=0 samples=0 inputs=0 receipts=0"
        self.assertEqual(windows.validate(idle, 0, 42, RECEIPT, [])["presentation"], "not-tested")
        with self.assertRaises(ValueError):
            windows.validate(idle, 0, 42, RECEIPT, KEYS)
        with self.assertRaises(ValueError):
            windows.validate(idle.replace("focused=0", "focused=1"), 0, 42, RECEIPT, [])

    def test_missing_assembly(self):
        raw = "WIN_LOAD status=10 stage=1 detail=2"
        windows.validate(raw, 3, 42, RECEIPT, [], True)
        for log, code in ((raw, 0), (raw + "\n" + START, 3), (raw[:-1] + "5", 3)):
            with self.assertRaises(ValueError):
                windows.validate(log, code, 42, RECEIPT, [], True)

    def test_detached_game_is_an_exact_copy(self):
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root)
            binary = folder / "Game.dll"
            binary.write_bytes(b"fixture")
            receipt = {"files": {"Game.dll": run.digest(binary)}}
            run.check_deployment(folder, receipt)
            binary.write_bytes(b"changed")
            with self.assertRaises(ValueError):
                run.check_deployment(folder, receipt)
            binary.unlink()
            run.check_deployment(folder, receipt, missing_game=True)
            (folder / "unexpected").touch()
            with self.assertRaises(ValueError):
                run.check_deployment(folder, receipt, missing_game=True)


if __name__ == "__main__":
    unittest.main()
