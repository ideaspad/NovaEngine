import json
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
import unittest

from replay import checks, compare, consume, digest, frames, read, validate_lock, verify
from run import verify_link

ROOT = Path(__file__).resolve().parent


class ReplayTests(unittest.TestCase):
    def test_no_cpp_runtime_link(self):
        verify_link("LOAD libgcc.a\nDLL Name: msvcrt.dll\nnova_step")
        for report in ("", "LOAD libstdc++.a", "libc++.a(string.o)", "DLL Name: libstdc++-6.dll",
                       "DLL Name: msvcp140.dll", " _ZNSt6vector", " std::basic_string"):
            with self.subTest(report=report), self.assertRaises(ValueError):
                verify_link(report)

    def test_fixture(self):
        sessions = frames(read(ROOT / "input.json"))
        self.assertEqual(sessions["same_tick"], [0] * 9 + [2, 0, 0, 0, 0])
        self.assertEqual(sessions["restart"], [0] * 9 + [1, 0, 0, 1])
        self.assertEqual(sum(map(len, sessions.values())), 70)

    def test_invalid_ticks(self):
        for clicks in ([False], [1.0], [-1], [0], [2, 1], [3], [1] * 33):
            with self.subTest(clicks=clicks), self.assertRaises(ValueError):
                frames({"schema": 1, "runs": [{"name": "x", "end": 2, "clicks": clicks}]})

    def test_boundaries(self):
        run = {"name": "x", "end": 3600, "clicks": [3600] * 32}
        self.assertEqual(frames({"schema": 1, "runs": [run]})["x"][-1], 32)
        for runs in ([], [run, run], [dict(run, end=3601)]):
            with self.assertRaises(ValueError):
                frames({"schema": 1, "runs": runs})

    def test_lock(self):
        lock = read(ROOT / "baseline.lock.json")
        validate_lock(lock)
        lock["dependencies"]["daScript"]["commit"] = "HEAD"
        with self.assertRaisesRegex(ValueError, "commit"):
            validate_lock(lock)

    def test_consumers_and_drift(self):
        with TemporaryDirectory() as temp:
            path = Path(temp)
            sources = {}
            for name in ("input.json", "baseline.lock.json"):
                shutil.copyfile(ROOT / name, path / name)
                sources[name] = digest(path / name)
            manifest = {"schema": 1, "test": "TEST-001-00", "sources": sources}
            (path / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
            script, ui = consume(path, "daScript"), consume(path, "RmlUi")
            self.assertEqual(script[0], ui[0])
            self.assertEqual(script[2], ui[2])
            self.assertNotEqual(script[1], ui[1])
            for name in sources:
                (path / name).write_text("{}", encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "baseline mismatch"):
                    consume(path, "RmlUi")
                shutil.copyfile(ROOT / name, path / name)

    def test_first_difference(self):
        cases = list(checks({"demo": [1]}))
        results = [case[2] for case in cases]
        verify("fixture", cases, results)
        with self.assertRaisesRegex(ValueError, "results"):
            verify("fixture", cases, results[:-1])
        index = cases.index(("demo/1", ["nova_read", 1], 10))
        results[index] = 0
        with self.assertRaisesRegex(ValueError, "demo/1.*expected 10, got 0"):
            verify("fixture", cases, results)

    def test_rebuild_detects_changed_binary(self):
        with TemporaryDirectory() as temp:
            before, after = Path(temp) / "before", Path(temp) / "after"
            artifacts = {}
            for name in ("native/nova_m0.dll", "wasm/nova_m0.wasm", "wasm/nova_m0.wasm.br",
                         "cases.json", "native/results.json", "wasm/results.json"):
                file = before / name
                file.parent.mkdir(exist_ok=True, parents=True)
                file.write_bytes(b"fixture")
                artifacts[name] = {"sha256": digest(file)}
            manifest = dict(schema=1, test="TEST-001-00", host="fixture", python="3.11",
                            tools={}, sources={}, exports={}, artifacts=artifacts)
            (before / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
            shutil.copytree(before, after)
            compare(before, after)
            (after / "wasm/nova_m0.wasm").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "rebuild mismatch"):
                compare(before, after)
