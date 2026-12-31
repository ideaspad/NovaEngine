"""The rebuilt-input opt-in must fail closed before optional historical branches can skip."""
from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
for folder in (HERE, HERE.parent / "platform"):
    if str(folder) not in sys.path:
        sys.path.insert(0, str(folder))
import historical_inputs as inputs
import run_historical_regressions as replay


class HistoricalInputsTests(unittest.TestCase):
    def setUp(self):
        environment = patch.dict(os.environ)
        environment.start()
        self.addCleanup(environment.stop)
        for name in inputs.WEB_ENV + inputs.ANDROID_ENV:
            os.environ.pop(name, None)
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def android_fixture(self):
        runs, tools = self.root / "runs", self.root / "tools"
        for pkg in inputs.ANDROID_PACKAGES:
            path = runs / pkg
            (path / "app").mkdir(parents=True)
            data = pkg.encode()
            (path / "app/NovaGame.apk").write_bytes(data)
            (path / "receipt.json").write_text(json.dumps({"files": {
                "NovaGame.apk": hashlib.sha256(data).hexdigest()}}), encoding="utf-8")
        (runs / "apk4-gles3-dm/src/project").mkdir(parents=True)
        for name in ("kit-3/kit.json", "kit-4/kit.json", "sdk-3/sdk.json",
                     *(f"content-1/{p}-{s}/current.json" for p in ("dev", "ship") for s in "pq")):
            (runs / name).parent.mkdir(parents=True)
            (runs / name).write_bytes(b"{}")
        for folder in ("jdk", "android-sdk", "dotnet"):
            (tools / folder).mkdir(parents=True)
            (tools / folder / "tool").write_bytes(b"binary")
        run_pin, tool_pin = inputs.android_inventory(runs, tools)
        os.environ.update(zip(inputs.ANDROID_ENV, (str(runs), run_pin, str(tools), tool_pin), strict=True))
        return runs, tools

    def test_original_defaults_have_no_implicit_redirect(self):
        self.assertEqual(inputs.web_inputs(), (Path("F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json"),
                         "7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1"))
        self.assertEqual(inputs.android_inputs(), (Path("F:/NovaRuns/LBSHIP04-android"),
                                                  Path("F:/NovaRuns/LBPORT-04-toolchain")))

    def test_incomplete_selection_is_an_error_even_when_empty(self):
        for keys, select in ((inputs.WEB_ENV, inputs.web_inputs), (inputs.ANDROID_ENV, inputs.android_inputs)):
            for key in keys:
                with self.subTest(key=key), patch.dict(os.environ, {key: ""}):
                    with self.assertRaisesRegex(ValueError, "incomplete"):
                        select()

    def test_web_pin_required_before_parse_and_archives_required_after(self):
        path = self.root / "matrix.json"
        path.write_bytes(b"not json")
        matrix, pin = inputs.WEB_ENV
        os.environ[matrix] = str(path)
        os.environ[pin] = "A" * 64
        with self.assertRaisesRegex(ValueError, "lowercase"):
            inputs.web_inputs()
        os.environ[pin] = "0" * 64
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            inputs.web_inputs()
        path.write_bytes(b'{"builds":{},"builds":{}}')
        os.environ[pin] = hashlib.sha256(path.read_bytes()).hexdigest()
        with self.assertRaisesRegex(ValueError, "duplicate"):
            inputs.web_inputs()
        from test_deployment import deploy

        report = deploy(self.root, targets=("web",))
        path.write_bytes(json.dumps(report).encode())
        os.environ[pin] = hashlib.sha256(path.read_bytes()).hexdigest()
        with patch("historical_inputs._announce"):
            self.assertEqual(inputs.web_inputs(), (path, os.environ[pin]))
        archive = self.root / "packages/web-shipping-native.zip"
        archive.write_bytes(b"X" * archive.stat().st_size)
        with self.assertRaisesRegex(ValueError, "wrong digest"):
            inputs.web_inputs()
        archive.unlink()
        with self.assertRaisesRegex(ValueError, "missing or extra"):
            inputs.web_inputs()

    def test_android_rechecks_content_and_both_independent_pins(self):
        runs, tools = self.android_fixture()
        with patch("historical_inputs._announce"):
            self.assertEqual(inputs.android_inputs(), (runs, tools))
        for path, message in ((runs / "kit-3/kit.json", "run directory"), (tools / "jdk/tool", "tool directory")):
            with self.subTest(path=path):
                data = path.read_bytes()
                path.write_bytes(b"X" * len(data))
                with self.assertRaisesRegex(ValueError, message):
                    inputs.android_inputs()
                path.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "disjoint"):
            inputs.android_inventory(runs, runs / "kit-3")

    def test_changed_apk_and_missing_optional_branch_cannot_be_enrolled(self):
        runs, tools = self.android_fixture()
        apk = runs / "apk3-vulkan-sn/app/NovaGame.apk"
        data = apk.read_bytes()
        apk.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "disagrees"):
            inputs.android_inventory(runs, tools)
        apk.write_bytes(data)
        (runs / "apk-gles3-sn-2/receipt.json").unlink()
        with self.assertRaisesRegex(ValueError, "missing rebuilt Android"):
            inputs.android_inventory(runs, tools)

    def test_reparse_points_and_relative_paths_are_not_accepted(self):
        with self.assertRaisesRegex(ValueError, "absolute"):
            inputs._root(Path("relative"))
        with self.assertRaisesRegex(ValueError, "absolute"):
            inputs._root(self.root / ".." / "elsewhere")
        with patch.object(Path, "lstat") as read:
            read.return_value.st_mode = stat.S_IFDIR
            read.return_value.st_file_attributes = stat.FILE_ATTRIBUTE_REPARSE_POINT
            with self.assertRaisesRegex(ValueError, "no links"):
                inputs._plain(self.root)
            read.return_value.st_mode = stat.S_IFLNK
            read.return_value.st_file_attributes = 0
            with self.assertRaisesRegex(ValueError, "no links"):
                inputs._plain(self.root)

    def test_optimized_cli_and_standalone_test_fail_instead_of_skipping(self):
        matrix = self.root / "matrix.json"
        matrix.write_bytes(b"{}")
        script = HERE / "run_historical_regressions.py"
        os.environ[inputs.WEB_ENV[0]] = str(matrix)
        os.environ[inputs.WEB_ENV[1]] = "0" * 64
        for args in ([script, "--web", matrix, "0" * 64],
                     [HERE.parent / "platform/mobile_web/test_mobile_web.py"]):
            result = subprocess.run([sys.executable, "-B", "-O", *args], capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 1)
            self.assertIn(b"digest mismatch", result.stdout + result.stderr)

    def test_explicit_runner_fails_on_skips_or_incomplete_suite(self):
        def skipped():
            raise unittest.SkipTest("missing input")

        for skip_count in (0, 1):
            suite = unittest.TestSuite(unittest.FunctionTestCase(lambda: None) for _ in replay.WEB_CASES[1:])
            if skip_count:
                suite.addTest(unittest.FunctionTestCase(skipped))
            with (
                patch.object(inputs, "web_inputs"),
                patch.object(sys, "path", sys.path.copy()),
                patch.object(unittest.defaultTestLoader, "loadTestsFromNames", return_value=suite),
                patch("sys.stderr", io.StringIO()),
            ):
                report = replay.run(("matrix", "0" * 64), None)
            self.assertEqual(report["status"], "FAILED")
            self.assertEqual(report["skipped"], skip_count)
            self.assertFalse(report["originalFrozenBytesVerified"])


if __name__ == "__main__":
    unittest.main()
