"""RFEDIT-02. Test the live driver boundaries without allocating a graphics device."""
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import preview_pair as pair


class PairTests(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()

    def test_project_policy_is_not_mutable_by_the_caller(self):
        source = object.__new__(pair._Source)
        policy = source.policy
        policy["target"]["placements"].reverse()
        policy["expected"]["overrideExists"] = True
        policy["region"][2] += 1
        self.assertEqual(source.policy["target"]["placements"], ["17", "4"])
        self.assertEqual(source.policy["expected"], {"effective": 1, "overrideExists": False})
        self.assertEqual(source.policy["region"], [668, 246, 692, 270])

    def test_only_placement_order_changes_in_second_input(self):
        scene = pair.frame.f.SCENE_PATH

        def create(root, types):
            path = root / scene
            path.parent.mkdir(parents=True)
            data = dict(guid="scene", children=[dict(localId=key, prefab={"key": "ui/card"}) for key in ("16", "17")])
            path.write_text(json.dumps(data), "utf-8")
            (root / "other").write_bytes(b"other")

        with patch.object(pair.drive, "project_a", create):
            pair._source(self.root / "normal", None, False)
            pair._source(self.root / "reverse", None, True)
        before, after = [pair.frame.snapshot(self.root / mode) for mode in ("normal", "reverse")]
        original = pair.frame.decode(before.pop(scene))
        original["children"].reverse()
        self.assertEqual(pair.frame.decode(after.pop(scene)), original)
        self.assertEqual(before, after)

    def test_reject_other_paths_and_mutable_payload_before_staging(self):
        original = {"scene": b"a"}
        destination = self.root / "new"
        for files in ({}, {"other": b"b"}, {"scene": bytearray(b"b")}, {"scene": b"b", "other": b"b"}):
            with self.subTest(files=files), self.assertRaisesRegex(ValueError, "wrong candidate files"):
                pair._stage_candidate(destination, original, files)
            self.assertFalse(destination.exists())

    def test_reject_unverified_patch_before_staging(self):
        destination = self.root / "new"
        with patch.object(pair.placement_patch, "verify_patch", side_effect=ValueError("rejected rewrite")):
            with self.assertRaisesRegex(ValueError, "rejected rewrite"):
                pair._stage_candidate(destination, {"scene": b"a"}, {"scene": b"b"})
        self.assertFalse(destination.exists())

    def test_stage_the_exact_validated_bytes(self):
        before = {"assets/scene.json": b"a", "types.json": b"t"}
        proposal = {"assets/scene.json": b"b", "types.json": b"t"}
        original = proposal.copy()
        destination = self.root / "new"

        def change_external_dict(files, frozen, target, *, expected, raw_value):
            proposal["assets/scene.json"] = b"other"
            self.assertEqual(files, before)
            self.assertEqual(frozen, original)
            self.assertEqual(target, pair.policy()["target"])
            self.assertEqual(expected, pair.policy()["expected"])
            self.assertEqual(raw_value, b"0.5")

        with patch.object(pair.placement_patch, "verify_patch", change_external_dict):
            pair._stage_candidate(destination, before, proposal)
            with self.assertRaises(FileExistsError):
                pair._stage_candidate(destination, before, original)
        self.assertEqual(pair.frame.snapshot(destination), original)
        self.assertEqual(before["assets/scene.json"], b"a")

    def test_byte_identical_rewrite_changes_stamp(self):
        path = self.root / "scene"
        path.write_bytes(b"original")
        files, stamp = pair._stamp(self.root)
        prior = path.stat()
        path.write_bytes(b"original")
        os.utime(path, ns=(prior.st_atime_ns, prior.st_mtime_ns + 2_000_000_000))
        new_files, new_stamp = pair._stamp(self.root)
        self.assertEqual(files, new_files)
        self.assertNotEqual(stamp, new_stamp)

    def candidate(self):
        for folder in ("project", "work", "app", "readbacks"):
            path = self.root / folder
            path.mkdir()
            (path / "input").write_bytes(b"initial")
        for name in pair.current.RECORDS:
            (self.root / name).write_bytes(b"")
        s = SimpleNamespace(
            out=self.root, work=self.root / "work", files=pair.inventory(self.root / "work"),
            report={"files": pair.inventory(self.root / "app")}, images=pair.inventory(self.root / "readbacks"),
            saved=0, layout=1, seq=1, frame=1, shown=1,
            proc=SimpleNamespace(poll=lambda: None, stdin=SimpleNamespace(closed=False)), processes=lambda: 1)
        with patch.object(pair, "_first_b", return_value={"frames": {1: {"session": "b"}}, "session": "b"}):
            return pair._Candidate(s)

    def test_candidate_rechecks_held_records_and_projection(self):
        candidate = self.candidate()
        proof = candidate.observe()
        for name in ("work/input", "project/input", "app/input", "readbacks/input", "events.jsonl", "saves.jsonl"):
            path = self.root / name
            original = path.read_bytes()
            path.write_bytes(b"concurrent edit")
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "changed"):
                candidate.recheck(proof)
            self.assertEqual(path.read_bytes(), b"concurrent edit")
            path.write_bytes(original)
        self.assertEqual(candidate.recheck(proof), proof)

    def test_stale_candidate_and_clean_exit(self):
        candidate = self.candidate()
        original = candidate.observe()
        stale = candidate.observe()
        stale["frames"][1]["session"] = "different"
        with self.assertRaisesRegex(ValueError, "stale proof"):
            candidate.recheck(stale)
        self.assertEqual(candidate.recheck(original), original)
        with self.assertRaisesRegex(ValueError, "still usable"):
            pair._closed(candidate, original)
        candidate._session = None
        pair._closed(candidate, original)

    def test_duplicate_candidate_does_not_overwrite_existing_files(self):
        live = object.__new__(pair._Source)
        live.root = self.root / "a"
        live.observe = lambda: {}
        marker = self.root / "b/marker"
        marker.parent.mkdir()
        marker.write_bytes(b"preserve")
        with self.assertRaisesRegex(ValueError, "duplicate candidate"):
            with live.preview({}):
                self.fail("unexpected preview")
        self.assertEqual(marker.read_bytes(), b"preserve")


if __name__ == "__main__":
    unittest.main()
