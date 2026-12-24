"""Mutation tests for the four-level work registry, without writing to the real registry."""
import json
import unittest

from board import render
from check_docs import check_scopes, rows
from work_plan import build, readiness


def table(header, *records):
    return "\n".join("| " + row + " |" for row in [header, *records])


class WorkTests(unittest.TestCase):
    def setUp(self):
        self.docs = {
            "docs/TASKS.md": table("阶段 | 项数 | 来源 | 顺序",
                "[M0 a](p) | 1 | TASK-001-01 | a", "[M1 b](p) | 1 | TASK-002-01 | b"),
            "docs/mod.md": "## 1. Values",
            "specs/coverage.md": table("功能组 | stage | parent | name | spec | paths | n",
                "ONE | M0 | TASK-001-01 | A | [mod](../docs/mod.md) §1 | engine/a/ | 2",
                "TWO3 | M1 | TASK-002-01 | B | [mod](../docs/mod.md) §1 | engine/b/ | 1")
        }
        for stage, group, scope, dep in [(0, "ONE", "a", "-"), (1, "TWO3", "b", "TASK-001-01")]:
            p = f"specs/00{stage+1}-m{stage}/"
            key = f"00{stage+1}-01"
            self.docs[p+"tasks.md"] = table("任务 | f | d | role | path | s | o | e",
                f"TASK-{key} | FR-{key} | {dep} | Dev | engine/{scope}/ | Active | Alice | -")
            self.docs[p+"spec.md"] = table("需求项 | p | a | e | t | g | w | t",
                f"FR-{key} | PRD-001 | ADR-0001 | E01 | TEST-{key} | input | use | result")
            self.docs[p+"work.md"] = table("子项 | name | d | yes | no | size | device | s | o | e",
                f"{group}-01 | first | - | result | error | 2 | - | Planned | - | -")
        self.work = "specs/001-m0/work.md"
        self.docs[self.work] += "\n| ONE-02 | next | ONE-01 | ok | failed | 1 | GPU | Planned | - | - |"

    def plan(self, expected=""):
        errors = []
        units, packages = build(self.docs, rows, check_scopes, errors)
        if expected:
            self.assertIn(expected, "\n".join(errors))
        else:
            self.assertEqual(errors, [])
        return units, packages

    def mutate(self, path, old, new, expected):
        self.assertIn(old, self.docs[path])
        self.docs[path] = self.docs[path].replace(old, new, 1)
        self.plan(expected)

    def test_dependencies(self):
        u, _ = self.plan()
        self.assertEqual([x["gate"] for x in u], ["可准备", "等前置", "等前置"])
        self.assertEqual(u[2]["waiting"], ["TASK-001-01"])
        self.assertEqual(u[2]["test"], "TEST-002-01")

    def test_missing_child(self):
        self.docs[self.work] = self.docs[self.work].rsplit("\n", 1)[0]
        self.plan("missing child ONE-02")

    def test_duplicate_child(self):
        self.mutate(self.work, "ONE-02", "ONE-01", "duplicate unit")

    def test_invalid_section(self):
        self.mutate("specs/coverage.md", "§1", "§2", "missing section")

    def test_new_chapter(self):
        self.docs["docs/mod.md"] += "\n## 2. Extra"
        self.plan("unmapped chapter")

    def test_scope(self):
        self.mutate("specs/coverage.md", "engine/a/", "engine/abc/", "outside TASK-001-01")

    def test_missing_negative(self):
        self.mutate(self.work, "| failed |", "| - |", "incomplete acceptance")

    def test_unknown_dependency(self):
        self.mutate(self.work, "next | ONE-01", "next | GHOST-01", "unknown prerequisite")

    def test_cycle_through_parent(self):
        self.mutate(self.work, "first | -", "first | TASK-001-01", "execution cycle")

    def test_reverse_phase(self):
        self.mutate(self.work, "first | -", "first | TWO3-01", "later phase prerequisite")

    def test_index_mismatch(self):
        self.mutate("docs/TASKS.md", "M0 a", "M1 a", "wrong phase")

    def test_active_requires_owner(self):
        self.mutate(self.work, "Planned", "Active", "missing owner")

    def test_evidence(self):
        self.mutate(self.work, "Planned | -", "Review | Alice", "missing evidence")

    def test_reject_premature_ready(self):
        self.mutate(self.work, "GPU | Planned", "GPU | Ready", "unfinished prerequisite")

    def test_done_requires_children(self):
        self.mutate("specs/001-m0/tasks.md", "Active", "Done", "unfinished child")

    def test_device_conflict(self):
        self.docs[self.work] = self.docs[self.work].replace("next | ONE-01", "next | -").replace(
            "2 | - |", "2 | GPU |").replace("Planned | -", "Active | Alice")
        self.plan("resource conflict")

    def test_external_device(self):
        self.docs[self.work] = self.docs[self.work].replace("2 | - |", "2 | GPU |")
        self.assertEqual(self.plan()[0][0]["gate"], "待核环境")

    def test_sibling_reservation_blocks_dispatch_until_release(self):
        original = self.docs[self.work].replace("next | ONE-01", "next | -")
        for state in ("Active", "Review", "Blocked", "Done"):
            for pending in ("Planned", "Ready"):
                with self.subTest(state=state, pending=pending):
                    self.docs[self.work] = original.replace(
                        "Planned | - | -", f"{state} | Alice | [proof](p)", 1
                    ).replace("GPU | Planned", f"- | {pending}")
                    gate = self.plan()[0][1]["gate"]
                    if state == "Done":
                        self.assertEqual(gate, "Ready" if pending == "Ready" else "可准备")
                    else:
                        self.assertEqual(gate, "范围占用")

    def test_sibling_scope_uses_group_paths_not_entire_parent(self):
        self.docs["specs/coverage.md"] = self.docs["specs/coverage.md"].replace(
            "engine/a/ | 2", "engine/a/lib/ | 1"
        ) + "\n| ALT | M0 | TASK-001-01 | C | [mod](../docs/mod.md) §1 | engine/a/lib2/ | 1 |"
        self.docs[self.work] = self.docs[self.work].replace(
            "Planned | - | -", "Active | Alice | -", 1
        ).replace("ONE-02 | next | ONE-01", "ALT-01 | next | -")
        self.assertEqual(self.plan()[0][1]["gate"], "待核环境")
        self.docs["specs/coverage.md"] = self.docs["specs/coverage.md"].replace(
            "engine/a/lib2/", "engine/a/LIB/file.cpp")
        self.assertEqual(self.plan()[0][1]["gate"], "范围占用")

    def test_snapshot_contains_no_injected_script(self):
        units, packages = self.plan()
        units[0]["title"] = "</script><script>alert(1)</script>"
        html = render(dict(units=units, packages=packages, phase=""))
        self.assertNotIn(units[0]["title"], html)
        payload = html.split('id="data">', 1)[1].split("</script>", 1)[0]
        self.assertEqual(json.loads(payload)["units"], units)


    def add_industrial(self):
        self.docs["docs/TASKS.md"] += "\n| [IA correction](p) | 1 | TASK-009-01 | A |"
        self.docs["specs/coverage.md"] += (
            "\n| FIX | IA | TASK-009-01 | Recovery | [mod](../docs/mod.md) §1 | engine/f/ | 1 |")
        for file in ("spec", "tasks", "work"):
            src = self.docs[f"specs/002-m1/{file}.md"]
            self.docs[f"specs/009-industrial/{file}.md"] = (
                src.replace("002-01", "009-01").replace("engine/b/", "engine/f/")
                .replace("TWO3-01", "FIX-01").replace("TASK-001-01", "-"))

    def test_independent_industrial_task_while_milestone_pending(self):
        self.add_industrial()
        units, _ = self.plan()
        self.assertEqual(units[-1]["gate"], "可准备")
        self.assertEqual(units[2]["gate"], "等前置")
        self.mutate("specs/009-industrial/work.md", "first | -", "first | GHOST-01",
                    "unknown prerequisite")

    def test_industrial_prerequisite_cannot_be_added_to_m5_or_earlier(self):
        self.add_industrial()
        self.mutate(self.work, "first | -", "first | FIX-01", "later phase prerequisite")

    def test_malformed_markdown_tables_and_missing_tasks_file_fail_closed(self):
        # Missing cells / malformed row in work.md
        self.docs[self.work] += "\n| ONE-03 | broken | - | ok |"
        self.plan("expected 10 nonempty cells")

        # Reset and verify a spec folder missing tasks.md is NOT silently skipped
        self.setUp()
        del self.docs["specs/002-m1/tasks.md"]
        self.plan("specs/002-m1/tasks.md: missing or empty table 任务")

    def test_fenced_code_blocks_do_not_fake_or_pollute_headings(self):
        # Fake heading inside fenced code block must not trigger unmapped chapter
        self.docs["docs/mod.md"] += "\n```markdown\n## 2. Example Only\n```\n~~~md\n## 3. Tilde Fence\n~~~"
        self.plan()

        # And a coverage.md reference to a heading that ONLY exists inside a fence must fail
        self.mutate("specs/coverage.md", "§1", "§1,2", "missing section docs/mod.md §2")

    def test_malformed_section_tokens_and_scope_path_traversal_rejected(self):
        self.mutate("specs/coverage.md", "§1", "§1,,1", "missing section")

        self.setUp()
        self.mutate("specs/coverage.md", "engine/a/", "engine/a/../b/", "outside TASK-001-01 scope")

        self.setUp()
        from work_plan import contains
        self.assertFalse(contains("", "engine/a"))
        self.assertFalse(contains(".", "engine/a"))
        self.assertFalse(contains("engine/a/", "engine/a/../b"))
        self.assertFalse(contains("engine/a/", "engine\\a\\file.cpp"))
        self.assertFalse(contains("engine/a/", "engine/a\x00/file.cpp"))
        self.assertTrue(contains("engine/a/", "engine/a/sub/file.cpp"))

    def test_duplicate_ids_across_spec_tasks_coverage_and_index(self):
        # Duplicate FR in spec.md
        self.docs["specs/001-m0/spec.md"] += (
            "\n| FR-001-01 | PRD-001 | ADR-0001 | E01 | TEST-001-02 | a | b | c |"
        )
        self.plan("invalid or duplicate requirement FR-001-01")

        # Duplicate TEST in spec.md
        self.setUp()
        self.docs["specs/001-m0/spec.md"] += (
            "\n| FR-001-02 | PRD-001 | ADR-0001 | E01 | TEST-001-01 | a | b | c |"
        )
        self.plan("duplicate test TEST-001-01")

        # Duplicate TASK in tasks.md
        self.setUp()
        self.docs["specs/001-m0/tasks.md"] += (
            "\n| TASK-001-01 | FR-001-01 | - | Dev | engine/a/ | Active | Alice | - |"
        )
        self.plan("invalid or duplicate package TASK-001-01")

        # Invalid unit suffix -00
        self.setUp()
        self.mutate(self.work, "ONE-02", "ONE-00", "unknown or duplicate unit ONE-00")

        # Duplicate phase row in docs/TASKS.md
        self.setUp()
        self.docs["docs/TASKS.md"] += "\n| [M0 dup](p) | 1 | TASK-001-01 | a |"
        self.plan("duplicate phase M0")

    def test_malformed_tasks_index_ranges_and_prereq_lists(self):
        # Reversed range in docs/TASKS.md
        self.mutate("docs/TASKS.md", "TASK-001-01", "TASK-001-05 至 01", "invalid task range")

        # Malformed TASK token in docs/TASKS.md
        self.setUp()
        self.mutate("docs/TASKS.md", "TASK-001-01", "TASK-001-999", "malformed task reference")

        # Malformed prerequisite list (trailing comma, space, duplicate)
        for bad_dep, expected in (
            ("ONE-01,", "malformed prerequisite list"),
            ("ONE-01, ONE-01", "malformed prerequisite list"),
            ("ONE-01,ONE-01", "duplicate prerequisite ONE-01"),
        ):
            with self.subTest(bad_dep=bad_dep):
                self.setUp()
                self.mutate(self.work, "next | ONE-01", f"next | {bad_dep}", expected)

    def test_cycle_detection_self_direct_multihop_and_multiple_disconnected(self):
        # 1. Self-loop on unit
        self.mutate(self.work, "first | -", "first | ONE-01", "execution cycle: ONE-01 -> ONE-01")

        # 2. Direct 2-node cycle
        self.setUp()
        self.mutate(self.work, "first | -", "first | ONE-02", "execution cycle: ONE-01 -> ONE-02 -> ONE-01")

        # 3. Multiple disconnected cycles reported together deterministically
        self.setUp()
        self.docs[self.work] = self.docs[self.work].replace("first | -", "first | ONE-02", 1)
        self.docs["specs/002-m1/work.md"] = self.docs["specs/002-m1/work.md"].replace(
            "first | -", "first | TWO3-01", 1
        )
        errors = []
        build(self.docs, rows, check_scopes, errors)
        cycles = [e for e in errors if e.startswith("execution cycle:")]
        self.assertEqual(cycles, [
            "execution cycle: ONE-01 -> ONE-02 -> ONE-01",
            "execution cycle: TWO3-01 -> TWO3-01",
        ])

    def test_reserved_units_without_device_do_not_collide_on_dash(self):
        self.docs["specs/coverage.md"] = self.docs["specs/coverage.md"].replace(
            "engine/a/ | 2", "engine/a/lib1/ | 1"
        ) + "\n| ALT | M0 | TASK-001-01 | C | [mod](../docs/mod.md) §1 | engine/a/lib2/ | 1 |"
        self.docs[self.work] = self.docs[self.work].replace(
            "Planned | - | -", "Active | Alice | -", 1
        ).replace(
            "ONE-02 | next | ONE-01 | ok | failed | 1 | GPU | Planned | - | -",
            "ALT-01 | next | - | ok | failed | 1 | - | Active | Bob | -",
        )
        units, _ = self.plan()
        self.assertEqual([u["status"] for u in units[:2]], ["Active", "Active"])

    def test_deterministic_output_and_errors_across_docs_dict_permutations(self):
        # Valid registry: shuffled dict key orders must produce byte-identical JSON outputs
        keys = list(self.docs.keys())
        baseline_units, baseline_pkgs = self.plan()
        baseline_json = json.dumps({"units": baseline_units, "packages": baseline_pkgs}, sort_keys=False)

        for perm in (list(reversed(keys)), keys[2:] + keys[:2]):
            reordered = {k: self.docs[k] for k in perm}
            errs = []
            u, p = build(reordered, rows, check_scopes, errs)
            self.assertEqual(errs, [])
            self.assertEqual(json.dumps({"units": u, "packages": p}, sort_keys=False), baseline_json)

        # Invalid registry with multiple unmapped chapters + multiple cycles: errors list is identical
        self.docs["docs/alpha.md"] = "## 1. Unmapped A"
        self.docs["docs/zeta.md"] = "## 1. Unmapped Z"
        self.docs[self.work] = self.docs[self.work].replace("first | -", "first | ONE-02", 1)
        self.docs["specs/002-m1/work.md"] = self.docs["specs/002-m1/work.md"].replace(
            "first | -", "first | TWO3-01", 1
        )
        bad_keys = list(self.docs.keys())
        err_fwd, err_rev = [], []
        build({k: self.docs[k] for k in bad_keys}, rows, check_scopes, err_fwd)
        build({k: self.docs[k] for k in reversed(bad_keys)}, rows, check_scopes, err_rev)
        self.assertTrue(err_fwd)
        self.assertEqual(err_fwd, err_rev)


