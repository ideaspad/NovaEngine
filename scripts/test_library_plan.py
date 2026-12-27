"""Exercise the library work register without changing the real task or claim tables."""
import unittest

from check_docs import check_scopes, rows
from work_plan import _check_platform_handoffs, build, readiness


class LibraryPlanTests(unittest.TestCase):
    def platforms(self, *, status="Active", ports="Active", change=None):
        probes = "TASK-010-07"
        delivery = "TASK-010-13"
        audit = "TASK-010-14"
        packages = {probes: {"status": ports}, delivery: {"status": status}, audit: {"status": "Planned"}}
        common = ["TASK-010-06", "TASK-010-10", "TASK-010-12"]
        deps = {delivery: common.copy(), audit: [probes, delivery]}
        units = {}
        for index, source in enumerate((1, 3, 5, 4, 2), 1):
            ship = f"LBSHIP-{index:02}"
            port = f"LBPORT-{source:02}"
            units[ship] = {"parent": delivery}
            units[port] = {"parent": probes}
            deps[ship] = [port, *common]
        deps["LBSHIP-05"].append("LBSHIP-03")
        if change:
            change(deps)
        errors = []
        _check_platform_handoffs(packages, units, deps, errors)
        return errors

    def test_individual_platforms_start_before_the_full_probe_matrix_is_approved(self):
        for state in ("Ready", "Active", "Review"):
            with self.subTest(state=state):
                self.assertEqual(self.platforms(status=state), [])
        self.assertIn("cannot close before", "\n".join(self.platforms(status="Done")))
        self.assertEqual(self.platforms(status="Done", ports="Done"), [])

    def test_platform_prerequisites_cannot_be_dropped_or_reassigned(self):
        for index, expected in enumerate((1, 3, 5, 4, 2), 1):
            unit, probe = f"LBSHIP-{index:02}", f"LBPORT-{expected:02}"
            for replacement in (None, f"LBPORT-{expected % 5 + 1:02}"):
                with self.subTest(unit=unit, replacement=replacement):
                    def change(deps):
                        deps[unit].remove(probe)
                        if replacement:
                            deps[unit].append(replacement)
                    self.assertIn(f"{unit}: requires its platform probe {probe}", self.platforms(change=change))

    def test_web_identity_and_package_gates_cannot_be_bypassed(self):
        for key, edit, message in (
                ("LBSHIP-05", lambda d: d.remove("LBSHIP-03"), "same Web delivery"),
                ("LBSHIP-03", lambda d: d.append("TASK-010-07"), "requires its platform probe"),
                ("LBSHIP-03", lambda d: d.append("LBSHIP-02"), "requires its platform probe"),
                ("TASK-010-13", lambda d: d.append("TASK-010-07"), "common prerequisites"),
                ("TASK-010-13", lambda d: d.remove("TASK-010-10"), "common prerequisites"),
                ("TASK-010-14", lambda d: d.remove("TASK-010-13"), "requires both"),
                ("TASK-010-14", lambda d: d.remove("TASK-010-07"), "requires both")):
            with self.subTest(key=key, message=message):
                self.assertIn(message, "\n".join(self.platforms(change=lambda deps: edit(deps[key]))))

    def register(self, phase="LIB", package="010", folder="010-library", edit=None):
        prefix = "specs/" + folder + "/"
        task = "TASK-" + package + "-01"
        fr = "FR-" + package + "-01"
        docs = {
            "docs/architecture.md": "### 4.1 Contract",
            "docs/TASKS.md": f"| 阶段 | 项数 | 来源 | 顺序 |\n| [{phase} p](p) | 1 | {task} | p |",
            "specs/coverage.md": (
                "| 功能组 | phase | parent | title | spec | path | n |\n"
                f"| LIBX | {phase} | {task} | X | [architecture](../docs/architecture.md) §4.1 | engine/x | 2 |"
            ),
            prefix + "spec.md": (
                "| 需求项 | p | a | e | t | g | w | t |\n"
                f"| {fr} | PRD-001 | ADR-0033 | E10 | TEST-{package}-01 | a | b | c |"
            ),
            prefix + "tasks.md": (
                "| 任务 | f | d | role | path | s | o | e |\n"
                f"| {task} | {fr} | - | Dev | engine/x | Planned | - | - |"
            ),
            prefix + "work.md": (
                "| 子项 | name | d | yes | no | size | device | s | o | e |\n"
                "| LIBX-01 | first | - | yes | no | 1 | - | Planned | - | - |\n"
                "| LIBX-02 | second | LIBX-01 | yes | no | 2 | - | Planned | - | - |"
            ),
        }
        if edit:
            edit(docs, prefix)
        errors = []
        units, _ = build(docs, rows, check_scopes, errors)
        return units, errors

    def test_library_gates_do_not_change_industrial_readiness(self):
        units, errors = self.register()
        self.assertEqual(errors, [])
        self.assertEqual([u["gate"] for u in units], ["可准备", "等前置"])
        self.assertEqual([u["phase"] for u in units], ["LIB", "LIB"])
        source = {"docs/engineering/PRODUCTION_READINESS.md":
                  "| 领域号 | a | b | c | d | e | f | g |\n"
                  "| 01 | Test | L3 | 正式接入 | 待验 | LIBX-01 | gap | [note](e) |"}
        readiness(source, rows, units, errors)
        self.assertTrue(any("missing industrial unit, check or evidence for 01" in error for error in errors), errors)

    def test_library_requires_its_own_phase_folder_and_packages(self):
        for args in [("LIB", "009", "009-industrial"), ("LIB", "010", "010-m0"),
                     ("M0", "010", "010-m0"), ("IA", "010", "010-library")]:
            with self.subTest(args=args):
                _, errors = self.register(*args)
                self.assertIn("wrong execution phase LIBX-01", "\n".join(errors))

    def test_blocked_platform_does_not_reserve_another_platform(self):
        def edit(docs, prefix):
            docs[prefix + "tasks.md"] = docs[prefix + "tasks.md"].replace("Planned | -", "Active | lead")
            path = prefix + "work.md"
            docs[path] = (docs[path].replace("Planned | - | -", "Blocked | A | [report](a)", 1)
                          .replace("second | LIBX-01", "second | -") +
                          "\n\n| 分端子范围 | 并行子项 |\n"
                          "| engine/x/ios/ | LIBX-01 |\n"
                          "| engine/x/web/ | LIBX-02 |")
        units, errors = self.register(edit=edit)
        self.assertEqual(errors, [])
        self.assertEqual([u["gate"] for u in units], ["Blocked", "可准备"])
        self.assertEqual(units[1]["paths"], "engine/x/web/")

    def test_paused_package_cannot_have_an_active_writer(self):
        for state in ("Review", "Blocked"):
            with self.subTest(state=state):
                def edit(docs, prefix):
                    t, w = prefix + "tasks.md", prefix + "work.md"
                    docs[t] = docs[t].replace("Planned | - | -", f"{state} | lead | [log](a)")
                    docs[w] = docs[w].replace("Planned | -", "Active | dev", 1)

                _, errors = self.register(edit=edit)
                self.assertIn("active LIB unit LIBX-01 under paused parent TASK-010-01", "\n".join(errors))

    def test_package_cannot_reuse_its_child_review_as_a_package_result(self):
        report = "evidence/TASK-010-01.md"
        for final, valid in [
            ("", False),
            ("| TASK-010-01 | TEST-010-02 | rev | lib | r3 | peer | 通过 |", False),
            ("| TASK-010-01 | TEST-010-01 | rev | lib | - | peer | 通过 |", False),
            ("| TASK-010-01 | TEST-010-01 | rev | lib | r3 | lead | 通过 |", False),
            ("| TASK-010-01 | TEST-010-01 | rev | lib | r3 | peer | 通过 |", True),
        ]:
            with self.subTest(final=final):
                def edit(docs, prefix):
                    for name, owner in [("tasks.md", "lead"), ("work.md", "dev")]:
                        path = prefix + name
                        docs[path] = docs[path].replace("Planned | - | -", f"Done | {owner} | [log]({report})")
                    docs[prefix + report] = (
                        "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                        "| LIBX-01 | TEST-010-01 | rev | lib | r1 | peer | 通过 |\n"
                        "| LIBX-02 | TEST-010-01 | rev | lib | r2 | peer | 通过 |\n" + final)
                _, errors = self.register(edit=edit)
                if valid:
                    self.assertEqual(errors, [])
                else:
                    self.assertIn("independent LIB review for TASK-010-01", "\n".join(errors))

    def test_parallel_scope_must_be_disjoint_and_inside_its_group(self):
        for key, paths, message in [
            ("LIBX-02", "engine/other/", "outside LIBX-02 group scope"),
            ("LIBX-02", "engine/x/ios/data", "overlapping scopes"),
            ("LIBX-01", "engine/x/web/", "duplicate parallel unit"),
            ("LIBX-03", "engine/x/web/", "parallel scope without execution unit"),
        ]:
            with self.subTest(key=key, paths=paths):
                def edit(docs, prefix):
                    docs[prefix + "work.md"] += (
                        "\n\n| 分端子范围 | 并行子项 |\n| engine/x/ios/ | LIBX-01 |\n"
                        f"| {paths} | {key} |")
                _, errors = self.register(edit=edit)
                self.assertIn(message, "\n".join(errors))

    def test_only_reviewed_library_evidence_can_unlock_the_next_unit(self):
        for link, reviewer, verdict, expected in [
            ("old-core.md", "B", "通过", "current LIB report"),
            ("evidence/TASK-010-01.md", "A", "通过", "independent LIB review"),
            ("evidence/TASK-010-01.md", "B", "未测", "independent LIB review"),
            ("evidence/TASK-010-01.md", "B", "通过", ""),
        ]:
            with self.subTest(link=link, reviewer=reviewer, verdict=verdict):
                def edit(docs, prefix):
                    path = prefix + "work.md"
                    docs[path] = docs[path].replace("Planned | - | -", f"Done | A | [report]({link})", 1)
                    docs[prefix + "tasks.md"] = docs[prefix + "tasks.md"].replace("Planned | -", "Active | lead")
                    docs[prefix + link] = (
                        "| 复核对象 | 用例 | 基线 | 制品 | 运行号 | 复核人 | 结论 |\n"
                        f"| LIBX-01 | TEST-010-01 | rev1 | lib1 | run1 | {reviewer} | {verdict} |")
                units, errors = self.register(edit=edit)
                if expected:
                    self.assertIn(expected, "\n".join(errors))
                else:
                    self.assertEqual(errors, [])
                    self.assertEqual(units[1]["gate"], "可准备")
