"""Exercise REF scheduling and display with an in-memory registry."""
from contextlib import redirect_stdout
from io import StringIO
import unittest
from unittest.mock import patch

import board
from check_docs import check_scopes, rows
from work_plan import build


class RefactorBoardTests(unittest.TestCase):
    def register(self, phase="REF", number="011", folder="011-refactor", *,
                 reviewer="peer", evidence_folder=None, paused=False):
        prefix = f"specs/{folder}/"
        task, fr, test = (f"{name}-{number}-01" for name in ("TASK", "FR", "TEST"))
        report = f"evidence/{task}.md"
        package = "Review | lead | [log](review.md)" if paused else "Active | lead | -"
        status = "Active | dev | -" if paused else f"Done | dev | [log]({report})"
        docs = {
            "docs/architecture.md": "### 4.1 Contract",
            "docs/TASKS.md": f"| 阶段 | 项数 | 来源 | 顺序 |\n| [{phase} p](p) | 1 | {task} | p |",
            "specs/coverage.md": (
                "| 功能组 | phase | parent | title | spec | path | n |\n"
                f"| RX | {phase} | {task} | X | [architecture](../docs/architecture.md) §4.1 | sdk/x | 2 |"
            ),
            prefix + "spec.md": (
                "| 需求项 | p | a | e | t | g | w | t |\n"
                f"| {fr} | PRD-009 | ADR-0034 | E10 | {test} | a | b | c |"
            ),
            prefix + "tasks.md": (
                "| 任务 | f | d | role | path | s | o | e |\n"
                f"| {task} | {fr} | - | Dev | sdk/x | {package} |"
            ),
            prefix + "work.md": (
                "| 子项 | name | d | yes | no | size | device | s | o | e |\n"
                f"| RX-01 | types | - | yes | no | 1 | - | {status} |\n"
                "| RX-02 | reload | RX-01 | yes | no | 2 | - | Planned | - | - |"
            ),
            (evidence_folder or prefix) + report: (
                "| 复核对象 | 用例 | 基线 | 制品 | 运行号 | 复核人 | 结论 |\n"
                f"| RX-01 | {test} | rev | sdk | r1 | {reviewer} | 通过 |"
            ),
        }
        errors = []
        units, _ = build(docs, rows, check_scopes, errors)
        return units, errors

    def test_phase_package_and_directory_must_match(self):
        for mismatch in [("REF", "010", "010-library"), ("LIB", "011", "011-refactor"),
                         ("M0", "011", "011-m0"), ("REF", "011", "011-other")]:
            with self.subTest(mismatch=mismatch):
                _, errors = self.register(*mismatch)
                self.assertIn("wrong execution phase RX-01", "\n".join(errors))

    def test_release_requires_an_independent_review_in_the_refactor_spec(self):
        for invalid in [dict(reviewer="dev"), dict(evidence_folder="specs/010-library/")]:
            with self.subTest(invalid=invalid):
                _, errors = self.register(**invalid)
                self.assertIn("independent REF review for RX-01", "\n".join(errors))
        _, errors = self.register(paused=True)
        self.assertIn("active REF unit RX-01 under paused parent", "\n".join(errors))

    def test_refactor_display_keeps_library_totals_separate(self):
        units, errors = self.register()
        self.assertEqual(errors, [])
        self.assertEqual([u["gate"] for u in units], ["Done", "可准备"])
        units.append(dict(units[1], phase="LIB", id="LBX-01"))

        def registry(root, *, board):
            board.update(units=units, readiness=[])
            return [], "checked"

        with patch.object(board, "check", registry), patch("sys.argv", ["board.py", "--phase", "REF"]):
            with redirect_stdout(StringIO()) as out:
                self.assertEqual(board.main(), 0)
        text = out.getvalue()
        self.assertIn("LIB 研发交付 0/1", text)
        self.assertIn("REF 研发交付 1/2", text)
        self.assertIn("RX-02 可准备", text)
        self.assertNotIn("LBX-01", text)
        html = board.render({"units": units, "packages": {}, "phase": "REF"})
        self.assertIn("REF 架构重构", html)
        for report in (html, text):
            self.assertIn("specs/011-refactor/plan.md", report)


if __name__ == "__main__":
    unittest.main()
