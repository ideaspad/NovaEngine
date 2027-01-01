"""Check the source map and the dependency direction of the game entry points."""

import ast
import os
from pathlib import Path
import re
import shutil
import subprocess
import unittest

import check_docs


ROOT = Path(__file__).resolve().parents[1]
MAP = ROOT / "docs/architecture/repository.md"


def mapped_roots():
    # Target directories in diagrams are intentionally excluded until they ship.
    _, _, text = MAP.read_text("utf-8").partition('<a id="current"></a>')
    current, _, _ = text.partition('<a id="target"></a>')
    prose, _, _ = check_docs._scan_markdown(current)
    return re.findall(r"^\| `([\w.-]+)/` \| (.+?) \| (.+?) \|$", "\n".join(s for _, s in prose), re.M)


def tracked_roots():
    """Read the index when available. A source archive needs no Git installation."""
    if not shutil.which("git") or not any((p / ".git").exists() for p in (ROOT, ROOT.parent)):
        return set()
    # After patch.dict restores os.environ on Windows, the native environment
    # may omit empty Git config values. Pass Python's complete copy explicitly.
    result = subprocess.run(["git", "ls-files", "-z", "--cached", "--", "."],
                            cwd=ROOT, env=os.environ.copy(), check=True, stdout=subprocess.PIPE)
    return {name.split("/", 1)[0] for name in result.stdout.decode("utf-8").split("\0")
            if "/" in name and not name.startswith(".")}


def consumer_references(source):
    """Detect direct imports and path literals. Runtime isolation is tested separately."""
    for node in ast.walk(ast.parse(source)):
        if isinstance(node, ast.Import):
            yield from (name.name.split(".")[0] for name in node.names)
        elif isinstance(node, ast.ImportFrom) and node.module:
            yield node.module.split(".")[0]
        elif isinstance(node, ast.Constant) and isinstance(node.value, str):
            yield from node.value.replace("\\", "/").split("/")


def guide_links(path):
    prose, _, _ = check_docs._scan_markdown(path.read_text("utf-8"))
    return re.findall(r"\[([^\]]+)\]\(([^)\s]+)\)", "\n".join(s for _, s in prose))


class RepositoryLayoutTests(unittest.TestCase):
    def test_current_map_tracks_source_roots_and_entry_points(self):
        rows = mapped_roots()
        names = {name for name, _, _ in rows}
        self.assertEqual(len(rows), len(names), "duplicate directory in current map")
        # Check docs without requiring Git. Include new roots in an uncommitted migration.
        roots = {name for name in check_docs.GUIDE_ROOTS if (ROOT / name).is_dir()}
        roots.update(p.parent.name for p in ROOT.glob("*/README.md") if not p.parent.name.startswith("."))
        roots.update(("docs", "specs", "reports"))
        self.assertEqual(names, roots | tracked_roots())
        for name, entry, target in rows:
            with self.subTest(name):
                self.assertTrue((ROOT / name).is_dir())
                self.assertTrue(check_docs.LINK.search(entry), "missing source navigation")
                self.assertTrue(target.strip())

    def test_game_and_tool_links_point_to_their_own_sources(self):
        # A valid link can still target the wrong game.
        entries = {name: check_docs.LINK.findall(entry) for name, entry, _ in mapped_roots()}
        for name in ("games", "tools", "engine", "sdk", "tests", "samples"):
            self.assertIn(f"../../{name}/README.md", entries.get(name, ()))
        home = guide_links(ROOT / "README.md")
        listing = (ROOT / "games/README.md").read_text("utf-8").splitlines()
        for game, title in (("Starfall", "星潮"), ("Starport", "星港")):
            with self.subTest(game):
                self.assertIn(f"games/{game}/README.md", [url for label, url in home if title in label])
                rows = [line for line in listing if line.startswith("|") and title in line.split("|")[1]]
                self.assertEqual(len(rows), 1)
                links = check_docs.LINK.findall(rows[0])
                for entry in ("README.md", "nova.project.json", f"{game}.csproj", "Scripts/Game.cs"):
                    self.assertIn(f"{game}/{entry}", links)

    def test_game_tools_do_not_locate_test_or_sample_implementations(self):
        for path in ("nova_game.py", "build_desktop_sdk.py", "nova_builder/managed_game.py",
                     "nova_builder/game_content.py"):
            with self.subTest(path):
                source = (ROOT / "tools/project_builder" / path).read_text("utf-8")
                parts = {part.casefold() for part in consumer_references(source)}
                self.assertFalse(parts & {"tests", "samples", "games"})
        hook = (ROOT / "tools/project_builder/windows_sdk.cmake").read_text("utf-8")
        code = "\n".join(line.partition("#")[0] for line in hook.splitlines())
        self.assertNotRegex(code.replace("\\", "/").casefold(), r"(?<![\w.-])(tests|samples|games)/")

    def test_detect_direct_import_and_path_regressions(self):
        sample = 'from tests.helpers import make\nimport samples.cook\npath = root / "games/foo"'
        self.assertEqual(set(consumer_references(sample)), {"tests", "samples", "games", "foo"})


if __name__ == "__main__":
    unittest.main()
