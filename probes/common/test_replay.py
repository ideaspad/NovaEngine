import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import replay  # noqa: E402
from replay import (  # noqa: E402
    MAX_JSON_BYTES,
    checks,
    compare,
    consume,
    digest,
    frames,
    is_reparse_point,
    read,
    strict_json_dumps,
    strict_json_loads,
    validate_contained_path,
    validate_lock,
    validate_output_dir,
    verify,
)
import run  # noqa: E402
from run import FORBIDDEN_ROOTS, REPO_ROOT, execute, main, save, verify_link  # noqa: E402


def _make_ntfs_junction(link_path: Path, target_path: Path) -> bool:
    if os.name != "nt":
        return False
    proc = subprocess.run(
        ["cmd.exe", "/d", "/c", "mklink", "/J", str(link_path), str(target_path)],
        capture_output=True,
        text=True,
        shell=False,
        timeout=30,
    )
    return proc.returncode == 0


def _remove_reparse_dir(link_path: Path) -> None:
    if link_path.exists() or is_reparse_point(link_path):
        try:
            os.rmdir(link_path)
        except OSError:
            pass


class ReplayTests(unittest.TestCase):
    def test_bytecode_suppression_enabled(self):
        self.assertTrue(sys.dont_write_bytecode)
        self.assertEqual(os.environ.get("PYTHONDONTWRITEBYTECODE"), "1")
        self.assertIs(replay.sys.dont_write_bytecode, True)
        self.assertIs(run.sys.dont_write_bytecode, True)

    def test_no_cpp_runtime_link(self):
        verify_link("LOAD libgcc.a\nDLL Name: msvcrt.dll\nDLL Name: KERNEL32.dll\nDLL Name: VCRUNTIME140.dll\nnova_step")
        for report in (
            "",
            "   \n\t ",
            None,
            123,
            "LOAD libstdc++.a",
            "libc++.a(string.o)",
            "libc++abi.a(cxa_exception.o)",
            "DLL Name: libstdc++-6.dll",
            "DLL Name: msvcp140.dll",
            "msvcprt.lib",
            "libcpmt.lib",
            " _ZNSt6vector",
            " std::basic_string",
            "??0?$basic_string@DU?$char_traits@D@std@@@std@@QEAA@XZ",
        ):
            with self.subTest(report=report), self.assertRaises(ValueError):
                verify_link(report)

    def test_fixture(self):
        sessions = frames(read(ROOT / "input.json"))
        self.assertEqual(sessions["same_tick"], [0] * 9 + [2, 0, 0, 0, 0])
        self.assertEqual(sessions["restart"], [0] * 9 + [1, 0, 0, 1])
        self.assertEqual(sum(map(len, sessions.values())), 70)

    def test_invalid_ticks(self):
        for clicks in ([False], [True], [1.0], [-1], [0], [2, 1], [3], [1] * 33):
            with self.subTest(clicks=clicks), self.assertRaises(ValueError):
                frames({"schema": 1, "runs": [{"name": "x", "end": 2, "clicks": clicks}]})

    def test_frames_negative_and_corrupt_inputs(self):
        bad_logs = (
            None,
            [],
            "not-a-dict",
            {"schema": True, "runs": [{"name": "x", "end": 1, "clicks": []}]},
            {"schema": 2, "runs": [{"name": "x", "end": 1, "clicks": []}]},
            {"schema": 1, "runs": "bad"},
            {"schema": 1, "runs": [{"name": "x", "end": 1, "clicks": []}] * 33},
            {"schema": 1, "runs": ["not-a-dict"]},
            {"schema": 1, "runs": [{"name": "x", "end": 1}]},
            {"schema": 1, "runs": [{"name": 123, "end": 1, "clicks": []}]},
            {"schema": 1, "runs": [{"name": "BadName", "end": 1, "clicks": []}]},
            {"schema": 1, "runs": [{"name": "a" * 33, "end": 1, "clicks": []}]},
            {"schema": 1, "runs": [{"name": "x", "end": True, "clicks": []}]},
            {"schema": 1, "runs": [{"name": "x", "end": 0, "clicks": []}]},
            {"schema": 1, "runs": [{"name": "x", "end": 1, "clicks": "bad"}]},
        )
        for bad in bad_logs:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                frames(bad)

    def test_boundaries(self):
        entry = {"name": "x", "end": 3600, "clicks": [3600] * 32}
        self.assertEqual(frames({"schema": 1, "runs": [entry]})["x"][-1], 32)
        for runs in ([], [entry, entry], [dict(entry, end=3601)]):
            with self.assertRaises(ValueError):
                frames({"schema": 1, "runs": runs})

    def test_lock(self):
        lock = read(ROOT / "baseline.lock.json")
        validate_lock(lock)
        lock["dependencies"]["daScript"]["commit"] = "HEAD"
        with self.assertRaisesRegex(ValueError, "commit"):
            validate_lock(lock)

    def test_validate_lock_negative_and_type_confusion(self):
        base = read(ROOT / "baseline.lock.json")
        mutators = [
            lambda _: None,
            lambda _: [],
            lambda d: d.update(schema=True),
            lambda d: d.update(hz=60.0),
            lambda d: d.update(hz=True),
            lambda d: d.update(brotli={"quality": 11.0, "lgwin": 22}),
            lambda d: d.update(brotli={"quality": 11, "lgwin": 22, "extra": 1}),
            lambda d: d.update(dependencies={"daScript": d["dependencies"]["daScript"]}),
            lambda d: d["dependencies"].update(daScript="not-a-dict"),
            lambda d: d["dependencies"]["daScript"].update(commit=123),
            lambda d: d["dependencies"]["daScript"].update(commit="A" * 40),
            lambda d: d["dependencies"]["RmlUi"].update(patches=["x.patch"]),
            lambda d: d["dependencies"]["RmlUi"].update(patches={}),
            lambda d: d.update(exports=["nova_reset", "nova_read", "nova_step"]),
            lambda d: d.update(exports="nova_reset"),
        ]
        for idx, mutate in enumerate(mutators):
            copy = json.loads(json.dumps(base))
            result = mutate(copy)
            candidate = copy if result is None and idx >= 2 else result
            with self.subTest(idx=idx), self.assertRaises(ValueError):
                validate_lock(candidate)

    def test_strict_json_rejects_nan_infinity_duplicate_keys_and_corrupt(self):
        for bad in (
            '{"v": NaN}',
            '{"v": Infinity}',
            '{"v": -Infinity}',
            '{"v": 1e309}',
            '{"v": -1e309}',
            '{"a": 1, "a": 2}',
            '{"outer": {"k": 1, "k": 2}}',
            '\ufeff{"a": 1}',
            '{"a": "x\x00y"}',
            b'\xef\xbb\xbf{"a": 1}',
            b'{"a": 1}\x00',
            b'\xff\xfe',
            '{corrupt',
            "[" * 2000 + "]" * 2000,
        ):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                strict_json_loads(bad)
        with self.assertRaises(TypeError):
            strict_json_loads(123)

    def test_strict_json_dumps_determinism_and_allow_nan_false(self):
        for bad in (
            {"v": float("nan")},
            {"v": float("inf")},
            {"v": float("-inf")},
            [1, float("nan")],
        ):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                strict_json_dumps(bad)
        a = {"z": 1, "a": {"d": 4, "b": 2}, "m": [3, 1, 2]}
        b = {"m": [3, 1, 2], "a": {"b": 2, "d": 4}, "z": 1}
        self.assertEqual(strict_json_dumps(a), strict_json_dumps(b))
        self.assertEqual(
            strict_json_dumps({"b": 1, "a": 2}, indent=None),
            '{"a": 2, "b": 1}',
        )

    def test_read_rejects_corrupt_oversized_nan_duplicate_and_non_regular(self):
        with TemporaryDirectory() as temp:
            base = Path(temp)
            for name, payload in (
                ("nan.json", b'{"x": NaN}'),
                ("inf.json", b'{"x": Infinity}'),
                ("dup.json", b'{"x": 1, "x": 2}'),
                ("bom.json", b'\xef\xbb\xbf{"x": 1}'),
                ("nul.json", b'{"x": "\x00"}'),
                ("badutf8.json", b'\x80\x81'),
                ("corrupt.json", b'{"x":'),
            ):
                p = base / name
                p.write_bytes(payload)
                with self.subTest(name=name), self.assertRaises(ValueError):
                    read(p)
            oversized = base / "big.json"
            oversized.write_bytes(b" " * (MAX_JSON_BYTES + 1))
            with self.assertRaisesRegex(ValueError, "oversized"):
                read(oversized)
            with self.assertRaises(ValueError):
                read(base)

    def test_consumers_and_drift(self):
        with TemporaryDirectory() as temp:
            path = Path(temp)
            sources = {}
            for name in ("input.json", "baseline.lock.json"):
                shutil.copyfile(ROOT / name, path / name)
                sources[name] = digest(path / name)
            manifest = {"schema": 1, "test": "TEST-001-00", "sources": sources}
            (path / "manifest.json").write_text(strict_json_dumps(manifest), encoding="utf-8")
            script, ui = consume(path, "daScript"), consume(path, "RmlUi")
            self.assertEqual(script[0], ui[0])
            self.assertEqual(script[2], ui[2])
            self.assertNotEqual(script[1], ui[1])
            with self.assertRaisesRegex(ValueError, "unsupported dependency"):
                consume(path, "unknown")
            for name in sources:
                (path / name).write_text("{}", encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "baseline mismatch"):
                    consume(path, "RmlUi")
                shutil.copyfile(ROOT / name, path / name)
            (path / "manifest.json").write_text('{"schema": 1, "schema": 1}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
                consume(path, "RmlUi")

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

    def test_verify_rejects_bool_and_float_results(self):
        cases = [("demo", ["nova_reset"], 0), ("demo/1", ["nova_read", 4], 1)]
        verify("fixture", cases, [0, 1])
        for bad_results in ([False, 1], [0, True], [0.0, 1], "not-a-seq"):
            with self.subTest(bad_results=bad_results), self.assertRaises(ValueError):
                verify("fixture", cases, bad_results)

    def test_checks_rejects_invalid_sessions_and_is_deterministic(self):
        for bad in ({}, None, {"": [0]}, {"a": []}, {"a": [0] * 3601}, {"a": [-1]}, {"a": [33]}, {"a": [True]}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                list(checks(bad))
        sessions = frames(read(ROOT / "input.json"))
        first = list(checks(sessions))
        second = list(checks(sessions))
        self.assertEqual(first, second)
        self.assertEqual(len(first), 4185)
        expected_results = [expected for _, _, expected in first]
        encoded_lf = (strict_json_dumps(expected_results, indent=2) + "\n").encode("utf-8")
        encoded_crlf = encoded_lf.replace(b"\n", b"\r\n")
        self.assertEqual(
            hashlib.sha256(encoded_lf).hexdigest(),
            "63f2439b39262490f1147c96721e12f2a990c7e96fba432b328f22bc04e33deb",
        )
        self.assertEqual(
            hashlib.sha256(encoded_crlf).hexdigest(),
            "ab00c74c2002347ba2fa46997e5ee01b8411cfa9fcfed4ce31807835bec95e46",
        )

    def test_rebuild_detects_changed_binary(self):
        with TemporaryDirectory() as temp:
            before, after = Path(temp) / "before", Path(temp) / "after"
            artifacts = {}
            for name in (
                "native/nova_m0.dll",
                "wasm/nova_m0.wasm",
                "wasm/nova_m0.wasm.br",
                "cases.json",
                "native/results.json",
                "wasm/results.json",
            ):
                file = before / name
                file.parent.mkdir(exist_ok=True, parents=True)
                file.write_bytes(b"fixture")
                artifacts[name] = {"sha256": digest(file)}
            manifest = dict(
                schema=1,
                test="TEST-001-00",
                host="fixture",
                python="3.11",
                tools={},
                sources={},
                exports={},
                artifacts=artifacts,
            )
            (before / "manifest.json").write_text(strict_json_dumps(manifest), encoding="utf-8")
            shutil.copytree(before, after)
            compare(before, after)
            compare(str(before), str(after))
            (after / "wasm/nova_m0.wasm").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "rebuild mismatch"):
                compare(before, after)
            shutil.copyfile(before / "wasm/nova_m0.wasm", after / "wasm/nova_m0.wasm")
            tampered = json.loads((after / "manifest.json").read_text(encoding="utf-8"))
            tampered["artifacts"]["cases.json"]["sha256"] = "0" * 64
            (after / "manifest.json").write_text(strict_json_dumps(tampered), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "rebuild mismatch"):
                compare(before, after)

    def test_output_dir_rejects_in_repo_lexical_ancestors_and_unsafe_paths(self):
        with TemporaryDirectory() as temp:
            outside = Path(temp) / "fresh_out"
            validated = validate_output_dir(outside, FORBIDDEN_ROOTS)
            self.assertEqual(validated, outside.resolve(strict=False))

            existing_file = Path(temp) / "file.txt"
            existing_file.write_text("x", encoding="utf-8")

            bad_outputs = [
                "",
                "   ",
                None,
                123,
                str(ROOT),
                str(ROOT / "sub"),
                str(REPO_ROOT),
                str(REPO_ROOT / "probes" / "evil"),
                str(REPO_ROOT.parent),
                str(Path(REPO_ROOT.anchor)),
                str(REPO_ROOT / "sub" / ".."),
                str(existing_file),
                str(existing_file / "child"),
                f"{temp}\x00bad",
                f"{temp}/bad:stream",
                f"\\\\?\\{temp}\\out",
                f"\\\\.\\{temp}\\out",
                r"\\127.0.0.1\f$\NovaEngine\probes\common\out",
                "//127.0.0.1/c$/temp/out",
                r"\\server\share\out",
                "\\/127.0.0.1/c$/out",
                "/\\127.0.0.1\\c$\\out",
            ]
            if os.name == "nt":
                bad_outputs.append("C:relative_drive_path")
            for candidate in bad_outputs:
                with self.subTest(candidate=candidate), self.assertRaises(ValueError):
                    validate_output_dir(candidate, FORBIDDEN_ROOTS)

            for unc in (
                r"\\127.0.0.1\f$\NovaEngine\probes\common\input.json",
                "//127.0.0.1/c$/temp/input.json",
            ):
                with self.subTest(unc=unc):
                    with self.assertRaises(ValueError):
                        read(unc)
                    with self.assertRaises(ValueError):
                        digest(unc)
                    with self.assertRaises(ValueError):
                        consume(unc, "daScript")
                    with self.assertRaises(SystemExit):
                        main(["--output", unc])

    def test_ntfs_junction_containment(self):
        if os.name != "nt":
            self.skipTest("NTFS junctions require Windows")
        with TemporaryDirectory() as temp:
            base = Path(temp)
            real_outside = base / "real_outside"
            real_outside.mkdir()
            (real_outside / "data.json").write_text('{"ok": 1}', encoding="utf-8")

            junc_outside = base / "junc_outside"
            junc_repo = base / "junc_repo"
            self.assertTrue(_make_ntfs_junction(junc_outside, real_outside))
            self.assertTrue(_make_ntfs_junction(junc_repo, REPO_ROOT))
            try:
                self.assertTrue(is_reparse_point(junc_outside))
                self.assertTrue(is_reparse_point(junc_repo))

                for bad_out in (
                    junc_outside,
                    junc_outside / "nested",
                    junc_repo,
                    junc_repo / "escaped",
                    junc_outside / ".." / "sibling",
                ):
                    with self.subTest(bad_out=bad_out), self.assertRaises(ValueError):
                        validate_output_dir(bad_out, FORBIDDEN_ROOTS)

                with self.assertRaises(ValueError):
                    read(junc_outside / "data.json")
                with self.assertRaises(ValueError):
                    digest(junc_outside / "data.json")
                with self.assertRaises(ValueError):
                    save(junc_outside / "out.json", {"a": 1})
                with self.assertRaises(ValueError):
                    consume(junc_outside, "daScript")
                with self.assertRaises(ValueError):
                    validate_contained_path(base, "junc_outside/data.json")
            finally:
                _remove_reparse_dir(junc_outside)
                _remove_reparse_dir(junc_repo)

    def test_execute_enforces_shell_false_positive_timeout_and_no_bytecode(self):
        for bad_timeout in (0, -1, -0.5, False, True, float("nan"), float("inf"), "10", None):
            with self.subTest(bad_timeout=bad_timeout), self.assertRaises(ValueError):
                run._validate_timeout(bad_timeout)
        for bad_cmd in ((), (None,), ("",), ("   ",), ("echo", "a\x00b")):
            with self.subTest(bad_cmd=bad_cmd), self.assertRaises(ValueError):
                run._validate_command(bad_cmd)

        with TemporaryDirectory() as temp:
            work_dir = Path(temp)
            fake_proc = subprocess.CompletedProcess(args=["tool"], returncode=0, stdout="ok\n")
            with mock.patch.object(run.subprocess, "run", return_value=fake_proc) as mocked:
                out = execute(work_dir, "python", "--version", timeout=15)
            self.assertEqual(out, "ok\n")
            mocked.assert_called_once()
            _, kwargs = mocked.call_args
            self.assertIs(kwargs["shell"], False)
            self.assertEqual(kwargs["timeout"], 15.0)
            self.assertEqual(kwargs["env"]["PYTHONDONTWRITEBYTECODE"], "1")

    def test_save_deterministic_and_main_guards(self):
        with TemporaryDirectory() as temp:
            base = Path(temp)
            p1 = base / "a.json"
            p2 = base / "b.json"
            save(p1, {"z": 1, "a": {"y": 2, "x": 3}})
            save(p2, {"a": {"x": 3, "y": 2}, "z": 1})
            self.assertEqual(p1.read_bytes(), p2.read_bytes())
            with self.assertRaises(ValueError):
                save(base / "nan.json", {"bad": float("nan")})

            with self.assertRaises(SystemExit):
                main(["--output", str(REPO_ROOT / "inside")])
            with self.assertRaises(SystemExit):
                main(["--output", str(REPO_ROOT.parent)])
            existing = base / "already_exists"
            existing.mkdir()
            with self.assertRaises(SystemExit):
                main(["--output", str(existing)])


if __name__ == "__main__":
    unittest.main()
