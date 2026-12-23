"""Opt-in process isolation for script tests with independent fixture directories."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


WORKERS = "NOVA_SCRIPT_TEST_WORKERS"
OVERLAP = "NOVA_SCRIPT_TEST_OVERLAP"


def _cases(suite):
    for test in suite:
        if isinstance(test, unittest.TestSuite):
            yield from _cases(test)
        else:
            yield test


class _RecordingResult(unittest.TextTestResult):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.started = []
        self.stopped = []
        self.successes = []

    def startTest(self, test):
        self.started.append(test.id())
        super().startTest(test)

    def stopTest(self, test):
        self.stopped.append(test.id())
        super().stopTest(test)

    def addSuccess(self, test):
        self.successes.append(test.id())
        super().addSuccess(test)


def _worker(path, names):
    # Safe-path mode omits the script directory. Support both unittest discovery
    # in scripts/ and explicit package names without depending on the caller's cwd.
    scripts = Path(__file__).resolve().parent
    sys.path[:0] = [str(scripts), str(scripts.parent)]
    tests = unittest.defaultTestLoader.loadTestsFromNames(names)
    if [case.id() for case in _cases(tests)] != names:
        raise ValueError("worker discovered a different test set")
    result = unittest.TextTestRunner(verbosity=2, resultclass=_RecordingResult).run(tests)
    report = dict(start=result.started, stop=result.stopped, success=result.successes)
    with path.open("x", encoding="utf-8") as output:
        json.dump(report, output)
    return int(not (result.wasSuccessful() and result.testsRun == len(names)
                    and result.started == result.stopped == result.successes == names))


def _run_group(names):
    with tempfile.TemporaryDirectory(prefix="g") as tmp:
        path = Path(tmp).resolve() / "result.json"
        env = dict(os.environ, TEMP=tmp, TMP=tmp, TMPDIR=tmp)
        env.pop(WORKERS, None)
        env.pop(OVERLAP, None)
        child = subprocess.run(
            [sys.executable, "-B", str(Path(__file__).resolve()), str(path), *names],
            env=env, stdin=subprocess.DEVNULL, capture_output=True,
        )
        output = (child.stdout + child.stderr).decode("utf-8", errors="replace")
        if not path.is_file():
            raise RuntimeError(f"worker exit {child.returncode}, no completed report\n{output}")
        report = json.loads(path.read_bytes())
        success = report["success"]
        if (report["start"] != names or report["stop"] != names
                or success != [name for name in names if name in success]):
            raise RuntimeError(f"invalid test ids or incomplete worker\n{output}")
        missing = [name for name in names if name not in success]
        if child.returncode != int(bool(missing)):
            raise RuntimeError(f"worker exit {child.returncode} disagrees with its report\n{output}")
        return {name: output for name in missing}


def _assign_groups(ids, count, costs):
    # Use a deterministic longest-first assignment for independent slow fixtures.
    # A missing estimate always schedules the test with unit weight.
    if not costs:
        return [ids[i::count] for i in range(count)]
    weights = [costs.get(name.rsplit(".", 1)[-1], 1) for name in ids]
    if any(type(weight) is not int or weight < 1 for weight in weights):
        raise ValueError("script case weights must be positive integers")
    loads = [0] * count
    assigned = [[] for _ in range(count)]
    for index in sorted(range(len(ids)), key=weights.__getitem__, reverse=True):
        group = min(range(count), key=loads.__getitem__)
        assigned[group].append(index)
        loads[group] += weights[index]
    # Preserve discovery order both inside a worker and in the parent result.
    return [[ids[index] for index in sorted(group)] for group in assigned]


class _IndependentTests(unittest.TestSuite):
    def __init__(self, tests, count, costs):
        super().__init__(tests)
        self.count = count
        self.costs = costs

    def groups(self):
        ids = [test.id() for test in self]
        if len(ids) != len(set(ids)):
            raise ValueError("duplicate script test id")
        groups = _assign_groups(ids, self.count, self.costs)
        if sorted(name for group in groups for name in group) != sorted(ids):
            raise ValueError("incomplete script test assignment")
        return groups

    def run(self, result, debug=False):
        if debug or result.failfast:
            return super().run(result, debug)
        failures = getattr(self, "_batch_failures", None)
        if failures is None:
            failures = _collect(self.groups(), self.count)
        for test in self:
            result.startTest(test)
            try:
                if test.id() in failures:
                    raise RuntimeError(failures[test.id()])
                result.addSuccess(test)
            except RuntimeError:
                result.addError(test, sys.exc_info())
            finally:
                result.stopTest(test)
        return result


def _collect(groups, count):
    failures = {}
    with ThreadPoolExecutor(max_workers=count) as pool:
        jobs = [(group, pool.submit(_run_group, group)) for group in groups]
        for group, job in jobs:
            try:
                failures.update(job.result())
            except Exception as error:
                failures.update(dict.fromkeys(group, str(error)))
    return failures


class _DiscoveryBatch(unittest.TestSuite):
    """Overlap only the isolated groups from this exact discovery result."""

    def run(self, result, debug=False):
        parallel = [suite for suite in self if isinstance(suite, _IndependentTests)]
        if len(parallel) < 2 or result.shouldStop or debug or result.failfast:
            return super().run(result, debug)
        groups = [group for suite in parallel for group in suite.groups()]
        ids = [name for group in groups for name in group]
        if len(ids) != len(set(ids)):
            raise ValueError("duplicate script test id across suites")
        # The second lane is bounded by the same configured worker count.
        # Wait for all child processes before running any in-process fixtures:
        # test_board patches subprocess.run globally.
        failures = _collect(groups, min(len(groups), max(s.count for s in parallel) * 2))
        try:
            for suite in parallel:
                suite._batch_failures = failures
            return super().run(result, debug)
        finally:
            for suite in parallel:
                del suite._batch_failures


def _batch_discovery(loader, marker):
    # Public TestLoader hook; scope it to this one discovery. Keep third-party
    # loaders and their suite factories untouched. No module is loaded twice.
    if type(loader) is not unittest.TestLoader or loader.suiteClass is not unittest.TestSuite:
        return
    original = loader.suiteClass

    def compose(items=()):
        suite = original(items)
        if any(child is marker for child in suite):
            loader.suiteClass = original
            return _DiscoveryBatch(suite)
        return suite

    loader.suiteClass = compose


def independent_cases(suite, *, costs=None, loader=None, pattern=None):
    count = int(os.environ.get(WORKERS, "1"))
    if not 1 <= count <= 6:
        raise ValueError(f"{WORKERS} must be 1 through 6")
    tests = list(_cases(suite))
    if count == 1 or len(tests) < 2 or any(t.__class__.__module__ == "__main__" for t in tests):
        return suite
    parallel = _IndependentTests(tests, min(count, len(tests)), costs)
    if os.environ.get(OVERLAP) == "1" and pattern == "test_*.py":
        _batch_discovery(loader, parallel)
    return parallel


if __name__ == "__main__":
    raise SystemExit(_worker(Path(sys.argv[1]), sys.argv[2:]))
