"""Offline checks on the recovery build inputs. Does not run the game."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import build
from materials import digest, inventory, write


class RecoveryBuildTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        root = Path(scratch.name)
        self.base = root / "original"
        self.out = root / "build"
        self.replacements = root / "recovery"

        def put(name, data):
            target = self.base / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            return digest(target)

        self.replacements.mkdir()
        for name in build.NATIVE:
            put("kit/" + name, b"original")
            (self.replacements / Path(name).name).write_bytes(b"recovery")
        put("kit/src/windows/hidden_window.cpp", b"original")
        put("kit/sdk/graphics/dev/lib/nova_graphics.lib", b"trace")
        sdk = write(self.base / "sdk.json", inventory(self.base / "kit/sdk"))
        kit = write(self.base / "kit/kit.json", dict(files=inventory(self.base / "kit"), sdkSha256=sdk))
        content = {}
        for slot in ("p", "q"):
            put(f"package/app/{slot}/startup.pack", slot.encode())
            content[slot] = dict(delivery=put(f"package/app/{slot}/delivery.json", slot.encode()))
        files = inventory(self.base / "package/app")
        project = {"project.h": put("game/project.h", b"textures")}
        receipt = write(self.base / "package/receipt.json", dict(files=files, inputs=dict(kit=kit, project=project)))
        self.pin = write(self.base / "report.json", dict(task="RFOBS-02-BUILD", variant="original",
                         trace=dict(kit=kit, sdk=sdk), receipt=receipt, content=content, files=files))
        self.tools = {p: digest(p) for p in self.replacements.iterdir()}

    def test_separate_copies_and_exact_replacements(self):
        before = inventory(self.base)
        kit, slots, report = build.materialize(self.base, self.pin, self.out)
        with patch.object(build, "HERE", self.replacements):
            trace = build.seal(kit, self.out, self.tools)
        self.assertEqual(inventory(self.base), before)
        self.assertNotEqual(trace["kit"], report["trace"]["kit"])
        self.assertEqual(trace["sdk"], report["trace"]["sdk"])
        self.assertEqual(set(trace["changed"]), set(build.NATIVE))
        for key, (path, pin) in slots.items():
            self.assertEqual(pin, report["content"][key]["delivery"])
            self.assertEqual(inventory(path), inventory(self.base / "package/app" / key))

    def test_bad_report_and_changed_alternate(self):
        with self.assertRaisesRegex(ValueError, "input pin mismatch"):
            build.materialize(self.base, "0" * 64, self.out)
        self.assertFalse(self.out.exists())
        (self.base / "package/app/q/startup.pack").write_bytes(b"p")
        with self.assertRaisesRegex(ValueError, "source changed"):
            build.materialize(self.base, self.pin, self.out)
        self.assertFalse((self.out / "report.json").exists())

    def test_sdk_change_rejected(self):
        (self.base / "kit/sdk/graphics/dev/lib/nova_graphics.lib").write_bytes(b"replacement")
        with self.assertRaisesRegex(ValueError, "source changed"):
            build.materialize(self.base, self.pin, self.out)

    def test_additional_kit_edit_rejected(self):
        kit, _, _ = build.materialize(self.base, self.pin, self.out)
        (self.out / "kit/src/windows/hidden_window.cpp").write_bytes(b"modified")
        with patch.object(build, "HERE", self.replacements), self.assertRaisesRegex(ValueError, "two replacement"):
            build.seal(kit, self.out, self.tools)
        self.assertFalse((self.out / "kit/kit.json").exists())

    def test_preserve_existing_file(self):
        existing = self.base / "game/project.h"
        with self.assertRaises(FileExistsError):
            build.copy_pinned(self.base / "sdk.json", existing, "0" * 64)
        self.assertEqual(existing.read_bytes(), b"textures")

    def test_host_requires_runtime_files(self):
        project = self.replacements / "Recovery.csproj"
        project.write_bytes(b"project")

        def incomplete(out, label, *args, cwd):
            self.assertEqual(cwd, out / "host-src")
            self.assertEqual(label, "build-host")
            (out / "host").mkdir()
            (out / "host/Recovery.dll").write_bytes(b"dll")

        with patch.object(build, "HOST", (project,)), self.assertRaisesRegex(ValueError, "incomplete"):
            build.build_host(self.out, incomplete, "dotnet", {project: digest(project)})
        self.assertFalse((self.out / "report.json").exists())


if __name__ == "__main__":
    unittest.main()