class AssessmentTests(unittest.TestCase):
    def setUp(self):
        self.lines = [f"{i:02} | d{i} | L2 | 部分接入 | 待验 | FIX-01 | retry | [proof](p)"
                      for i in range(1, 27)]
        self.units = [dict(id="FIX-01", phase="IA", status="Planned")]

    def assess(self, expected=""):
        name = "docs/engineering/PRODUCTION_READINESS.md"
        docs = {name: table("领域号 | 名称 | 等级 | 集成 | 生产 | 主项 | 缺口 | 证据", *self.lines)}
        errors = []
        result = readiness(docs, rows, self.units, errors)
        if expected:
            self.assertIn(expected, "\n".join(errors))
        else:
            self.assertEqual(errors, [])
        return result

    def test_done_does_not_imply_production(self):
        self.units[0]["status"] = "Done"
        self.assertEqual(self.assess()[0]["release"], "待验")

    def test_archived_animation_is_validated_but_not_counted(self):
        expected = [f"{i:02}" for i in range(1, 27) if i != 17]
        self.assertEqual([row["id"] for row in self.assess()], expected)
        self.lines.append(self.lines.pop(16))
        self.assertEqual([row["id"] for row in self.assess()], expected)
        self.lines[-1] = self.lines[-1].replace("L2", "L9")
        self.assess("invalid maturity")
        self.lines.pop()
        self.assertEqual([row["id"] for row in self.assess()], expected)
        self.lines.pop()
        self.assess("expected domains")

    def test_missing_and_duplicate_domain(self):
        self.lines[-1] = self.lines[0]
        self.assess("duplicate domain")
        self.lines.pop()
        self.assess("expected domains")

    def test_maturity_and_production_require_separate_evidence(self):
        self.lines[0] = self.lines[0].replace("L2", "L3")
        self.assess("missing formal integration")
        self.lines[0] = self.lines[0].replace("部分接入", "正式接入").replace("待验", "就绪")
        self.assess("premature production")
        self.lines[0] = self.lines[0].replace("L3", "L4")
        self.assess("unfinished industrial unit")
        self.units[0]["status"] = "Done"
        self.assess()

    def test_reject_invalid_assessment(self):
        original = self.lines[0]
        for old, new, error in [("L2", "L9", "invalid maturity"), ("部分接入", "?", "invalid integration"),
                                ("待验", "?", "invalid production"), ("FIX-01", "BASE-01", "missing industrial"),
                                ("[proof](p)", "-", "missing industrial")]:
            with self.subTest(field=old):
                self.lines[0] = original.replace(old, new)
                self.assess(error)

    def test_readiness_output_is_deterministic_regardless_of_row_order(self):
        expected = self.assess()
        self.lines.reverse()
        self.assertEqual(self.assess(), expected)
        self.lines = self.lines[7:] + self.lines[:7]
        self.assertEqual(self.assess(), expected)

    def test_readiness_rejects_invalid_domain_id_and_malformed_markdown(self):
        self.lines[0] = self.lines[0].replace("01 |", "99 |", 1)
        self.assess("invalid domain 99")

        self.setUp()
        self.lines[0] = "01 | d1 | L2 | 部分接入"
        self.assess("expected 8 nonempty cells")


if __name__ == "__main__":
    unittest.main()
