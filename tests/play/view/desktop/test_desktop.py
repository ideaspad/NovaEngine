"""Small offline counterexamples. These tests do not create windows or attest game behavior."""
from __future__ import annotations

from contextlib import redirect_stderr
import io
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from zipfile import ZipFile

from build import digest, inventory, save
from bundle import archive, config
from suite import (BOOT_KEYS, REPLY_KEYS, check_cold, check_deployment, check_options, check_samples,
                   check_step, check_transcript, pointer, record)
from trial_check import extract
from window import projected


class Projection(unittest.TestCase):
    def test_all_integer_phases_and_ignored_alpha(self):
        for divisor in (1, 2, 3):
            width, height = 4 * divisor, 2 * divisor
            raw = b"".join(bytes((x, y, x + y, y * 19)) for y in range(height) for x in range(width))
            for px in range(divisor):
                for py in range(divisor):
                    expected = bytearray(b"P6\n4 2\n255\n")
                    for j in range(2):
                        for i in range(4):
                            x, y = px + divisor * i, py + divisor * j
                            expected.extend((x, y, x + y))
                    self.assertEqual(projected(raw, (width, height), divisor, (px, py)), expected)

    def test_truncated_oversized_and_unreachable(self):
        for length, d, phase in [(15, 2, (0, 0)), (17, 2, (0, 0)), (16, 3, (0, 0)),
                                 (16, 2, (2, 1)), (16, 2, (0, -1))]:
            with self.assertRaises(ValueError):
                projected(bytes(length), (2, 2), d, phase)

    def test_pointer_requires_the_same_sample_and_an_ordered_press(self):
        start = dict(width=360, height=800, divisor=3, phaseX=2, phaseY=0)
        e = dict(kind=2, code=1, hasPosition=True, injected=False, x=1010, y=2040)
        f = dict(mouse=["down", 1010, 2040], clientMouse=["down", 336, 680], edges=[e])
        self.assertTrue(pointer(f, False, start))
        for bad in [dict(f, edges=[dict(e, x=1009)]), dict(f, clientMouse=["down", 337, 680]),
                    dict(f, edges=[dict(e, injected=True)]), dict(f, mouse=None)]:
            with self.assertRaises(ValueError):
                pointer(bad, False, start)
        with self.assertRaises(ValueError):
            pointer(f, True, start)

    def test_gpu_completion_does_not_authorize_an_input_layout(self):
        receipt = dict(submitted=1, readback=1, presented=1, records=1, completion=20)
        held = dict(ok=True, number=3, rows=[0]*10, op="withhold", clientUpdated=False,
                    reject=False, lastTicket=20, receipt=receipt)
        self.assertEqual(check_step(held, 3, 19), 20)
        for bad in (dict(held, clientUpdated=True), dict(held, reject=True),
                    dict(held, number=4), dict(held, receipt=dict(receipt, readback=0))):
            with self.assertRaises(ValueError):
                check_step(bad, 3, 19)


