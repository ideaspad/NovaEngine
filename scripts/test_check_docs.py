"""Exercise the gate with a disposable project, independent of live task states."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import check_docs
from check_docs import check, cpp_violations

SPEC = "specs/999-fixture/"
TASKS = SPEC + "tasks.md"
SCENARIOS = SPEC + "spec.md"
EVIDENCE = "[run](../../docs/HANDOFF.md)"


class DocsTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        for doc in ("README", "AGENTS", "CLAUDE", "CHANGELOG", "docs/CONSTITUTION",
                    "docs/TASKS", "docs/HANDOFF", "specs/README"):
            self.write(doc + ".md", "# Fixture")
        for part in ("research", "plan", "data-model", "contracts/README"):
            self.write(SPEC + part + ".md", "# Fixture")
        self.write("docs/product/PRD.md", "| 需求 | user | goal | evidence |\n| PRD-001 | u | g | e |")
        self.write("docs/roadmap.md", "| **E01** | fixture |")
        adrs = []
        for i in range(1, 11):
            key = f"ADR-{i:04d}"
            adrs.append(key)
            self.write(f"docs/adr/{i:04d}-fixture.md",
                       f"# {key} fixture\n状态：Proposed\n原编号：A{i:02d}")
        self.write(SCENARIOS, "# SPEC-999 fixture\n| 需求项 | product | adr | exp | test | g | w | t |\n"
                   f"| FR-999-01 | PRD-001 | {','.join(adrs)} | E01 | TEST-999-01 | a | b | c |\n"
                   "| FR-999-02 | PRD-001 | ADR-0001 | E01 | TEST-999-02 | d | e | f |")
        self.write(TASKS, "| 任务 | fr | dep | role | scope | status | owner | evidence |\n"
                   "| TASK-999-01 | FR-999-01 | - | A | engine/ui/ | Active | Alice | - |\n"
                   "| TASK-999-02 | FR-999-02 | - | B | engine/ui2/ | Active | Bob | - |")
        self.write("docs/INDEX.md", "\n".join(
            f"[ref](../{p.relative_to(self.root).as_posix()})" for p in self.root.rglob("*.md")))

    def write(self, name, content):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")

    def replace(self, name, before, after):
        body = (self.root / name).read_text(encoding="utf-8")
        self.assertIn(before, body)
        self.write(name, body.replace(before, after, 1))

    def expect_error(self, substring):
        errors, _ = check(self.root)
        self.assertIn(substring, "\n".join(errors))

    def test_distinct_paths_and_code_block(self):
        self.write("README.md", "```text\n[example](absent.md)\n```\n")
        self.assertEqual(check(self.root)[0], [])

    def test_cpp_foundation_and_literals(self):
        self.write("engine/test.hpp", '#include <stdint.h>\n#include "nova/array.hpp"\n'
                   '// std:: in comment\n/* #include <vector> */\n'
                   'const char* msg = R"(std::string)";\nuint32_t value = 0;\n')
        self.assertEqual(check(self.root)[0], [])

    def test_cpp_forbidden_header(self):
        for line in ('#include <vector>', '# include "span"', '#include /*gap*/ <memory>',
                     '#include <unordered_map>', '#include <bits/stdc++.h>', 'import <algorithm>;',
                     '#include <str\\\ning>'):
            with self.subTest(line=line):
                self.write("tools/generated.cpp.in", line + "\n")
                self.expect_error("tools/generated.cpp.in:1: STL forbidden")

    def test_cpp_namespace_and_modules(self):
        for line in ("using namespace std;", "namespace x = ::std;", "std /*gap*/ ::vector<int> v;",
                     "export import std.compat;", "using T = std::array<int, 1>;"):
            with self.subTest(line=line):
                self.write("tests/adapter.ixx", "// Header\n" + line)
                self.expect_error("tests/adapter.ixx:2: STL forbidden")

    def test_godot_core_language_and_thread_primitives(self):
        self.write("engine/foundation/atomic.h",
                   "#include <atomic>\n#include <type_traits>\n#include <cstdint>\n"
                   "#include <initializer_list>\n#include <utility>\n#include <mutex>\n"
                   "std::atomic<uint32_t> count;\nstatic_assert(std::is_trivially_copyable_v<int>);\n"
                   "using Values = std::initializer_list<int>;\nstd::mutex lock;\n"
                   "void Set(int x) { count.store(std::move(x), std::memory_order_release); }\n")
        self.assertEqual(check(self.root)[0], [])

    def test_transitive_stl_use(self):
        for name in ("string", "u16string_view", "basic_string", "wstring", "vector", "shared_ptr",
                     "unique_ptr", "unordered_map", "function", "sort", "ranges::sort", "span"):
            with self.subTest(name=name):
                self.write("engine/foundation/bad.h", "#include <utility>\nusing std::" + name + ";\n")
                self.expect_error("engine/foundation/bad.h:2: STL forbidden")

    def test_cpp_document_example(self):
        self.write("README.md", "# Test\n~~~c++\n#include <array>\n~~~\n")
        self.expect_error("README.md:3: STL forbidden")

    def test_vendor_headers_and_private_bridge(self):
        self.write("third_party/RmlUi/include/Example.h", "#include <vector>\nusing Items = std::vector<int>;")
        self.write("engine/ui/private/bridge.cpp", "#include <RmlUi/include/Example.h>\n")
        self.assertEqual(check(self.root)[0], [])
        self.write("engine/ui/private/bridge.cpp", "#include <RmlUi/include/Example.h>\nstd::vector<int> local;")
        self.expect_error("engine/ui/private/bridge.cpp:2: STL forbidden by ADR-0012")

    def test_port_and_project_code_are_not_upstream(self):
        for name in ("engine/foundation/godot/vector.h", "engine/third_party/foo/a.cpp",
                     "third_party/adapter.cpp", "third_party_extra/mock.cpp",
                     "tools/generator/binding.cpp.tmpl", "probes/foundation/test.cpp"):
            with self.subTest(name=name):
                self.write(name, "#include <vector>\n")
                self.expect_error(name + ":1: STL forbidden")

    def test_link_case(self):
        self.replace("docs/INDEX.md", "../AGENTS.md", "../Agents.md")
        self.expect_error("invalid local link")

    def test_orphan_document(self):
        self.write("docs/orphan.md", "# Orphan")
        self.expect_error("unreachable")

    def test_missing_part(self):
        self.write(SPEC + "plan.md", "")
        self.expect_error("missing specification part")

    def test_decision_without_basis(self):
        self.replace("docs/adr/0001-fixture.md", "Proposed", "Accepted")
        self.expect_error("missing decision evidence")

    def test_unknown_decision(self):
        self.replace(SCENARIOS, "ADR-0001", "ADR-9999")
        self.expect_error("unknown reference ADR-9999")

    def test_uncovered_goal(self):
        self.replace("docs/product/PRD.md", "PRD-001", "PRD-002")
        self.expect_error("PRD-002: missing scenario coverage")

    def test_duplicate_test(self):
        self.replace(SCENARIOS, "TEST-999-02", "TEST-999-01")
        self.expect_error("duplicate TEST-999-01")

    def test_unassigned(self):
        self.replace(TASKS, "FR-999-01", "FR-999-02")
        self.expect_error("requirement without task")

    def test_unknown_dependency(self):
        self.replace(TASKS, "| - | B", "| TASK-999-03 | B")
        self.expect_error("unknown dependency")

    def test_cycle(self):
        self.replace(TASKS, "| - | A", "| TASK-999-02 | A")
        self.replace(TASKS, "| - | B", "| TASK-999-01 | B")
        self.expect_error("dependency cycle")

    def test_premature_start(self):
        self.replace(TASKS, "| - | B", "| TASK-999-01 | B")
        self.expect_error("unfinished dependency")

    def test_claim_without_owner(self):
        self.replace(TASKS, "Alice", "-")
        self.expect_error("missing owner")

    def test_overlapping_paths(self):
        self.replace(TASKS, "engine/ui2/", "other/,Engine/UI/widget.cpp")
        self.expect_error("overlapping scopes")

    def test_escape(self):
        self.replace(TASKS, "engine/ui2/", "../sibling/")
        self.expect_error("invalid scope")

    def test_invalid_scope_components(self):
        original = (self.root / TASKS).read_text(encoding="utf-8")
        for path in ("Engine/UI.", "engine/UI./widget.cpp", "engine/.Git/config",
                     "engine/\x01ui", "engine/./ui", "engine//ui", "engine/../ui"):
            with self.subTest(path=path):
                self.write(TASKS, original.replace("engine/ui2/", path))
                self.expect_error("invalid scope")

    def test_review_requires_evidence(self):
        self.replace(TASKS, "Active", "Review")
        self.expect_error("missing evidence link")

    def test_handoff_releases_scope(self):
        self.replace(TASKS, "Active | Alice | -", "Done | Alice | " + EVIDENCE)
        self.replace(TASKS, "| - | B", "| TASK-999-01 | B")
        self.replace(TASKS, "engine/ui2/", "engine/ui/")
        self.assertEqual(check(self.root)[0], [])

    def test_unclosed_fenced_code_block_fails_closed(self):
        self.write("README.md", "# Bad\n```cpp\n#include <vector>\n")
        errors, _ = check(self.root)
        joined = "\n".join(errors)
        self.assertIn("README.md:2: unclosed fenced code block", joined)
        self.assertIn("README.md:3: STL forbidden by ADR-0012", joined)

    def test_four_backtick_fence_and_cpp_info_attributes(self):
        self.write("README.md", "````text\n```\n[not-a-link](absent.md)\n```\n````\n")
        self.assertEqual(check(self.root)[0], [])
        self.write("README.md", '# Leak\n```cpp title="bypass"\n#include <vector>\n```\n')
        self.expect_error("README.md:3: STL forbidden by ADR-0012")

    def test_malformed_and_corrupt_local_links_fail_closed(self):
        self.write("engine/CaseCheck.txt", "ok\n")
        for bad_link in ("[empty]()", "[space](docs/HANDOFF.md extra)", r"[win](docs\HANDOFF.md)",
                         "[nul](AGENTS.md%00)", "[dir](docs)", "[case](engine/casecheck.txt)"):
            with self.subTest(bad_link=bad_link):
                self.write("README.md", f"# Fixture\n{bad_link}\n")
                self.expect_error("README.md:2: invalid local link")

    def test_malformed_markdown_tables_fail_closed(self):
        self.write("docs/product/PRD.md", "| 需求 | user | goal | evidence |\n| PRD-001 | u | g | e")
        self.expect_error("docs/product/PRD.md:2: malformed table row")

        self.write("docs/product/PRD.md",
                   "| 需求 | user | goal |\n| --- | --- | --- |\n| PRD-001 | u | g | e |")
        self.expect_error("docs/product/PRD.md:1: expected 4 nonempty cells")

        self.write("docs/product/PRD.md",
                   "| 需求 | user | goal | evidence |\n| --- | corrupt | --- | --- |\n| PRD-001 | u | g | e |")
        self.expect_error("docs/product/PRD.md:2: malformed table separator")

    def test_duplicate_requirement_malformed_deps_and_del_scope(self):
        self.replace(SCENARIOS, "FR-999-02", "FR-999-01")
        self.expect_error("duplicate FR-999-01")

        self.setUp()
        self.replace(TASKS, "Active | Alice | -", "Done | Alice | " + EVIDENCE)
        self.replace(TASKS, "| - | B", "| TASK-999-01,TASK-999-01 | B")
        self.expect_error("duplicate dependency TASK-999-01")

        self.setUp()
        self.replace(TASKS, "| - | B", "| TASK-999-01, TASK-999-02 | B")
        self.expect_error("malformed dependency list")

        self.setUp()
        self.replace(TASKS, "engine/ui2/", "engine/\x7fui/")
        self.expect_error("invalid scope")

    def test_corrupt_utf8_and_non_file_markdown_and_cpp_fail_closed(self):
        (self.root / "docs" / "corrupt.md").write_bytes(b"\xff\xfe\x00bad")
        self.expect_error("docs/corrupt.md: registry check failed: unreadable UTF-8")
        (self.root / "docs" / "corrupt.md").unlink()

        (self.root / "docs" / "dir.md").mkdir()
        self.expect_error("docs/dir.md: registry check failed: markdown path is not a regular file")
        (self.root / "docs" / "dir.md").rmdir()

        bad_cpp = self.root / "engine" / "corrupt.cpp"
        bad_cpp.parent.mkdir(parents=True, exist_ok=True)
        bad_cpp.write_bytes(b"\x80\x81\x82")
        self.expect_error("engine/corrupt.cpp: registry check failed: unreadable C++ source")
        bad_cpp.unlink()

        escaped_cpp = self.root / "engine" / "escape.cpp"
        escaped_cpp.write_text("int ok = 1;\n", encoding="utf-8")
        real_resolve = Path.resolve
        outside = self.root.parent / "outside_escape.cpp"

        def fake_resolve(path_obj, *args, **kwargs):
            if path_obj == escaped_cpp:
                return outside
            return real_resolve(path_obj, *args, **kwargs)

        with patch.object(Path, "resolve", fake_resolve):
            self.expect_error("engine/escape.cpp: registry check failed: C++ path escapes repository root")

    def test_cpp_adr0012_hardening_edge_cases(self):
        crlf_hits = list(cpp_violations("engine/crlf.hpp", "#include <str\\\r\ning>\r\n"))
        self.assertEqual(len(crlf_hits), 1)
        self.assertIn("engine/crlf.hpp:1: STL forbidden by ADR-0012", crlf_hits[0])

        for snippet in ("# /*bypass*/ include <vector>\n",
                        "#include <bits/basic_string.h>\n",
                        "#include <ext/hash_map>\n",
                        "using namespace std::string_literals;\n",
                        "auto x = std::valarray<int>{};\n",
                        "auto s = std::stacktrace::current();\n",
                        "auto m = std::regex_match;\n",
                        "auto n = std::stoi;\n",
                        "auto r = std::mt19937_64{};\n",
                        "auto e = std::endl;\n"):
            with self.subTest(snippet=snippet.strip()):
                self.write("tools/edge.HPP.IN", snippet)
                self.expect_error("tools/edge.HPP.IN:1: STL forbidden by ADR-0012")

    def test_deterministic_sorted_errors_and_zero_pycache(self):
        self.write("docs/z_orphan.md", "# Z\n")
        self.write("docs/a_orphan.md", "# A\n")
        self.write("engine/z.cpp", "#include <vector>\n")
        self.write("engine/a.cpp", "#include <string>\n")
        errors_first, _ = check(self.root)
        errors_second, _ = check(self.root)
        self.assertEqual(errors_first, errors_second)
        self.assertEqual(errors_first, sorted(errors_first))
        self.assertTrue(check_docs.sys.dont_write_bytecode)
        pycache = Path(check_docs.__file__).resolve().parent / "__pycache__"
        self.assertFalse(pycache.exists())
        proc = subprocess.run([sys.executable, str(Path(check_docs.__file__).resolve())],
                              capture_output=True, text=True, check=False)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertFalse(pycache.exists())


if __name__ == "__main__":
    unittest.main()
