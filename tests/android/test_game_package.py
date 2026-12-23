"""Host-only negative checks for the Android game delivery boundary."""
import json
from pathlib import Path
import re
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "shells/android"))
import package_game as game


class AndroidGamePackageTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.root = Path(temp.name)
        self.addCleanup(temp.cleanup)

    def archive(self, name="game.apk", library=None, extra=None):
        out = self.root / name
        bundle = name.endswith(".aab")
        prefix = "base/" if bundle else ""
        with zipfile.ZipFile(out, "w") as z:
            z.writestr(library or prefix + "lib/arm64-v8a/" + game.LIB, b"binary")
            z.writestr("base/dex/classes.dex" if bundle else "classes.dex", b"Lcom/novaengine/game/GameActivity;")
            if extra:
                z.writestr(extra, b"extra")
        return out

    def test_three_archive_layouts(self):
        for name in ("game.apk", "game.aab", "universal.apk"):
            with self.subTest(name=name):
                path = self.archive(name)
                result = game.audit_archive(path, game.digest(b"binary"))
                self.assertEqual(result, game.digest(path.read_bytes()))

    def test_official_spine_receipt_bound_to_export_binary_and_lock(self):
        report = self.root / "native_build.json"
        meta = dict(buildId="example", nativePackageSha256="c" * 64)
        self.assertIsNone(game.verify_native_receipt(None, meta, "GLES3", "manifest", "binary"))
        receipt = dict(meta, nativeInputsVerified=False, target="android", backend="GLES3",
                       manifestSha256="manifest", binarySha256="binary", requireOfficialSpineVendor=True,
                       spineVendorCommit=game.SPINE_COMMIT, spineCppSha256=game.SPINE_CPP_SHA256,
                       spineLicenseSha256=game.SPINE_LICENSE_SHA256)
        meta.update(presentationFeatures=dict(spineEnabled=True, officialSpineVendorAdmitted=True,
                                              spineRuntimeMode="OfficialSpineCpp42"),
                    presentationProfile=dict(spine=dict(enabled=True, required=True, officialVendorAdmitted=True,
                                                        runtimeVersion="4.2.43", runtimeMode="OfficialSpineCpp42")),
                    thirdPartyLicenses=[dict(name="spine-cpp", license="fixture")])
        with self.assertRaisesRegex(ValueError, "native-build"):
            game.verify_native_receipt(None, meta, "GLES3", "manifest", "binary")

        def verify(data):
            report.write_text(json.dumps(data), encoding="utf-8")
            return game.verify_native_receipt(report, meta, "GLES3", "manifest", "binary")

        self.assertEqual(verify(receipt), game.digest(report.read_bytes()))
        lock = dict(toolchainLockSha256="d" * 64, toolchainTarget=dict(abi="arm64-v8a"))
        meta.update(lock)
        with self.assertRaisesRegex(ValueError, "toolchain"):
            verify(receipt)
        receipt.update(lock, nativeInputsVerified=True)
        self.assertEqual(verify(receipt), game.digest(report.read_bytes()))
        for field in receipt:
            with self.subTest(field=field), self.assertRaises(ValueError):
                verify({**receipt, field: "mismatch"})

    def test_wrong_abi_and_second_driver(self):
        for path in (self.archive("game.apk", library="lib/armeabi-v7a/" + game.LIB),
                     self.archive("game.aab", extra="base/lib/arm64-v8a/another.so")):
            with self.assertRaisesRegex(ValueError, "native libraries"):
                game.audit_archive(path, game.digest(b"binary"))

    def test_universal_native_byte_mismatch(self):
        with self.assertRaisesRegex(ValueError, "differs"):
            game.audit_archive(self.archive("universal.apk"), game.digest(b"different"))

    def test_native_driver_isolation(self):
        elf = bytearray(64)
        elf[:6] = b"\x7fELF\x02\x01"
        elf[16:20] = b"\x03\x00\xb7\x00"
        for backend, driver in (("GLES3", "libvulkan.so"), ("Vulkan", "libEGL.so")):
            with self.assertRaisesRegex(ValueError, "dependencies"):
                game.validate_elf(elf, backend, f"Shared library: [{driver}]", b"", b"")
        with self.assertRaisesRegex(ValueError, "JNI"):
            game.validate_elf(elf, "Vulkan", "Shared library: [libvulkan.so]", b"", b"")
        elf[18] = 0x3E
        with self.assertRaisesRegex(ValueError, "arm64"):
            game.validate_elf(elf, "Vulkan", "", b"", b"")

    def test_reject_legacy_attach_and_wrong_suffix(self):
        elf = bytearray(64)
        elf[:6] = b"\x7fELF\x02\x01"
        elf[16:20] = b"\x03\x00\xb7\x00"
        for name in "boot updateInsets detach shutdown lifecycle frame touch key back textGeneration textCaret editOperation".split():
            elf.extend(b"Java_com_novaengine_game_GameActivity_" + name.encode() + b"\0")
        def validate(symbol):
            data = elf + b"Java_com_novaengine_game_GameActivity_" + symbol + b"\0"
            return game.validate_elf(data, "Vulkan", "Shared library: [libvulkan.so]", b"", b"")
        self.assertEqual(validate(b"attachSurface"), ["libvulkan.so"])
        for symbol in (b"attach", b"attachSurfaceLegacy", b"attachSurface\0Java_com_novaengine_game_GameActivity_attach",
                       b"attachSurface\0Java_com_novaengine_game_GameActivity_editing",
                       b"attachSurface\0Java_com_novaengine_game_GameActivity_text"):
            with self.subTest(symbol=symbol), self.assertRaisesRegex(ValueError, "JNI"):
                validate(symbol)
        for source in (b"native boolean attach(", b"native boolean attachSurface(", b"native int attachSurface2("):
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "JNI"):
                game.validate_activity(source)

    def test_ime_generation_abi_and_exported_symbols(self):
        java = (ROOT / "templates/android/GameActivity.java.tmpl").read_bytes()
        for old, new in ((b"int updateInsets(", b"boolean updateInsets("),
                         (b"long textGeneration(", b"boolean editing("),
                         (b"long textGeneration(", b"int textGeneration("),
                         (b"long generation, float[] bounds", b"float[] bounds"),
                         (b"long generation, int operation", b"int operation"),
                         (b"int editOperation(", b"boolean text(")):
            with self.subTest(old=old, new=new), self.assertRaisesRegex(ValueError, "JNI"):
                game.validate_activity(java.replace(old, new))
        symbols = "".join(f"  3: 00000001 42 FUNC GLOBAL DEFAULT 11 {game.JNI_PREFIX}{name}\n"
                          for name in game.JNI_METHODS)
        game.validate_jni_exports(symbols)
        for changed in (symbols.replace("updateInsets", "legacyInsets"),
                        symbols.replace("editOperation", "text"), symbols.replace("DEFAULT 11", "DEFAULT UND"),
                        symbols.replace("GLOBAL", "LOCAL"), symbols + symbols.replace("textGeneration", "editing")):
            with self.assertRaisesRegex(ValueError, "JNI"):
                game.validate_jni_exports(changed)

    def test_bad_digest_and_traversal(self):
        (self.root / "input").write_bytes(b"abc")
        with self.assertRaisesRegex(ValueError, "mismatch"):
            game.checked(self.root, "input", game.digest(b"def"))
        with self.assertRaisesRegex(ValueError, "escapes"):
            game.checked(self.root, "../input", "")

    def test_templates_match_jni(self):
        base = ROOT / "templates/android"
        meta = json.loads((base / "template.json").read_bytes())
        self.assertEqual(set(meta["requiredFiles"]), set(game.FILES))
        self.assertEqual(meta["supportedAbis"], ["arm64-v8a"])
        java = (base / "GameActivity.java.tmpl").read_text(encoding="utf-8")
        game.validate_activity(java.encode())
        cpp = (ROOT / "shells/android/game/game_bridge.cpp").read_text(encoding="utf-8")
        self.assertEqual(set(re.findall(r"static native \w+ (\w+)\(", java)),
                         set(re.findall(r"Java_com_novaengine_game_GameActivity_(\w+)\(", cpp)))


if __name__ == "__main__":
    unittest.main()
