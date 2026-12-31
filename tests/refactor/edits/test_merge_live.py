"""RFEDIT-03. Check disposable-project boundaries without running a game."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import merge_live as live


class MergeLiveTests(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.project = self.root / "p/work"
        path = self.project / live.SCENE
        path.parent.mkdir(parents=True)
        scene = dict(children=[dict(localId=key, name="卡" + key) for key in ("16", "17")])
        path.write_bytes((json.dumps(scene, ensure_ascii=False, indent=2) + "\n").encode())
        (self.project / "types.json").write_bytes(b"untouched")
        self.before = live.frame.snapshot(self.project)

    def test_existing_directory_never_reinitialized(self):
        with self.assertRaisesRegex(ValueError, "new disposable copy"):
            live._run_case(None, None, None, self.root, False)
        self.assertEqual(self.before, live.frame.snapshot(self.project))

    def test_other_project_rejected_before_registration(self):
        for conflict in (True, False):
            with self.subTest(conflict=conflict), self.assertRaisesRegex(ValueError, "wrong test copy"):
                live._trial(None, None, self.root / "another", self.project, conflict=conflict)
        self.assertFalse((self.root / "another").exists())

    def test_concurrent_reorder_changes_only_scene_order(self):
        def read(project):
            return live.frame.snapshot(project), {"version": 2}

        with patch.object(live.merge, "capture", read):
            self.assertEqual(live._reorder(self.project, self.before), {"version": 2})
            after = live.frame.snapshot(self.project)
            scene = live.frame.decode(after.pop(live.SCENE))
            original = live.frame.decode(self.before[live.SCENE])
            self.assertEqual(scene["children"], list(reversed(original["children"])))
            self.assertEqual(after, {"types.json": b"untouched"})
            with self.assertRaisesRegex(ValueError, "unexpected edit"):
                live._reorder(self.project, self.before)
            self.assertEqual(scene, live.frame.decode((self.project / live.SCENE).read_bytes()))

    def test_conflict_retains_external_edit(self):
        (self.project / "types.json").write_bytes(b"external")
        with self.assertRaisesRegex(ValueError, "unexpected edit"):
            live._reorder(self.project, self.before)
        self.assertEqual(live.frame.snapshot(self.project), {**self.before, "types.json": b"external"})

    def test_hash_covers_types_and_values(self):
        value = {"text": "剑", "value": 1}
        self.assertEqual(live._pin(value), live.frame.sha('{"text":"剑","value":1}'.encode()))
        self.assertEqual(live._pin(dict(reversed(list(value.items())))), live._pin(value))
        for other in (True, "1", 1.0, .5):
            self.assertNotEqual(live._pin({**value, "value": other}), live._pin(value))

    def test_approval_requires_all_eleven_sources(self):
        with self.assertRaisesRegex(ValueError, "stale file inventory"):
            live._authorize({}, {}, {}, self.before, {}, {}, {}, b"", b"", False)

    def test_scope_keeps_session_and_independent_receipt(self):
        row = dict(pid=42, receipt=dict(submission=1), readback="image")
        proof = dict(session="first", sourceDigest="project", frames={1: row})
        scope = live._scope(proof)
        self.assertEqual(scope["pid"], 42)
        self.assertEqual(scope["receipt"]["submission"], 1)
        self.assertEqual(scope["source"], "project")
        proof["session"] = "other"
        self.assertNotEqual(live._scope(proof)["livePin"], scope["livePin"])
        row["receipt"]["submission"] = 2
        self.assertEqual(scope["receipt"]["submission"], 1)
        self.assertEqual(live._scope(proof)["receipt"]["submission"], 2)

    def test_reload_requires_actual_commit_and_same_version(self):
        versions = {"revision": 1}
        live.pair._write(self.root / "result.json", {"after": versions})
        preview = self.root / "b/work"
        preview.mkdir(parents=True)
        for actual in ({"revision": 2}, versions):
            with patch.object(live.merge, "capture", return_value=(self.before, actual)):
                with self.assertRaisesRegex(ValueError, "changed before reload"):
                    live._reload(None, None, self.root, {}, False)
        self.assertFalse((self.root / "p/app").exists())
        self.assertEqual(live.frame.snapshot(self.project), self.before)


if __name__ == "__main__":
    unittest.main()
