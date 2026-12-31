"""LBSHIP-04. Exercise Android staging, extraction, and offline inventory without a device."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

import run_native_activity_contracts as native
import verify_apk
from test_android_platform import _fake_arm64_elf

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder.platform_android import _stage_assets


def digest(data):
    return hashlib.sha256(data).hexdigest()


class SingleContentTests(unittest.TestCase):
    def test_staging_and_inventory(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "input"
            (src / "p").mkdir(parents=True)
            (src / "p/sources.json").write_bytes(b"{}")
            (src / "p/catalog.json").write_bytes(b"{}")
            (src / "p/delivery.json").write_bytes(b'{"packs":{"startup":{"file":"startup.pack"}}}')
            with self.assertRaises(FileNotFoundError):
                _stage_assets(src, root / "missing")
            (src / "p/startup.pack").write_bytes(b"NPK1")
            staged = root / "staged"
            _stage_assets(src, staged)
            files = {p.relative_to(staged).as_posix(): digest(p.read_bytes())
                     for p in staged.rglob("*") if p.is_file()}
            self.assertEqual(set(files), {"p/delivery.json", "p/catalog.json", "p/startup.pack"})

            build = digest(b"android-offline")
            pin = files["p/delivery.json"]
            receipt = dict(schema="nova.platform.app.v1", target="android", backend="gles3", profile="development",
                           language="native", linked=True, entry="NovaGame.apk", buildId=build,
                           content={"p": {"delivery": pin}}, files=files)
            apk = root / "app/NovaGame.apk"
            apk.parent.mkdir()
            with zipfile.ZipFile(apk, "w") as archive:
                archive.writestr("lib/arm64-v8a/libnova_android_host.so",
                                 _fake_arm64_elf([build.encode(), pin.encode()]))
                for name in files:
                    archive.write(staged / name, "assets/" + name)

            def verify():
                files["NovaGame.apk"] = digest(apk.read_bytes())
                data = json.dumps(receipt).encode()
                (root / "receipt.json").write_bytes(data)
                return verify_apk.verify_package(root, digest(data))

            self.assertEqual(verify()["status"], "PASSED_OFFLINE_ONLY")
            files["p/onDemand.pack"] = digest(b"missing")
            with self.assertRaisesRegex(verify_apk.AndroidVerifyError, "APK missing"):
                verify()
            del files["p/onDemand.pack"]
            with zipfile.ZipFile(apk, "a") as archive:
                archive.writestr("assets/q/startup.pack", b"unexpected")
            with self.assertRaisesRegex(verify_apk.AndroidVerifyError, "unexpected Android content"):
                verify()

    def test_native_activity_extracts_selected_slots(self):
        with tempfile.TemporaryDirectory(prefix="nova-android-slots-") as tmp:
            root = Path(tmp)
            try:
                kind, compiler, env = native._discover_compiler(root)
            except RuntimeError as error:
                if str(error).startswith("No supported C++20 host compiler found"):
                    self.skipTest(str(error))
                raise
            shims = root / "shims"
            stubs = native._write_shims(shims)
            for single in (True, False):
                case = root / ("single" if single else "mixed")
                case.mkdir()
                wrapper = case / "selected.cpp"
                flags = "#define NOVA_ANDROID_NO_DEMAND_P\n"
                if single:
                    flags += "#define NOVA_ANDROID_NO_Q\n"
                wrapper.write_text(flags + '#include "native_activity.cpp"\n', encoding="utf-8")
                exe = case / ("activity.exe" if os.name == "nt" else "activity")
                native._compile(kind, compiler, env, sources=[native.TEST_SOURCE, wrapper, stubs],
                                includes=[shims, native.NATIVE_ACTIVITY_SOURCE.parent],
                                out_exe=exe, obj_dir=case / "obj")
                subprocess.run([exe, "lifecycle", case], cwd=case, check=True, capture_output=True, timeout=30)
                content = case / "nova_content"
                expected = {"p/delivery.json", "p/catalog.json", "p/startup.pack"}
                if not single:
                    expected.update(("q/delivery.json", "q/catalog.json", "q/startup.pack", "q/onDemand.pack"))
                self.assertEqual({p.relative_to(content).as_posix() for p in content.rglob("*") if p.is_file()},
                                 expected)


if __name__ == "__main__":
    unittest.main()
