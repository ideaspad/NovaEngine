"""Regression checks for source-tree navigation outside the document registry."""

from pathlib import Path
import tempfile
import unittest

import check_docs


class RepositoryLinksTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve() / "仓外 checkout"
        self.root.mkdir()

    def write(self, name, body=""):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(body, encoding="utf-8")

    def issues(self, index="", **extra):
        errors = []
        check_docs.check_links(self.root, {"docs/INDEX.md": index, **extra}, errors)
        return errors

    def test_navigation_is_checked_without_registering_new_documents(self):
        # Compare with the same minimal tree, independent of the live specs and task counts.
        baseline, summary = check_docs.check(self.root)
        self.write("games/README.md", "[星潮](Starfall/README.md)")
        self.write("games/Starfall/README.md", "[代码](Game.cs)")
        self.write("games/Starport/README.md", "[代码](Scripts/Game.cs)")
        self.write("games/Starport/Scripts/Game.cs")
        errors, result = check_docs.check(self.root)
        self.assertEqual(result, summary)
        self.assertEqual(errors, sorted([*baseline, "games/Starfall/README.md:1: invalid local link Game.cs"]))
        self.write("games/Starfall/Game.cs")
        self.assertEqual(check_docs.check(self.root), (baseline, summary))

    def test_developer_guides_use_the_same_link_and_fence_rules(self):
        guides = ["tests/README.md", "sdk/README.md", "tools/builder/README.md",
                  "samples/library/Puzzle/README.md", "ci/library/README.md"]
        for name in guides:
            self.write(name, "~~~text\n[skip](skip.md)\n~~~\n[Test](missing.md#section)")
        self.assertEqual(self.issues(), [f"{name}:4: invalid local link missing.md#section"
                                         for name in sorted(guides)])
        self.write("tools/builder/README.md", "~~~text")
        self.assertIn("tools/builder/README.md:1: unclosed fenced code block", self.issues())

    def test_directory_requires_trailing_slash_in_guides_only(self):
        self.write("games/Port/Assets/图片 1.png")
        guide = "games/Port/README.md"
        self.write(guide, "[素材](Assets/) [图](Assets/图片%201.png) [site](https://example.com/)")
        self.assertEqual(self.issues(), [])
        for name in ("Assets", "Absent/", "Assets/图片%201.png/", "assets/", "Assets/%00"):
            with self.subTest(name=name):
                self.write(guide, f"[bad]({name})")
                self.assertEqual(self.issues(), [f"{guide}:1: invalid local link {name}"])
        self.write(guide)
        self.assertEqual(self.issues("[folder](../games/Port/Assets/)"),
                         ["docs/INDEX.md:1: invalid local link ../games/Port/Assets/"])

    def test_guide_cannot_escape_checkout_or_reach_orphan_for_index(self):
        self.write("../outside.md")
        self.write("docs/orphan.md")
        self.write("tools/README.md", "[bad](../../outside.md) [ref](../docs/orphan.md)")
        errors = self.issues("[tools](../tools/README.md)", **{"docs/orphan.md": "# Orphan"})
        self.assertEqual(errors, ["tools/README.md:1: invalid local link ../../outside.md",
                                  "docs/orphan.md: unreachable from docs/INDEX.md"])

    def test_non_navigation_material_and_archives_are_out_of_scope(self):
        for name in ("games/Port/notes.md", "tests/legacy/report.md", "reports/archive/README.md",
                     "third_party/import/README.md"):
            self.write(name, "[old](archived.txt)")
        self.assertEqual(self.issues(), [])


if __name__ == "__main__":
    unittest.main()
