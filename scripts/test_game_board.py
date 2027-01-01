"""Check PLAY against a small registry, without relying on live task states."""
from contextlib import redirect_stdout
from io import StringIO
import json
import unittest
from unittest.mock import patch

import board
from check_docs import check_scopes, rows
from work_plan import build


def registry(*, play_done=True, paired=False):
    docs = {
        "docs/architecture.md": "### 4.1 Contract",
        "docs/TASKS.md": "| 阶段 | 数量 | 任务 | 说明 |",
        "specs/coverage.md": "| 功能组 | 阶段 | 任务 | 名称 | 章节 | 范围 | 数量 |",
    }
    records = [
        ("LIB", "010-library", "01", "LBX", "-", False, "a"),
        ("REF", "011-refactor", "01", "RFX", "-", True, "a"),
        ("PLAY", "012-game", "01", "PGX", "TASK-011-01", play_done, "a"),
    ]
    if paired:
        records.extend([
            ("M3", "004-m3", "01", "PLAY", "-", False, "旧玩法"),
            ("PLAY", "012-game", "17", "PLTREE", "-", False, "目录"),
            ("PLAY", "012-game", "18", "PLPAIR", "TASK-012-17", False, "星潮与星港"),
            ("PLAY", "012-game", "19", "PLLAYOUT", "TASK-012-18", False, "Starport"),
        ])
    index = {}
    for phase, folder, number, group, before, done, scenario in records:
        prefix = f"specs/{folder}/"
        task, fr, test = (f"{kind}-{folder[:3]}-{number}" for kind in ("TASK", "FR", "TEST"))
        report = f"evidence/{task}.md"
        state = f"Done | dev | [review]({report})" if done else "Planned | - | -"
        index.setdefault(phase, []).append(task)
        docs["specs/coverage.md"] += (
            f"\n| {group} | {phase} | {task} | X | [architecture](../docs/architecture.md) §4.1 "
            f"| tests/{group}/ | 1 |"
        )
        docs.setdefault(prefix + "spec.md", "| 需求项 | p | a | e | t | g | w | t |")
        docs[prefix + "spec.md"] += f"\n| {fr} | PRD-004 | ADR-0033 | E10 | {test} | {scenario} | b | c |"
        docs.setdefault(prefix + "tasks.md", "| 任务 | f | d | role | path | s | o | e |")
        docs[prefix + "tasks.md"] += f"\n| {task} | {fr} | {before} | Dev | tests/{group}/ | {state} |"
        docs.setdefault(prefix + "work.md", "| 子项 | name | d | yes | no | size | device | s | o | e |")
        docs[prefix + "work.md"] += f"\n| {group}-01 | host | - | yes | no | 1 | - | {state} |"
        if done:
            docs[prefix + report] = (
                "| 复核对象 | 用例 | 基线 | 制品 | 运行号 | 复核人 | 结论 |\n"
                f"| {group}-01 | {test} | rev | sdk | r1 | peer | 通过 |\n"
                f"| {task} | {test} | rev | sdk | r2 | peer | 通过 |"
            )
    for phase, tasks in index.items():
        docs["docs/TASKS.md"] += f"\n| [{phase} p](p) | {len(tasks)} | {' '.join(tasks)} | p |"
    return docs


