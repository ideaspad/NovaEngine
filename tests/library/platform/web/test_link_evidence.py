"""LLD map controls and independent WASM import/export checks for task 13."""
from hashlib import sha256
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import check_link_evidence as evidence


def link_map(managed=False):
    lines = ["    Addr      Off     Size Out     In      Symbol", "       -       40       60 CODE"]
    for i, symbol in enumerate(("NovaWebStart", "NovaWebTick", "NovaWebStop", "NovaLangBind")):
        if symbol == "NovaLangBind":
            origin = ("sdk/" if managed else "C:/Kit Root/sdk/language/lib/") + "libnova_language.a(language.cpp.o)"
        else:
            origin = "sdk/nova_web_bridge.a(host.cpp.o)" if managed else "CMakeFiles/nova.dir/host.cpp.o"
        head = f"       -       {0x48 + i * 16:x}        8"
        lines.extend([f"{head}         {origin}:({symbol})", f"{head}                 {symbol}"])
    return "\n".join(lines + ["       -       a0       20 DATA", ""])


class LinkTests(unittest.TestCase):
    def test_map_requires_paired_code_rows_from_correct_object(self):
        text = link_map()
        self.assertEqual(evidence.parse_map(text, "native")["NovaWebStart"]["offset"], 0x48)
        self.assertEqual(evidence.parse_map(link_map(True), "managed")["NovaLangBind"]["bytes"], 8)
        rows = text.splitlines()
        for bad in (
            link_map(True), text.replace("CODE", "DATA"), text.replace("host.cpp", "guest.cpp"),
            text.replace("NovaWebStart", "NovaWebStartCopy"), text.replace("NovaLangBind", "NovaLangBinD", 1),
            text.replace("48", "49", 1), text.replace("48", "58"), text.replace("48", "ff"),
            text.replace(" 8 ", " 0 "), text.replace(rows[3], ""), text + rows[3], text + rows[2],
            text.replace(rows[3], rows[3] + "\n" + "\n".join(rows[2:4])),
        ):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                evidence.parse_map(bad, "native")
        self.assertEqual(len(evidence.parse_map(text, "native")), 4)

    def test_pair_must_share_build_inputs(self):
        package = Path("build"), "a" * 64
        with patch.object(evidence, "inspect", side_effect=[({}, {"kit": "a"}), ({}, {"kit": "b"})]):
            with self.assertRaisesRegex(ValueError, "different kit"):
                evidence.capture(package, package)

    def test_real_wasm_tables_not_map_strings(self):
        # A valid module importing env.f, exporting the imported function as g.
        data = (b"\0asm\1\0\0\0\1\4\1\x60\0\0\2\x09\1\3env\1f\0\0"
                b"\7\5\1\1g\0\0\0\x0e\1xNovaWebStart")
        info = evidence.wasm_record(data, sha256(data).hexdigest())
        self.assertEqual(info["imports"], ["env.f"])
        self.assertEqual(info["exports"], ["g"])
        with self.assertRaises(ValueError):
            evidence.wasm_record(data + b"x", sha256(data).hexdigest())
        with self.assertRaises(ValueError):
            evidence.wasm_record(data[:-1], sha256(data[:-1]).hexdigest())

    def test_report_pin_does_not_replace_fresh_comparison(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "proof.json"
            proof = {"execution": "not_run"}
            pin = evidence.save(proof, path, [])
            evidence.replay(proof, path, pin)
            with self.assertRaises(ValueError):
                evidence.save(proof, path.parent / "other.json", [path.parent])
            with self.assertRaises(FileExistsError):
                evidence.save(proof, path, [])
            original = path.read_bytes()
            path.write_bytes(original.replace(b"not_run", b"passed"))
            for wrong in (pin, sha256(path.read_bytes()).hexdigest()):
                with self.assertRaises(ValueError):
                    evidence.replay(proof, path, wrong)
            path.write_bytes(original)
            evidence.replay(proof, path, pin)


if __name__ == "__main__":
    unittest.main()
