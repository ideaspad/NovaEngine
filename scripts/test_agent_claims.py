"""Exercise the claims CLI with independent processes and disposable Git repositories."""

import json
import os
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from uuid import UUID


CLI = Path(__file__).resolve().with_name("agent_claims.py")
LEGACY = (
    "| `R-20261217-G02` | WP-03 / G02 | `g02-rhi-res` | `verify-rhi` | "
    "`engine/rendering/rhi/device/`, `engine/rendering/rhi/rhi.hpp` | "
    "`$env:TEMP\\nova-g02` | Active（W1，优先交接口） |\n"
)


class AgentClaimsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.prototype = Path(temp.name)
        cls.base_env = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
        cls.base_env["PYTHONIOENCODING"] = "utf-8"
        for args in [
            ["init", "-q"],
            ["-c", "user.name=Test", "-c", "user.email=test@example.invalid",
             "commit", "--allow-empty", "-m", "Initial"],
        ]:
            subprocess.run(["git", *args], cwd=cls.prototype, env=cls.base_env, check=True, capture_output=True)
        (cls.prototype / "specs").mkdir()
        (cls.prototype / "specs/rendering-work.md").write_text(LEGACY, encoding="utf-8")

    def setUp(self):
        # Copy the entire pristine repository, including .git. No test shares
        # a ledger, Git refs, legacy assignments or environment with another.
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.env = self.base_env.copy()
        shutil.copytree(self.prototype, self.root, dirs_exist_ok=True)

    def invoke(self, *args):
        return subprocess.run([sys.executable, "-B", str(CLI), *args], cwd=self.root, env=self.env,
                              capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30)

    def expect(self, code, *args):
        result = self.invoke(*args)
        self.assertEqual(result.returncode, code, f"{args}\n{result.stdout}\n{result.stderr}")
        return result.stdout

    def test_new_id_is_optional_and_creates_no_claim(self):
        ids = {UUID(self.expect(0, "new-id").strip()) for _ in range(2)}
        self.assertEqual(len(ids), 2)
        self.assertTrue(all(value.version == 4 for value in ids))
        self.assertEqual(json.loads(self.expect(0, "history")), [])

    def test_handoff_between_independent_participants(self):
        self.env["PYTHONIOENCODING"] = "ascii"
        first = "构建组/夜班"
        second = self.expect(0, "new-id").strip()
        third = "runner-093"
        self.expect(0, "claim", "TASK-A", "--owner", first, "--path", "src/unit.py", "--resource", "gpu-3")
        for previous, recipient in ((first, second), (second, third)):
            self.expect(0, "handoff", "TASK-A", "--owner", previous, "--to", recipient, "--note", "agreed")
            self.expect(1, "release", "TASK-A", "--owner", previous, "--note", "stale")
            current, = json.loads(self.expect(0, "list"))
            self.assertEqual(current["owner"], recipient)
            self.assertEqual(current["paths"], ["src/unit.py"])
            self.assertEqual(current["resources"], ["gpu-3"])
        self.expect(0, "release", "TASK-A", "--owner", third, "--note", "complete")
        events = json.loads(self.expect(0, "history"))
        self.assertEqual([event["actor"] for event in events], [first, first, second, third])
        self.assertEqual(json.loads(self.expect(0, "list")), [])

    def test_concurrent_writers_get_one_winner(self):
        start = threading.Barrier(2)

        def compete(owner):
            start.wait(timeout=10)
            return self.invoke("claim", f"TEST-{owner}", "--owner", owner, "--path", "tools/output.py")

        with ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(compete, ["alice", "bob"]))
        self.assertCountEqual([r.returncode for r in results], [0, 1], results)
        self.expect(1, "check", "--path", "tools/output.py")

    def test_paths_overlap_in_both_directions_but_not_by_string_prefix(self):
        self.expect(0, "claim", "TEST-A", "--owner", "alice", "--path", "tools/cook/")
        self.expect(1, "check", "--path", "TOOLS/Cook/recipe.py")
        self.expect(1, "claim", "TEST-B", "--owner", "bob", "--path", "tools/")
        self.expect(0, "check", "--path", "tools/cooker/recipe.py")

    def test_task_and_multi_path_conflicts_are_atomic(self):
        self.expect(0, "claim", "TEST-A", "--owner", "alice", "--path", "tools/shared.py")
        self.expect(1, "claim", "TEST-A", "--owner", "bob", "--path", "tools/other.py")
        self.expect(1, "claim", "TEST-B", "--owner", "bob",
                    "--path", "tools/first.py", "--path", "tools/SHARED.py")
        self.expect(0, "claim", "TEST-B", "--owner", "bob",
                    "--path", "tools/first.py", "--path", "tools/other.py")
        self.expect(1, "check", "--path", "tools/other.py")

    def test_block_and_review_retain_ownership(self):
        self.expect(0, "claim", "TEST-A", "--owner", "alice", "--path", "tools/api.py")
        for command in ["block", "resume", "review"]:
            self.expect(0, command, "TEST-A", "--owner", "alice", "--note", "status update")
            self.expect(1, "check", "--path", "tools/api.py")
        self.expect(0, "list")
        self.expect(0, "release", "TEST-A", "--owner", "alice", "--note", "verified")
        self.expect(0, "check", "--path", "tools/api.py")
        self.expect(0, "history")

    def test_handoff_transfers_release_authority(self):
        self.expect(0, "claim", "TEST-A", "--owner", "alice", "--path", "tools/api.py")
        self.expect(0, "handoff", "TEST-A", "--owner", "alice", "--to", "bob", "--note", "next shift")
        self.expect(1, "release", "TEST-A", "--owner", "alice", "--note", "stale owner")
        self.expect(1, "check", "--path", "tools/api.py")
        self.expect(0, "release", "TEST-A", "--owner", "bob", "--note", "done")
        self.expect(0, "check", "--path", "tools/api.py")

    def test_exclusive_resource(self):
        self.expect(0, "claim", "TEST-A", "--owner", "alice", "--resource", "GPU")
        self.expect(1, "claim", "TEST-B", "--owner", "bob", "--resource", "GPU")
        self.expect(0, "release", "TEST-A", "--owner", "alice", "--note", "finished")
        self.expect(0, "claim", "TEST-B", "--owner", "bob", "--resource", "GPU")

    def test_active_rendering_ledger_claims_apply_before_first_write(self):
        self.expect(1, "check", "--path", "engine/rendering/rhi/device/types.cpp")
        self.expect(1, "claim", "TEST-A", "--owner", "alice", "--path", "engine/rendering/rhi/rhi.hpp")
        self.expect(0, "check", "--path", "engine/rendering/rhi/commands/")

    def test_missing_owner_is_input_error(self):
        self.expect(2, "claim", "TEST-A", "--path", "tools/api.py")
        self.expect(0, "check", "--path", "tools/api.py")

    def test_nonliteral_paths_are_never_reserved(self):
        for path in ("../outside", "/tmp/root", ".git/config", "C:/abs", "tools/*.py", "tools/../api"):
            with self.subTest(path=path):
                self.expect(2, "claim", "TEST-A", "--owner", "alice", "--path", path)
        self.expect(0, "claim", "TEST-A", "--owner", "alice", "--path", "tools/api")
        self.expect(1, "check", "--path", "tools\\api")

    def test_unreadable_legacy_table_stops_new_claims(self):
        ledger = self.root / "specs/rendering-work.md"
        for replacement in ("", LEGACY.replace("Active", "Unknown"), LEGACY.replace("Active", "DoneLater")):
            ledger.write_text(replacement, encoding="utf-8")
            self.expect(2, "claim", "TEST-A", "--owner", "alice", "--path", "tools/api")
        ledger.write_text(LEGACY.replace("Active", "Released"), encoding="utf-8")
        self.expect(0, "claim", "TEST-A", "--owner", "alice", "--path", "engine/rendering/rhi/device/")


def load_tests(loader, tests, pattern):
    if __package__:
        from .script_case_workers import independent_cases
    else:
        from script_case_workers import independent_cases
    # Estimate work in CLI invocations, including loop bodies. Only placement
    # uses these estimates. All invocations, subprocesses and checks still run.
    return independent_cases(tests, loader=loader, pattern=pattern, costs={
        "test_active_rendering_ledger_claims_apply_before_first_write": 3,
        "test_block_and_review_retain_ownership": 11,
        "test_concurrent_writers_get_one_winner": 3,
        "test_exclusive_resource": 4,
        "test_handoff_between_independent_participants": 11,
        "test_handoff_transfers_release_authority": 6,
        "test_missing_owner_is_input_error": 2,
        "test_new_id_is_optional_and_creates_no_claim": 3,
        "test_nonliteral_paths_are_never_reserved": 8,
        "test_paths_overlap_in_both_directions_but_not_by_string_prefix": 4,
        "test_task_and_multi_path_conflicts_are_atomic": 5,
        "test_unreadable_legacy_table_stops_new_claims": 4,
    })
