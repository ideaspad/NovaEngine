"""Real subprocess contracts for the opt-in scripts unittest runner."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

WORKER = Path(__file__).resolve().parents[2] / "scripts/script_case_workers.py"
FIXTURE = '''import os, sys, tempfile, unittest
from pathlib import Path
from script_case_workers import independent_cases

def load_tests(loader, tests, pattern):
    if os.environ["MODE"] == "weighted":
        return independent_cases(tests, costs={"test_c": 9})
    return independent_cases(tests)

def trace(event):
    with (Path(os.environ["TRACE"]) / str(os.getpid())).open("a", encoding="utf8") as log:
        print(event, file=log)

class Cases(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        trace(tempfile.gettempdir())
        trace("start")
    @classmethod
    def tearDownClass(cls):
        trace("finish")
    def setUp(self):
        self.assertNotIn("NOVA_SCRIPT_TEST_WORKERS", os.environ)
        self.assertTrue(sys.flags.safe_path)
        trace("before")
        self.addCleanup(trace, "cleanup")
    def tearDown(self):
        trace("after")
        if self.id().endswith("test_d") and os.environ["MODE"] == "bad":
            self.fail("bad teardown")
    def test_a(self):
        trace(self.id())
        if os.environ["MODE"] == "bad": os._exit(0)
    def test_b(self):
        trace(self.id())
        if os.environ["MODE"] == "bad": os._exit(7)
    def test_c(self):
        trace(self.id())
        if os.environ["MODE"] == "bad": self.fail("bad assertion")
    def test_d(self):
        trace(self.id())

'''


class ScriptWorkers(unittest.TestCase):
    def run_cases(self, mode):
        root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="script cases "))).resolve()
        scripts = root / "scripts"
        scripts.mkdir()
        shutil.copyfile(WORKER, scripts / WORKER.name)
        (scripts / "test_sample.py").write_text(FIXTURE, encoding="utf-8")
        trace = root / "trace"
        trace.mkdir()
        env = dict(os.environ, TEMP=str(root), TMP=str(root), TMPDIR=str(root),
                   PYTHONSAFEPATH="1", TRACE=str(trace), MODE=mode, PYTHONUTF8="1")
        env.pop("NOVA_SCRIPT_TEST_WORKERS", None)
        if mode != "serial":
            env["NOVA_SCRIPT_TEST_WORKERS"] = "4" if mode == "bad" else "2"
        child = subprocess.run(
            [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-v"],
            cwd=root, env=env, capture_output=True, text=True, encoding="utf-8", timeout=180,
        )
        self.assertIn("Ran 4 tests", child.stderr)
        return root, child, [p.read_text(encoding="utf-8").splitlines() for p in trace.iterdir()]

    def test_serial_and_isolated_workers_run_every_fixture(self):
        for mode, count in [("serial", 1), ("parallel", 2)]:
            with self.subTest(mode=mode):
                root, child, logs = self.run_cases(mode)
                self.assertEqual(child.returncode, 0, child.stderr)
                self.assertEqual(len(logs), count)
                self.assertEqual(len({log[0] for log in logs}), count)
                ids = []
                for path, start, *events, finish in logs:
                    self.assertEqual((start, finish), ("start", "finish"))
                    self.assertEqual(Path(path) if count == 1 else Path(path).parent, root)
                    for index in range(0, len(events), 4):
                        before, name, after, cleanup = events[index:index + 4]
                        self.assertEqual((before, after, cleanup), ("before", "after", "cleanup"))
                        ids.append(name)
                self.assertCountEqual(ids, ["test_sample.Cases.test_" + c for c in "abcd"])

    def test_weighted_assignment_keeps_every_id_and_orders_each_group(self):
        _, child, logs = self.run_cases("weighted")
        self.assertEqual(child.returncode, 0, child.stderr)
        groups = [[line.rsplit(".", 1)[-1] for line in log if line.startswith("test_sample.")] for log in logs]
        self.assertCountEqual(groups, [["test_c"], ["test_a", "test_b", "test_d"]])

    def test_early_exit_assertion_and_teardown_errors_fail_the_parent(self):
        _, child, logs = self.run_cases("bad")
        self.assertNotEqual(child.returncode, 0)
        self.assertEqual(len(logs), 4)
        for marker in ("worker exit 0", "worker exit 7", "bad assertion", "bad teardown", "FAILED (errors=4)"):
            self.assertIn(marker, child.stderr)


    def test_cross_module_workers_keep_discovery_order_and_errors(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="script overlap "))).resolve()
        scripts = root / "scripts"
        scripts.mkdir()
        shutil.copyfile(WORKER, scripts / WORKER.name)
        trace = root / "trace"
        trace.mkdir()
        code = """import os, tempfile, unittest
from pathlib import Path
from script_case_workers import independent_cases

def load_tests(loader, tests, pattern):
    return independent_cases(tests, loader=loader, pattern=pattern)

class Cases(unittest.TestCase):
    def setUp(self):
        self.assertNotIn('NOVA_SCRIPT_TEST_WORKERS', os.environ)
        self.assertNotIn('NOVA_SCRIPT_TEST_OVERLAP', os.environ)
        with (Path(os.environ['TRACE']) / self.id()).open('x', encoding='utf8') as log:
            print(tempfile.gettempdir(), file=log)
    def test_a(self):
        if __name__ == 'test_first': self.fail('first assertion')
    def test_b(self):
        if __name__ == 'test_third': os._exit(7)
"""
        for name in ("first", "third"):
            (scripts / f"test_{name}.py").write_text(code, encoding="utf-8")
        (scripts / "test_middle.py").write_text(
            "import os, unittest\nfrom pathlib import Path\nclass Local(unittest.TestCase):\n"
            "    def test_middle(self):\n"
            "        self.assertEqual(os.environ['NOVA_SCRIPT_TEST_OVERLAP'], '1')\n"
            "        self.assertEqual(len(list(Path(os.environ['TRACE']).iterdir())), 4)\n",
            encoding="utf-8")
        env = dict(os.environ, TEMP=str(root), TMP=str(root), TMPDIR=str(root),
                   PYTHONSAFEPATH="1", TRACE=str(trace), PYTHONUTF8="1",
                   NOVA_SCRIPT_TEST_WORKERS="2", NOVA_SCRIPT_TEST_OVERLAP="1")
        child = subprocess.run(
            [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py", "-v"],
            cwd=root, env=env, capture_output=True, text=True, encoding="utf-8", timeout=180)
        self.assertNotEqual(child.returncode, 0)
        for marker in ("worker exit 7", "first assertion", "Ran 5 tests", "FAILED (errors=2)"):
            self.assertIn(marker, child.stderr)
        ids = [f"test_{module}.Cases.test_{case}" for module in ("first", "third") for case in "ab"]
        self.assertCountEqual([p.name for p in trace.iterdir()], ids)
        self.assertEqual(len({p.read_text(encoding="utf-8") for p in trace.iterdir()}), 4)
        ids.insert(2, "test_middle.Local.test_middle")
        offsets = [child.stderr.index(f"({name}) ...") for name in ids]
        self.assertEqual(offsets, sorted(offsets))
