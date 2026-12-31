"""Check Android SDK relocation. Pass --pair OUT_A OUT_B for two real build_sdk outputs."""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_sdk as sdk


def compare(left: Path, right: Path) -> dict:
    left, right = left.resolve(strict=True), right.resolve(strict=True)
    if left == right or (left / "sdk").samefile(right / "sdk"):
        raise ValueError("expected two Android SDK trees")
    pins = []
    for root in (left, right):
        inventory = sdk._inventory(root / "sdk")
        raw = (root / "sdk.json").read_bytes()
        pin = hashlib.sha256(raw).hexdigest()
        meta = json.loads((root / "sdk_meta.json").read_bytes())
        if not inventory or json.loads(raw) != inventory or meta["sdkPin"] != pin or meta["files"] != len(inventory):
            raise ValueError(f"SDK inventory mismatch in {root}")
        archives = [name for name in inventory if name.endswith(".a")]
        if not archives:
            raise ValueError("missing NDK archives")
        for name in archives:
            data = (root / "sdk" / name).read_bytes()
            if b".debug_info" not in data:
                raise ValueError(f"debug section missing in {name}")
            for prefix in (root, sdk.ROOT):
                if str(prefix).encode() in data or prefix.as_posix().encode() in data:
                    raise ValueError(f"absolute build path in {name}")
        pins.append((pin, sdk._sha(root / "sdk_meta.json")))
    if pins[0] != pins[1]:
        raise ValueError("Android SDKs differ after relocation")
    return {"sdkPin": pin, "sdkMetaPin": pins[0][1], "files": len(inventory),
            "archivesWithDebugInfo": len(archives), "deviceExecution": "not_run"}


class AndroidSDKRelocation(unittest.TestCase):
    def test_each_configure_includes_quoted_prefix_maps(self):
        with tempfile.TemporaryDirectory() as folder:
            base = Path(folder).resolve()
            out, ndk, vma = [base / name for name in ("应用 SDK", "工具 NDK", "内存分配 VMA")]
            for path in (ndk / "build/cmake/android.toolchain.cmake", vma / "vk_mem_alloc.h",
                         ndk / "shader-tools/windows-x86_64/glslc.exe", ndk / "shader-tools/linux-x86_64/glslc"):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            with mock.patch.object(sdk, "_run") as run, self.assertRaisesRegex(RuntimeError, "missing NovaResources"):
                sdk.build_android_sdk(out=out, ndk=ndk, vma=vma, jobs=2)
            calls = [call.args[2] for call in run.call_args_list if call.args[1].endswith("-cfg")]
            self.assertEqual(len(calls), 11)
            for args in calls:
                flags, = [x for x in args if x.startswith("-DCMAKE_CXX_FLAGS:STRING=")]
                self.assertIn("-fdebug-compilation-dir=.", flags)
                toolchain, = [x.split("=", 1)[1] for x in args if x.startswith("-DCMAKE_TOOLCHAIN_FILE=")]
                root = Path(toolchain).parents[2]
                if sys.platform == "win32":
                    self.assertTrue(str(root).isascii())
                    self.assertFalse(root.exists())
                else:
                    self.assertEqual(root, ndk)
                for path, label in ((out, "out"), (root, "ndk"), (vma, "vma"), (sdk.ROOT, "src")):
                    self.assertIn(f'"-ffile-prefix-map={path.as_posix()}=./{label}"', flags)

    def test_inventory_drift_stripping_and_build_root_are_rejected(self):
        def stage(root, data):
            (root / "sdk").mkdir(parents=True, exist_ok=True)
            (root / "sdk/module.a").write_bytes(data)
            raw = json.dumps(sdk._inventory(root / "sdk")).encode()
            (root / "sdk.json").write_bytes(raw)
            (root / "sdk_meta.json").write_text(json.dumps({"files": 1, "sdkPin": hashlib.sha256(raw).hexdigest()}))
        with tempfile.TemporaryDirectory() as folder:
            left, right = (Path(folder).resolve() / x for x in ("一 SDK", "二 SDK"))
            valid = b"archive .debug_info"
            stage(left, valid)
            for data, error in ((valid + b"changed", "differ"), (b"stripped", "debug section"),
                                (valid + right.as_posix().encode(), "absolute build path")):
                stage(right, data)
                with self.assertRaisesRegex(ValueError, error):
                    compare(left, right)
            stage(right, valid)
            with self.assertRaisesRegex(ValueError, "two Android"):
                compare(left, left)
            (right / "sdk/module.a").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "inventory"):
                compare(left, right)
            stage(right, valid)
            self.assertEqual(compare(left, right)["archivesWithDebugInfo"], 1)


if __name__ == "__main__":
    if "--pair" in sys.argv:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--pair", nargs=2, type=Path, required=True)
        print(json.dumps(compare(*parser.parse_args().pair), sort_keys=True))
    else:
        unittest.main()
