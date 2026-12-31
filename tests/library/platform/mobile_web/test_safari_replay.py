"""Offline Safari matrix controls. Synthetic fixtures do not supply device evidence."""
import contextlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import zipfile

import check_mobile_matrix as matrix
import run_ios_safari as safari
import test_ios_safari as fixtures
from test_mobile_matrix import _make_screenshot_bundle, _measured_rotation


class SafariReplayTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = root = Path(tmp.name)
        self.key = key = "web/shipping/native"
        self.server = mock.patch.object(safari, "start_pinned_server", side_effect=AssertionError)
        self.server.start()
        self.addCleanup(self.server.stop)
        _, assemble = fixtures.OfflineSafariAssemblyTests()._inputs(root, key)
        self.raw = [Path(assemble[assemble.index("--" + name) + 1])
                    for name in ("capture", "observations", "console")]
        capture, observed, console = self.raw
        frozen = root / "matrix.json"
        record = json.loads(frozen.read_bytes())
        archive = root / "packages" / "app.zip"
        archive.parent.mkdir()
        with zipfile.ZipFile(archive, "x") as package:
            for path in (root / "unpacked").rglob("*"):
                if path.is_file():
                    package.write(path, path.relative_to(root / "unpacked"))
        record["archives"] = {key: dict(file=archive.name, size=archive.stat().st_size,
                                        sha256=fixtures._sha(archive.read_bytes()))}
        pin = fixtures._write_json(frozen, record)
        assemble[assemble.index("--matrix-pin") + 1] = pin

        # Use the small screenshot fixture's CSS pixel grid throughout the synthetic trace.
        samples = _measured_rotation(safari.BROWSER_TARGET)
        for path in (capture, observed):
            item = json.loads(path.read_bytes())
            item["matrixPin"] = pin
            if path == observed:
                item["observation"]["rotation"] = samples
            fixtures._write_json(path, item)
        events = safari.parse_nova_web_console_lines(console.read_text(encoding="utf-8"))
        sample = samples[0]
        for event in events:
            if event["event"] == "resize":
                sample = samples[1]
            for field in ("dpr", "width", "height", "cssWidth", "cssHeight"):
                if field in event:
                    event[field] = sample[field]
            if "clientX" in event:
                x, y = sample["width"] // 2, sample["height"] // 2
                event.update(left=sample["x"], top=sample["y"], x=x, y=y,
                             clientX=sample["x"] + x, clientY=sample["y"] + y)
        console.write_bytes("".join(f"NOVA_WEB {json.dumps(e)}\n" for e in events).encode())
        for name, path in zip(("capture", "observations", "console"), self.raw, strict=True):
            assemble[assemble.index("--" + name + "-pin") + 1] = fixtures._sha(path.read_bytes())
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(safari.main(assemble), 0)
        session = Path(assemble[-1])
        self.shots, _, manifest = _make_screenshot_bundle(
            root, pin, key, record["builds"][key], safari.BROWSER_TARGET,
        )
        manifest["sessionPin"] = fixtures._sha(session.read_bytes())
        fixtures._write_json(self.shots, manifest)
        self.base = ["--matrix", str(frozen), "--matrix-pin", pin, "--session", self._spec(session),
                     "--screenshots", self._spec(self.shots)]
        self.replay = ["--safari-replay", *map(self._spec, self.raw)]

    @staticmethod
    def _spec(path):
        return f"{path}={fixtures._sha(path.read_bytes())}"

    def _check(self, args, error=None):
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            code = matrix.main(args)
        if error:
            self.assertEqual(code, 1, stderr.getvalue())
            self.assertIn(error, stderr.getvalue())
            self.assertEqual(stdout.getvalue(), "")
            return
        self.assertEqual(code, 2, stderr.getvalue())
        report = json.loads(stdout.getvalue())
        self.assertEqual((report["verdict"], report["passedCells"], report["notRunCells"]), ("BLOCKED", 1, 7))
        return report["cells"]["ios-safari:" + self.key]

    def test_optional_replay_reports_only_checked_pins_and_keeps_missing_cells_blocked(self):
        expected = self._check(self.base)
        cell = self._check(self.base + self.replay)
        self.assertEqual(cell.pop("safariReplay"), {
            "deviceExecution": "not_run",
            "capturePin": fixtures._sha(self.raw[0].read_bytes()),
            "observationsPin": fixtures._sha(self.raw[1].read_bytes()),
            "consolePin": fixtures._sha(self.raw[2].read_bytes()),
            "sessionPin": expected["session"]["sessionPin"],
            "manifestPin": expected["screenshots"]["manifestPin"],
        })
        self.assertEqual(cell, expected)

    def test_stale_original_pins_and_recovery(self):
        for path in self.raw:
            with self.subTest(path=path):
                raw = path.read_bytes()
                path.write_bytes(raw + b"\n")
                self._check(self.base + self.replay, "Safari replay failed")
                path.write_bytes(raw)
        self._check(self.base + self.replay)

    def test_missing_desktop_zip_is_a_hard_error_even_with_valid_raw_pins(self):
        (self.root / "packages" / "app.zip").unlink()
        self._check(self.base + self.replay, "app.zip")

    def test_semantically_identical_reformatted_session_is_not_the_assembled_file(self):
        session = self.root / "assembled.json"
        session.write_bytes(session.read_bytes() + b"\n")
        self.base[5] = self._spec(session)
        item = json.loads(self.shots.read_bytes())
        item["sessionPin"] = fixtures._sha(session.read_bytes())
        fixtures._write_json(self.shots, item)
        self.base[-1] = self._spec(self.shots)
        self._check(self.base)
        self._check(self.base + self.replay, "Safari replay sessionPin mismatch")

    def test_independently_repinned_inputs_must_regenerate_the_exact_session(self):
        observed = self.raw[1]
        item = json.loads(observed.read_bytes())
        item["environment"]["maxTouchPoints"] += 1
        fixtures._write_json(observed, item)
        self.replay[2] = self._spec(observed)
        self._check(self.base + self.replay, "Safari replay sessionPin mismatch")
        item["syntheticControlOnly"] = True
        fixtures._write_json(observed, item)
        self.replay[2] = self._spec(observed)
        self._check(self.base + self.replay, "synthetic controls")

    def test_repinned_console_must_pass_touch_validation_before_session_comparison(self):
        console = self.raw[2]
        events = safari.parse_nova_web_console_lines(console.read_text(encoding="utf-8"))
        next(e for e in reversed(events) if e["event"] == "pointerdown")["clientX"] += 10
        console.write_bytes("".join(f"NOVA_WEB {json.dumps(e)}\n" for e in events).encode())
        self.replay[3] = self._spec(console)
        self._check(self.base + self.replay, "disagrees with floor")

    def test_replay_needs_one_matching_pair_and_explicit_session_binding(self):
        self._check(self.base[:-2] + self.replay, "requires matching --screenshots")
        self._check(self.base[:4] + self.base[6:] + self.replay, "requires matching --session")
        self._check(self.base + self.replay * 2, "duplicate Safari replay")
        item = json.loads(self.shots.read_bytes())
        del item["sessionPin"]
        fixtures._write_json(self.shots, item)
        self.base[-1] = self._spec(self.shots)
        self._check(self.base)
        self._check(self.base + self.replay, "requires sessionPin")
        item["sessionPin"] = "0" * 64
        fixtures._write_json(self.shots, item)
        self.base[-1] = self._spec(self.shots)
        self._check(self.base + self.replay, "screenshot sessionPin mismatch")

    def test_screenshot_bytes_and_presentations_are_rechecked(self):
        item = json.loads(self.shots.read_bytes())
        png = self.root / item["shots"][0]["file"]
        original = png.read_bytes()
        png.write_bytes(original + b"\0")
        self._check(self.base + self.replay, "screenshot manifest verification failed")
        png.write_bytes(original)
        item["shots"][0]["frame"] += 1
        fixtures._write_json(self.shots, item)
        self.base[-1] = self._spec(self.shots)
        self._check(self.base + self.replay, "disagrees with present frame")


if __name__ == "__main__":
    unittest.main()
