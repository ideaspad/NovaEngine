"""RFOBS-02 build safeguards. No compiler or GPU necessary."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import build
from materials import BASE_DELIVERY, checked, digest, inventory, write


class ObserverBuildTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)

    def test_anchor_once_and_line_endings(self):
        path = self.root / "frame.cpp"
        path.write_bytes(b"header\r\nsite\r\n")
        build.replace_once(path, "site", "A\nB")
        self.assertEqual(path.read_bytes(), b"header\r\nA\r\nB\r\n")
        path.write_bytes(b"site site")
        for old in ("site", "not_here"):
            with self.assertRaisesRegex(ValueError, "ambiguous"):
                build.replace_once(path, old, "x")
        self.assertEqual(path.read_bytes(), b"site site")

    def test_changed_pins_and_existing_outputs(self):
        path = self.root / "kit.json"
        pin = write(path, {"original": True})
        self.assertTrue(checked(path, pin)["original"])
        with self.assertRaises(FileExistsError):
            write(path, {})
        path.write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            checked(path, pin)

    def test_no_unplanned_changes(self):
        base = self.root / "kit"
        bases = ["src/windows/CMakeLists.txt", "src/windows/Game.csproj", "src/shared/frame.cpp",
                 "sdk/graphics/dev/lib/nova_graphics.lib", "sdk/runtime/lib/nova_runtime.lib"]
        for name in bases:
            path = base / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"ordinary")
        original = dict(files=inventory(base))
        for name in bases:
            (base / name).write_bytes(b"modified")
        with patch.object(build, "NATIVE", ()):
            with self.assertRaisesRegex(ValueError, "unplanned"):
                build.seal_kit(self.root, original)
            (base / bases[-1]).write_bytes(b"ordinary")
            sealed = build.seal_kit(self.root, original)
            self.assertEqual(set(sealed["changed"]), set(bases[:-1]))

    def test_no_trace_and_content_mix(self):
        root = self.root / "package"
        (root / "app").mkdir(parents=True)
        (root / "work").mkdir()
        image = root / "app/NovaGame.exe"
        image.write_bytes(b"test")
        link = root / "work/link.map"
        trace = {"kit": "trace", "sdk": "development"}
        slots = {"p": (None, BASE_DELIVERY), "q": (None, "second")}
        receipt = dict(target="windows", profile="development", language="managed", backend="d3d12",
                       buildId="probe", inputs={"kit": "trace", "sdkSha256": "development"},
                       files=inventory(root / "app"), map=link.name,
                       content={k: dict(delivery=p, contentRevision=k, compatibility="same")
                                for k, (_, p) in slots.items()})

        def verify():
            path = root / "receipt.json"
            receipt["mapSha256"] = digest(link)
            path.unlink(missing_ok=True)
            result = dict(receipt=write(path, receipt), buildId="probe")
            return build.verify_package(root, result, slots, trace)

        link.write_bytes(b"Draw")
        with self.assertRaisesRegex(ValueError, "DrawObserved"):
            verify()
        link.write_bytes(b"DrawObserved")
        self.assertEqual(verify(), receipt)
        receipt["content"]["q"]["contentRevision"] = "p"
        with self.assertRaisesRegex(ValueError, "unusable content"):
            verify()
        image.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "files changed"):
            verify()


if __name__ == "__main__":
    unittest.main()
