"""Synthetic Debug fixtures for LBPORT-04. No Android tools or device required."""
import contextlib
import importlib.util
import io
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock
import zipfile


spec = importlib.util.spec_from_file_location("probe_apk", Path(__file__).with_name("check_probe_apk.py"))
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)

PACKAGE = "org.novaengine.lbport04.run0123456789ab"
DLLS = ("Mono.Android.Runtime.dll", "Mono.Android.dll", "System.Private.CoreLib.dll", "NovaAndroid.dll")
FILES = {name: b"MZ" + name.encode().ljust(62) for name in DLLS}
FILES["NovaAndroid.pdb"] = b"BSJBsample"


def xaba():
    names = [slot for name in DLLS for slot in (name, name[:-4] + ".ni.dll")]
    count = len(names)
    index = b"".join(struct.pack("<QIB", i, i // 2, (i // 2) % 2) for i in range(count * 2))
    header = struct.pack("<4s4I", b"XABA", 0x80010003, count, count * 2, len(index))
    strings = b"".join(struct.pack("<I", len(name)) + name.encode() for name in names)
    offset = len(header + index + strings) + count * 28
    descriptors, data = bytearray(), bytearray()
    for i, name in enumerate(DLLS):
        dll = FILES[name]
        pdb = FILES.get(name[:-4] + ".pdb", b"")
        descriptors += struct.pack("<5I36x", i, offset, len(dll), offset + len(dll) if pdb else 0, len(pdb))
        data += dll + pdb
        offset += len(dll) + len(pdb)
    return header + index + descriptors + strings + data


def elf(contents=b"data"):
    image = bytearray(384)
    image[:7] = b"\x7fELF\x02\x01\x01"
    struct.pack_into("<HHIQQQI6H", image, 16, 3, 183, 1, 0, 64, 128, 0, 64, 56, 1, 64, 3, 1)
    struct.pack_into("<II6Q", image, 64, 1, 4, 0, 0, 0, 128, 128, 16384)
    strings = b"\0names\0payload\0"
    image[320:320 + len(strings)] = strings
    struct.pack_into("<IIQQQQ", image, 192, 1, 3, 0, 0, 320, len(strings))
    struct.pack_into("<IIQQQQ", image, 256, 7, 1, 0, 0, len(image), len(contents))
    return bytes(image) + contents


def tool_output():
    return [
        "Verified using v3 scheme (APK Signature Scheme v3): true\nNumber of signers: 1\n"
        "Signer #1 certificate DN: CN=Android Debug, O=Android, C=US\n"
        "Signer #1 certificate SHA-256 digest: " + "a" * 64,
        "",
        f"package: name='{PACKAGE}' versionCode='1'\nminSdkVersion:'29'\ntargetSdkVersion:'36'\n"
        "application-debuggable\nnative-code: 'arm64-v8a'\n"
        "launchable-activity: name='org.novaengine.lbport04.MainActivity'",
        "Library soname: [libnova_transport.so]\nShared library: [libc.so]\n"
        "Shared library: [libm.so]\nShared library: [libdl.so]",
        "\n".join("000001 T " + name for name in sorted(probe.EXPORTS)),
    ]


class FormatTests(unittest.TestCase):
    def test_debug_store_roundtrip_and_malformed_tables(self):
        data = xaba()
        self.assertEqual(probe.assemblies(probe.payload(elf(data))),
                         {name: probe.digest(buf) for name, buf in FILES.items()})
        desc = 20 + 4 * len(DLLS) * 13
        for label, pos in (("version", 4), ("index", 28), ("ignored", 32),
                           ("slot", desc), ("extent", desc + 4), ("placeholder", desc + 28),
                           ("symbol offset", desc + 3 * 56 + 12),
                           ("DLL", data.index(b"MZ")), ("PDB", data.index(b"BSJB"))):
            damaged = bytearray(data)
            damaged[pos] ^= 1
            with self.subTest(label=label), self.assertRaises(ValueError):
                probe.assemblies(damaged)
        for bad in (data[:-1], data + b"extra", data.replace(b".ni.dll", b".xx.dll", 1)):
            with self.assertRaises(ValueError):
                probe.assemblies(bad)

    def test_elf_machine_alignment_and_named_section(self):
        image = elf(xaba())
        self.assertEqual(probe.elf_loads(image), [16384])
        for offset, value in ((18, 62), (54, 0), (80, 1), (112, 4096), (112, 20000)):
            bad = bytearray(image)
            struct.pack_into("<H", bad, offset, value)
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                probe.elf_loads(bad)
        for bad in (image[:-1], image.replace(b"payload", b"otherxx")):
            with self.assertRaises(ValueError):
                probe.payload(bad)
        overlap = bytearray(image)
        struct.pack_into("<Q", overlap, 256 + 24, 320)
        with self.assertRaisesRegex(ValueError, "overlapping"):
            probe.payload(overlap)

    def test_external_tool_rejections(self):
        for index, before, after in ((0, "true", "false"), (0, "signers: 1", "signers: 2"),
                                     (2, "'29'", "'28'"), (2, PACKAGE, PACKAGE + "other"),
                                     (2, "MainActivity", "OtherActivity"), (3, "libdl.so", "libc++.so"),
                                     (4, "NovaProbeDispatch", "NovaProbeOther")):
            outputs = tool_output()
            outputs[index] = outputs[index].replace(before, after)
            with self.subTest(field=before), mock.patch.object(probe, "tool", side_effect=outputs):
                with self.assertRaises(ValueError):
                    probe.check_tools(Path("x"), Path("y"), PACKAGE, Path(), Path(), Path())
        with mock.patch.object(probe.subprocess, "run", return_value=mock.Mock(returncode=1, stderr="bad")):
            with self.assertRaisesRegex(ValueError, "rejected"):
                probe.tool("zipalign")


class ProbeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "独立 Run"
        self.obj = self.root / probe.OBJ
        self.stage = self.obj / "android/assets/arm64-v8a"
        self.stage.mkdir(parents=True)
        for name, raw in FILES.items():
            (self.stage / name).write_bytes(raw)
            if name.startswith("NovaAndroid."):
                (self.obj / name).write_bytes(raw)
        self.native = self.root / probe.ABI / probe.TRANSPORT
        self.native.parent.mkdir()
        self.native.write_bytes(elf(b"probe"))
        self.apk = self.root / f"android/bin/Debug/net10.0-android/android-arm64/{PACKAGE}-Signed.apk"
        self.apk.parent.mkdir(parents=True)
        self.entries = {"AndroidManifest.xml": b"binary", "classes.dex": b"dex",
                        "lib/arm64-v8a/libcoreclr.so": elf(b"coreclr"),
                        "lib/arm64-v8a/libmonodroid.so": elf(b"android"),
                        "lib/arm64-v8a/" + probe.TRANSPORT: self.native.read_bytes(),
                        "lib/arm64-v8a/" + probe.STORE: elf(xaba())}
        self.write_apk()

    def write_apk(self):
        with zipfile.ZipFile(self.apk, "w") as z:
            for name, data in self.entries.items():
                z.writestr(name, data)
        self.doc = dict(package=PACKAGE, apk=self.apk.relative_to(self.root).as_posix(),
                        bytes=self.apk.stat().st_size, sha256=probe.file_hash(self.apk),
                        native=probe.file_hash(self.native))
        self.receipt = self.root / "build.json"
        self.receipt.write_text(json.dumps(self.doc))
        self.pin = probe.file_hash(self.receipt)

    def audit(self, runtime=None):
        with mock.patch.object(probe, "tool", side_effect=tool_output()):
            return probe.verify(self.root, self.pin, Path(), Path(), Path(), runtime)

    def test_whole_apk_and_runtime_digests(self):
        result = self.audit()
        self.assertEqual(result["status"], "PASSED_OFFLINE_ONLY")
        self.assertEqual(result["deviceExecution"], "not_run")
        self.assertIsNone(result["runtimeArchivePins"])
        packs = []
        for member, name in probe.RUNTIME_FILES.items():
            package = self.root / (name + ".nupkg")
            with zipfile.ZipFile(package, "w") as z:
                z.writestr(member, FILES[name] if name in FILES else self.entries["lib/arm64-v8a/" + name])
            packs.append((package, probe.file_hash(package)))
        self.assertEqual(len(self.audit(packs)["runtimeArchivePins"]), 3)
        with self.assertRaisesRegex(ValueError, "all three"):
            self.audit(packs[:-1])
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            self.audit([(packs[0][0], "0" * 64)])
        with zipfile.ZipFile(package, "w") as z:
            z.writestr(member, b"other")
        with self.assertRaisesRegex(ValueError, "runtime bytes"):
            self.audit([(package, probe.file_hash(package))])

    def test_inventory_abi_and_transport(self):
        for name, value in (("lib/arm64-v8a/libcoreclr.so", None),
                            ("lib/arm64-v8a/libnova_transport.so", elf(b"other")),
                            ("lib/arm64-v8a/libnova_android_host.so", elf()),
                            ("lib/x86_64/libtest.so", elf()), ("assets/p/startup.pack", b"x"),
                            ("CLASSES.DEX", b"duplicate")):
            with self.subTest(name=name), mock.patch.dict(self.entries):
                if value is None:
                    del self.entries[name]
                else:
                    self.entries[name] = value
                self.write_apk()
                with self.assertRaises(ValueError):
                    self.audit()

    def test_compiler_outputs_and_staged_bytes_must_match(self):
        for folder in (self.obj, self.stage):
            for name in ("NovaAndroid.dll", "NovaAndroid.pdb"):
                path = folder / name
                path.write_bytes(b"changed")
                with self.subTest(path=path), self.assertRaisesRegex(ValueError, "mismatch"):
                    self.audit()
                path.write_bytes(FILES[name])
        (self.stage / "extra.dll").write_bytes(b"extra")
        with self.assertRaisesRegex(ValueError, "inventory"):
            self.audit()

    def test_receipt_rejected_before_tool_invocation(self):
        with mock.patch.object(probe, "tool") as tool:
            for field, value in (("apk", "../other.apk"), ("package", "unrelated"), ("bytes", 0),
                                 ("sha256", "0" * 64), ("native", "1" * 64)):
                self.receipt.write_text(json.dumps(self.doc | {field: value}))
                with self.subTest(field=field), self.assertRaises(ValueError):
                    probe.verify(self.root, probe.file_hash(self.receipt), Path(), Path(), Path())
            with contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertEqual(probe.main(["--run", str(self.root), "--pin", self.pin,
                                             "--java", ".", "--ndk", ".", "--build-tools", "."]), 1)
            self.assertEqual(json.loads(output.getvalue())["status"], "REJECTED")
            tool.assert_not_called()


if __name__ == "__main__":
    unittest.main()