class Evidence(unittest.TestCase):
    def test_explicit_blank_or_duplicate_pin_cannot_turn_review_into_capture(self):
        from suite import arguments
        pin = "f2" * 32
        argv = ["review", "--runs", "main", "--cold", "cold", "--build", "host", "--build-pin", pin,
                "--review", "review.json"]
        self.assertIsNone(arguments(argv).pin)
        self.assertEqual(arguments([*argv, "--pin", pin.upper()]).pin, pin)
        with redirect_stderr(io.StringIO()):
            for bad in (["--pin", ""], ["--pin", " " * 64], ["--pin", pin + "0"], ["--pin", pin, "--pin", pin],
                        ["--build-pin", pin]):
                with self.assertRaises(SystemExit) as result:
                    arguments([*argv, *bad])
                self.assertEqual(result.exception.code, 2)

    def test_manifest_without_deployment(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            model = dict(art={"art.pak": "a" * 64}, jobs={})
            build = dict(games={"Game": model})
            with self.assertRaisesRegex(ValueError, "changed art"):
                check_deployment(root, build)
            art = root / "Game/art"
            art.mkdir(parents=True)
            (art / "art.pak").write_bytes(b"fixture")
            model["art"] = inventory(art)
            model["jobs"]["preview/Select"] = dict(files={"Play.dll": "b" * 64})
            with self.assertRaisesRegex(ValueError, "changed program"):
                check_deployment(root, build)

    def test_missing_or_unrelated_reply(self):
        start = dict.fromkeys(BOOT_KEYS, 1)
        frame = dict.fromkeys(REPLY_KEYS, 1)
        run = dict(start={**start, "origin": [0, 0]}, frames=[dict(frame, name="first")])
        lines = [json.dumps(row) for row in (start, frame, dict(ok=True, closed=True))]
        check_transcript(lines, run)
        for changed in [lines[:-1], lines + lines[-1:], [json.dumps(dict(start, pid=2)), *lines[1:]],
                        [lines[0], json.dumps(dict(frame, view=4)), lines[2]],
                        [*lines[:-1], '{"ok":true,"closed":false}']]:
            with self.assertRaises(ValueError):
                check_transcript(changed, run)

    def test_cold_start_cannot_end_with_only_the_blank_window(self):
        frames = [dict(name="shell")]
        for n in (1, 8):
            with self.assertRaisesRegex(ValueError, "incomplete cold start"):
                check_cold(dict(frames=n, failed=[2, 3, 4], first=5, launch=8), frames)

    def test_deleting_or_relabelling_the_witnesses_is_not_a_valid_run(self):
        names = ("ground chinese launch flight-1 flight-30 flight-60 flight-121 flight-160 flight-200 "
                 "flight-240 english land fall-1 fall-2 fall-3 fall-4").split()
        rows = [dict(name=name, sample=True) for name in names]
        check_samples("plume", (393, 853), rows)
        for key in ("flight-121", "flight-160", "flight-200", "flight-240"):
            changed = [dict(frame, sample=frame["name"] != key) for frame in rows]
            with self.assertRaisesRegex(ValueError, key):
                check_samples("plume", (393, 853), changed + [dict(name="extra", sample=True)])
        with self.assertRaisesRegex(ValueError, "click-4095"):
            check_samples("list", (432, 720), [dict(name="first", sample=False)])

    def test_projection_can_use_a_separate_device_surface(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "1080x1800"
            folder.mkdir()
            model = dict(config=dict(artPin="a"), art={"delivery.json": "a"})
            relative = "order-Starport-preview/1080x1800"
            config = dict(artPin="a", title="test", art="Starport/art", types="Starport/preview/Port/types.json",
                          out=relative, directory="game/project", buildId=None, contentPin=None,
                          width=1080, height=1800, passive=True, divisor=2, phaseX=0, phaseY=0, separate=False)
            path = folder / "input.json"
            save(path, config)
            book = dict(case="order", game="Starport", profile="preview", files={folder.name+"/input.json": digest(path)})
            start = dict(passive=True, divisor=2, phaseX=0, phaseY=0, separate=True, scaled=True)
            observed = dict(start=start, title="test", case="Port", canvas=[1080, 1800])
            check_options(folder, book, observed, model, {})
            for bad in (dict(start, phaseY=1), dict(start, separate=False), dict(start, scaled=False)):
                with self.assertRaises(ValueError):
                    check_options(folder, book, dict(observed, start=bad), model, {})


class Trials(unittest.TestCase):
    def test_pin_mismatch_refused_before_any_process_or_window(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ("build", "matrix/RuntimeSDK", "agent"):
                (root / name).mkdir(parents=True)
            sdk = root / "matrix/RuntimeSDK"
            (sdk / "Authoring").mkdir()
            save(sdk / "Authoring/authoring.json", {})
            save(sdk / "runtime-sdk.json", dict(installPin=digest(sdk / "Authoring/authoring.json")))
            save(root / "build/build.json", dict(runtimePin=digest(sdk / "runtime-sdk.json")))
            save(root / "agent/agent-sdk.json", dict(authoringPin="0"*64))
            args = SimpleNamespace(build=root / "build", matrix=root / "matrix", out=root / "out",
                                   work=root / "work", agent=root / "agent/nova_agent.py",
                                   agent_pin=digest(root / "agent/agent-sdk.json"),
                                   build_pin=digest(root / "build/build.json"))
            with patch("subprocess.run") as launch:
                with self.assertRaisesRegex(ValueError, "Authoring"):
                    record(args)
                launch.assert_not_called()
            self.assertFalse(args.work.exists() or args.out.exists())

    def test_zip_byte_order_and_pins(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "一号"
            source.mkdir()
            for name in ("Starfall.exe", "delivery/catalog.json", "runtime/host/fxr/10.0.16/hostfxr.dll"):
                (source / name).parent.mkdir(exist_ok=True, parents=True)
                (source / name).write_bytes(b"fixture")
            settings = config("Starfall", {"config": {"firstGuid": 2**63 - 1}},
                              dict(contentRevision="zeros", buildId="test"))
            save(source / "play.json", settings)
            save(source / "trial.json", dict(game="Starfall", profile="development-trial", files=inventory(source)))
            package = root / "Starfall-S3-win-x64.zip"
            first = archive(source, package, "Starfall")
            self.assertEqual(first["pin"], archive(source, root / "second.zip", "Starfall")["pin"])
            rec = dict(archive=first, manifest=digest(source / "trial.json"))
            folder, _, _ = extract(root, rec, "Starfall", root / "解压 副本")
            self.assertEqual(json.loads((folder / "play.json").read_bytes()), settings)
            with self.assertRaises(ValueError):
                extract(root, dict(rec, archive=dict(first, pin="0"*64)), "Starfall", root / "bad")
            with ZipFile(package, "a") as z:
                z.writestr("Starfall/../foreign", b"fixture")
            forged = dict(first, pin=digest(package), files=first["files"] + 1)
            with self.assertRaisesRegex(ValueError, "archive path"):
                extract(root, dict(rec, archive=forged), "Starfall", root / "bad")
            self.assertFalse((root / "bad").exists())


if __name__ == "__main__":
    unittest.main()
