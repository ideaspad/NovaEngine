"""CPU-only checks for pinned input selection and delegation. No game processes."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import recover
import run


class RouteTests(unittest.TestCase):
    def setUp(self):
        home = TemporaryDirectory()
        self.addCleanup(home.cleanup)
        self.home = Path(home.name) / "新 批次"
        self.home.mkdir()
        self.cfg = dict(sdkPin="sdk", trustPin="key", sealUtc="utc", dotnet="net",
                        issuer="issuer", trust="spki")
        self.receipt = dict(sdkPin="sdk", trustPin="key", sealedUtc="utc")
        self.matrix = {game: {} for game in run.GAMES.values()}
        for name, (game, profile) in run.ROUTES.items():
            self.matrix[game][profile] = dict(app=str(self.home / name),
                                               candidate=str(self.home / (name + "-B")),
                                               manifestPin=name + "B", aManifestPin=name + "A")
        self.pub = self.home / "public.json"

    def put(self, file, value):
        path = self.home / file
        path.write_text(json.dumps(value), encoding="utf8")
        return run.digest(path)

    def inventory(self):
        self.cfg["receipt"] = str(self.home / "receipt.json")
        self.cfg["receiptPin"] = self.put("receipt.json", self.receipt)
        self.cfg["matrixPin"] = self.put("matrix.json", self.matrix)
        return self.put("public.json", self.cfg)

    def test_content_and_origin(self):
        pin = self.inventory()
        self.assertEqual(run.release(self.pub, pin), (self.cfg, self.receipt, self.matrix))
        for name in ("matrix.json", "receipt.json", "public.json"):
            self.put(name, {})
            with self.assertRaisesRegex(ValueError, "different input"):
                run.release(self.pub, pin)
            self.inventory()
        self.receipt["sdkPin"] = "another"
        with self.assertRaisesRegex(ValueError, "different seal"):
            run.release(self.pub, self.inventory())

    def test_duplicate_keys(self):
        self.pub.write_bytes(b'{"a":0,"a":1}')
        with self.assertRaisesRegex(ValueError, "duplicate"):
            run.pinned(self.pub, run.digest(self.pub))

    def test_new_output(self):
        self.inventory()
        archive = self.home / "earlier"
        for folder in ["port_pack", "fall_pack-B", "earlier"]:
            with self.assertRaisesRegex(ValueError, "separate"):
                run.separate(self.home / folder / "nested", self.matrix, archive)
        run.separate(self.home / "output", self.matrix, archive)

    def test_original_route_interfaces(self):
        pin = self.put("report.json", {"inputs": "A+B"})
        for route in run.ROUTES:
            launch, extra = run.commands(route, self.home, self.cfg, self.matrix)
            self.assertEqual(Path(launch[1]), self.home / route)
            self.assertEqual(Path(launch[3]), self.home / (route + "-B"))
            self.assertEqual(extra, ["--manifest-pin", "port_packA", "--trust-pin", "key"]
                             if route == "port_pack" else [])
            key = "sha256" if route == "fall_pack" else "pin"
            with patch.object(run, "invoke", return_value={key: pin}) as mock:
                run.verify_case(route, self.home, pin, extra, "A+B")
                expected = (["--out", self.home, "--verify", pin] if route == "fall_play" else
                            ["--verify", self.home, "--pin", pin])
                mock.assert_called_once_with(run.DESKTOP / route / "run.py", expected + extra)

    def test_changed_report(self):
        pin = self.put("report.json", {"inputs": "A+B"})

        def rewrite(*args):
            self.put("report.json", {"changed": True})
            return {"pin": pin}
        with patch.object(run, "invoke", side_effect=rewrite) as mock:
            with self.assertRaisesRegex(ValueError, "another trial"):
                run.verify_case("port_play", self.home, pin, [], "another")
            with self.assertRaisesRegex(ValueError, "replay mismatch"):
                run.verify_case("port_play", self.home, pin, [], "A+B")
            with self.assertRaisesRegex(ValueError, "different input"):
                run.verify_case("port_play", self.home, pin, [], "A+B")
            self.assertEqual(mock.call_count, 1)

    def test_mixed_faults(self):
        row = self.matrix["Starfall"]["preview"]
        fault = {"Starfall": dict(row, candidate=str(self.home),
                                  manifestPin=self.put("manifest.json", {}))}
        cmd = recover.recovery_args("Starfall", self.cfg, self.matrix, fault)
        self.assertEqual(cmd[-1], "port_playB")
        self.put("manifest.json", {"other": 1})
        with self.assertRaisesRegex(ValueError, "wrong C"):
            recover.recovery_args("Starfall", self.cfg, self.matrix, fault)
        fault["Starfall"]["manifestPin"] = row["manifestPin"]
        with self.assertRaisesRegex(ValueError, "mixed"):
            recover.recovery_args("Starfall", self.cfg, self.matrix, fault)

    def test_ineligible_history(self):
        fault = {"Starport": {"manifestPin": "failed-C"}}
        pins = dict(A="port_playA", B="port_playB", C="failed-C", X="fall_playB")
        evidence = dict(game="starport", input=dict(preflight=False, pins=pins))
        recover.check_previous(evidence, "Starport", self.matrix, fault)
        for field in pins:
            with patch.dict(pins, {field: "different"}), self.assertRaises(ValueError):
                recover.check_previous(evidence, "Starport", self.matrix, fault)
        evidence["input"]["preflight"] = True
        with self.assertRaises(ValueError):
            recover.check_previous(evidence, "Starport", self.matrix, fault)

    def test_desktop_reserved_and_required_pins(self):
        out = self.home / "new"
        for tool, action, arg, message, extra in (
            ("run", "live", "port_play", "exclusive-desktop", []),
            ("recover", "live", "Starport", "desktop", []),
            ("recover", "prepare", "Starfall", "desktop", ["--exclusive-desktop"]),
            ("recover", "unclaimed", "Starport", "badge", ["--exclusive-desktop"]),
            ("recover", "repair", "Starfall", "unclaimed",
             ["--exclusive-desktop", "--recovery", self.home, "--recovery-pin", "old"]),
        ):
            command = [sys.executable, "-I", "-B", "-S", "-X", "utf8",
                       Path(__file__).with_name(tool + ".py"), action, arg, "--out", out,
                       "--public", self.pub, "--pin", "different", *extra]
            result = subprocess.run(command, capture_output=True, encoding="utf8")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(message, result.stderr)
            self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