class GameBoardTests(unittest.TestCase):
    def test_play_can_follow_ref_but_ref_cannot_wait_for_play(self):
        docs = registry()
        errors = []
        units, _ = build(docs, rows, check_scopes, errors)
        self.assertEqual(errors, [])
        play = next(u for u in units if u["phase"] == "PLAY")
        self.assertEqual((play["gate"], play["deps"]), ("Done", ["TASK-011-01"]))
        ref = "specs/011-refactor/tasks.md"
        game = "specs/012-game/tasks.md"
        docs[game] = docs[game].replace("| TASK-011-01 | Dev", "| - | Dev")
        docs[ref] = docs[ref].replace("| - | Dev", "| TASK-012-01 | Dev")
        build(docs, rows, check_scopes, errors)
        self.assertIn("TASK-011-01: later phase prerequisite TASK-012-01", errors)

    def test_phase_package_and_directory_must_match(self):
        for old, new in (("PLAY", "REF"), ("REF", "PLAY"), ("PLAY", "M0"),
                         ("012-game", "012-other")):
            with self.subTest(old=old, new=new):
                docs = {k.replace(old, new): v.replace(old, new) for k, v in registry().items()}
                errors = []
                build(docs, rows, check_scopes, errors)
                unit = "RFX-01" if old == "REF" else "PGX-01"
                self.assertIn(f"wrong execution phase {unit}", "\n".join(errors))

    def test_paused_game_package_cannot_have_an_active_writer(self):
        for state in ("Review", "Blocked"):
            with self.subTest(state=state):
                docs = registry(play_done=False)
                tasks = "specs/012-game/tasks.md"
                work = "specs/012-game/work.md"
                docs[tasks] = docs[tasks].replace("Planned | - | -", f"{state} | lead | [log](evidence/TASK-012-01.md)")
                docs[work] = docs[work].replace("Planned | - | -", "Active | dev | -")
                errors = []
                build(docs, rows, check_scopes, errors)
                self.assertIn("active PLAY unit PGX-01 under paused parent TASK-012-01", "\n".join(errors))

    def test_play_package_and_unit_must_link_their_own_report(self):
        prefix = "specs/012-game/"
        report = "evidence/TASK-012-01.md"
        wrong = "evidence/TASK-012-02.md"
        for state in ("Review", "Blocked", "Done"):
            docs = registry()
            if state != "Done":
                docs[prefix + report] = "# Pending review"
            docs[prefix + wrong] = docs[prefix + report]
            for part in ("tasks.md", "work.md"):
                docs[prefix + part] = docs[prefix + part].replace("Done |", f"{state} |")
            with self.subTest(state=state, link="correct"):
                errors = []
                build(docs, rows, check_scopes, errors)
                self.assertEqual(errors, [])
            for part, key in (("tasks.md", "TASK-012-01"), ("work.md", "PGX-01")):
                with self.subTest(state=state, link="wrong", item=key):
                    bad = dict(docs)
                    bad[prefix + part] = docs[prefix + part].replace(report, wrong)
                    errors = []
                    build(bad, rows, check_scopes, errors)
                    self.assertIn(f"{key} needs a current PLAY report {report}", "\n".join(errors))

    def test_pending_lib_and_ref_still_allow_other_evidence_links(self):
        for state in ("Review", "Blocked"):
            with self.subTest(state=state):
                docs = registry(play_done=False)
                for folder, original in (("010-library", "Planned | - | -"),
                                         ("011-refactor", "Done | dev | [review](evidence/TASK-011-01.md)")):
                    for part in ("tasks.md", "work.md"):
                        path = f"specs/{folder}/{part}"
                        docs[path] = docs[path].replace(original, f"{state} | dev | [log](review.md)")
                errors = []
                build(docs, rows, check_scopes, errors)
                self.assertEqual(errors, [])

    def test_play_requires_its_own_independent_package_and_unit_reviews(self):
        report = "specs/012-game/evidence/TASK-012-01.md"
        for old, new, item in (("r1 | peer", "r1 | dev", "PGX-01"),
                               ("r2 | peer", "r2 | dev", "TASK-012-01"),
                               ("TEST-012-01", "TEST-011-01", "PGX-01"),
                               ("通过", "未测", "TASK-012-01")):
            with self.subTest(old=old):
                docs = registry()
                docs[report] = docs[report].replace(old, new)
                errors = []
                build(docs, rows, check_scopes, errors)
                self.assertIn(f"independent PLAY review for {item}", "\n".join(errors))
        docs = registry()
        docs[report.replace("012-game", "011-refactor")] = docs.pop(report)
        errors = []
        build(docs, rows, check_scopes, errors)
        self.assertIn("independent PLAY review for PGX-01", "\n".join(errors))

    def test_cli_and_html_keep_play_separate_from_previous_phases(self):
        docs = registry(play_done=False, paired=True)

        def check(root, *, board):
            errors = []
            units, packages = build(docs, rows, check_scopes, errors)
            board.update(units=units, packages=packages, readiness=[])
            return errors, "checked"

        with patch.object(board, "check", check), patch.object(board, "_write_html_atomic") as write:
            with patch("sys.argv", ["board.py", "--phase", "PLAY", "--html", "snapshot.html"]):
                with redirect_stdout(StringIO()) as out:
                    self.assertEqual(board.main(), 0)
        text = out.getvalue()
        for expected in ("LIB 研发交付 0/1", "REF 研发交付 1/1", "PGX-01 可准备", "PLTREE-01 可准备"):
            self.assertIn(expected, text)
        self.assertNotIn("LBX-01", text)
        self.assertNotIn("PLAY-01", text)
        html = write.call_args.args[1]
        for output in (html, text):
            self.assertIn("PLAY 星潮与星港双游戏重构", output)
            self.assertIn("specs/012-game/plan.md", output)
            self.assertIn("games/README.md", output)
        for contract in ("dual-project", "layout"):
            self.assertIn(f"specs/012-game/contracts/{contract}.md", text)
        self.assertIn("specs/012-game/work.md", html)
        payload = json.loads(html.split('id="data">', 1)[1].split("</script>", 1)[0])
        self.assertEqual(payload["phase"], "PLAY")
        self.assertEqual({u["phase"] for u in payload["units"]}, {"M3", "LIB", "REF", "PLAY"})
        play = [u for u in payload["units"] if u["phase"] == "PLAY"]
        self.assertIn(f"PLAY 研发交付 0/{len(play)}", text)
        parents = {u["group"]: u["parent"] for u in play}
        self.assertNotIn("PLAY", parents)
        for number, group in (("17", "PLTREE"), ("18", "PLPAIR"), ("19", "PLLAYOUT")):
            self.assertEqual(parents[group], f"TASK-012-{number}")
            self.assertIn(group, html.split('<script>')[1])


if __name__ == "__main__":
    unittest.main()
