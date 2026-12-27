"""Real V05 authoring operations and multi-parent history checks."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from test_source_index import (BLADE, HISTORY, KEY, MAIN, META, OTHER, PNG, PREVIEW,
                               CookError, create_sample, scan_project, snapshot, write)
from nova_baker.source_edits import commit_copy, plan_copy, read_history, referrers, validate_merge

MAIN_ID = "c300000000000021"
PREVIEW_ID = "c300000000000022"
CLONE = "c300000000000034"
UNIT = {"guid": CLONE, "path": "prefabs/copies/unit.json", "key": "clone/main"}
SWORD = {"guid": OTHER, "path": "art/copies/sword.png", "key": "clone/sword"}
PAIR = {MAIN_ID: UNIT, BLADE: SWORD}


class Authoring(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.files = create_sample(self.root)

    def test_group_copy_rewrites_by_identity(self):
        before = snapshot(self.root)
        plan = plan_copy(self.root, PAIR)
        self.assertEqual(set(plan.writes), {UNIT["path"], SWORD["path"], SWORD["path"] + ".meta", HISTORY})
        self.assertEqual(before, snapshot(self.root))
        index = commit_copy(self.root, plan)
        self.assertEqual(index.inputs, snapshot(self.root))
        self.assertEqual(index.assets[BLADE].data, index.assets[OTHER].data)
        self.assertEqual(index.keys["game:clone/sword"], OTHER)
        self.assertEqual({r.source for r in referrers(index, BLADE, "7")}, {MAIN_ID, PREVIEW_ID})
        self.assertEqual([(r.source, r.field) for r in referrers(index, OTHER)],
                         [(CLONE, "nodes[0].image")])
        self.assertFalse(referrers(index, OTHER, "77"))
        for path, sha in before.items():
            if path != HISTORY:
                self.assertEqual(index.inputs[path], sha)
        self.assertEqual(scan_project(self.root).references, index.references)
        with self.assertRaises(CookError):
            commit_copy(self.root, plan)

    def test_single_copy_preserves_external_reference_across_namespaces(self):
        plan = plan_copy(self.root, {MAIN_ID: dict(UNIT, key="other:clone/main")})
        index = commit_copy(self.root, plan)
        self.assertEqual({r.source for r in referrers(index, BLADE)}, {MAIN_ID, PREVIEW_ID, CLONE})

    def test_private_guid_reference_and_history_shard(self):
        del self.files[META]["key"]
        del self.files[HISTORY]["events"][0]["key"]
        self.files[MAIN]["nodes"][0]["image"] = {"guid": BLADE, "localId": "7"}
        for path in (META, HISTORY, MAIN):
            write(self.root, path, self.files[path])
        with self.assertRaises(CookError):
            plan_copy(self.root, PAIR)
        copies = {PREVIEW_ID: UNIT, BLADE: {"guid": OTHER, "path": SWORD["path"]}}
        index = commit_copy(self.root, plan_copy(self.root, copies, history_file=HISTORY))
        self.assertIsNone(index.assets[OTHER].key)
        self.assertEqual([r.source for r in referrers(index, OTHER, "7")], [CLONE])
        self.assertEqual(len(referrers(index, BLADE)), 2)

    def test_explicit_history_shard_preserves_other_file(self):
        cfg = self.files["nova.project.json"]
        cfg["identityFiles"].append("more.ids.json")
        write(self.root, "nova.project.json", cfg)
        write(self.root, "more.ids.json", {"events": []})
        before = snapshot(self.root)
        index = commit_copy(self.root, plan_copy(self.root, PAIR, history_file=HISTORY))
        self.assertEqual(index.inputs["more.ids.json"], before["more.ids.json"])
        self.assertNotEqual(index.inputs[HISTORY], before[HISTORY])

    def test_early_copy_in_nonempty_shards_preserves_history(self):
        cfg = self.files["nova.project.json"]
        cfg["identityFiles"].append("renames.ids.json")
        write(self.root, "nova.project.json", cfg)
        write(self.root, "renames.ids.json", {"events": [
            {"rename": BLADE, "old": KEY, "new": "game:gear/dual", "redirect": True}]})
        write(self.root, META, dict(self.files[META], key="gear/dual"))
        base = read_history(self.root)
        before = snapshot(self.root)
        commit_copy(self.root, plan_copy(self.root, PAIR, history_file=HISTORY))
        left = read_history(self.root)
        self.assertEqual(before["renames.ids.json"], snapshot(self.root)["renames.ids.json"])
        validate_merge(base, left, base, left)
        validate_merge(base, base, left, left)

        def flatten(obj):
            return {"events": [e for name in obj["identityFiles"]
                               for e in obj["documents"][name]["events"]]}

        # A single document cannot prove this was an append in a prior shard.
        with self.assertRaisesRegex(CookError, "history_rewritten"):
            validate_merge(flatten(base), flatten(left), flatten(base), flatten(left))
        with self.assertRaises(CookError):
            validate_merge(base, left, flatten(base), left)

    def test_stale_inputs_and_conflicts_do_not_publish(self):
        plan = plan_copy(self.root, PAIR)
        self.files[META]["import"]["slices"][0]["name"] = "changed"
        write(self.root, META, self.files[META])
        (self.root / HISTORY).write_bytes((self.root / HISTORY).read_bytes() + b"\n")
        before = snapshot(self.root)
        with self.assertRaises(CookError) as stale:
            commit_copy(self.root, plan)
        self.assertEqual(stale.exception.diagnostic["changed_paths"], [META, HISTORY])
        for bad in (dict(SWORD, guid=CLONE), dict(SWORD, path=PNG), dict(SWORD, key="unit/main"),
                    dict(SWORD, key="clone/main"), dict(SWORD, path="../out.png"),
                    dict(SWORD, path="other.png"), dict(SWORD, path="art/alias.json")):
            with self.assertRaises(CookError):
                plan_copy(self.root, {MAIN_ID: UNIT, BLADE: bad})
        self.assertEqual(before, snapshot(self.root))
        self.assertIn(CLONE, commit_copy(self.root, plan_copy(self.root, PAIR)).assets)

    def test_error_before_history_commit_rolls_back_only_own_changes(self):
        before = snapshot(self.root)
        plan = plan_copy(self.root, PAIR)
        replace = os.replace
        attempted = []

        def disk_error(src, dst):
            if Path(dst) == self.root / HISTORY:
                attempted.append((self.root / UNIT["path"]).exists())
                raise OSError("simulated disk failure before committing updated history")
            return replace(src, dst)

        with patch("os.replace", side_effect=disk_error), self.assertRaises(CookError):
            commit_copy(self.root, plan)
        self.assertEqual(attempted, [True])
        self.assertEqual(before, snapshot(self.root))
        self.assertFalse((self.root / "prefabs/copies").exists())
        self.assertEqual(5, len(commit_copy(self.root, plan).assets))

    def test_edit_during_commit_survives_rollback(self):
        plan = plan_copy(self.root, PAIR)
        before = snapshot(self.root)
        replace = os.replace

        def edit_after_replace(src, dst):
            replace(src, dst)
            if Path(dst) == self.root / HISTORY and Path(src).name != "history.before":
                self.files[MAIN]["label"] = "concurrent edit"
                write(self.root, MAIN, self.files[MAIN])

        with patch("os.replace", side_effect=edit_after_replace), self.assertRaisesRegex(CookError, "source_changed"):
            commit_copy(self.root, plan)
        after = snapshot(self.root)
        self.assertNotEqual(before[MAIN], after[MAIN])
        before[MAIN] = after[MAIN]
        self.assertEqual(after, before)
        result = commit_copy(self.root, plan_copy(self.root, PAIR))
        self.assertEqual(result.assets[CLONE].metadata["label"], "concurrent edit")

    def test_retire_slice_blocks_all_users_and_cannot_be_undone_by_reuse(self):
        events = self.files[HISTORY]["events"]
        events.append({"retireLocal": BLADE, "localId": "7"})
        old = self.files[META]["import"]["slices"].pop()
        write(self.root, META, self.files[META])
        write(self.root, HISTORY, self.files[HISTORY])
        with self.assertRaises(CookError) as error:
            scan_project(self.root)
        self.assertEqual({(e["path"], e["field"]) for e in error.exception.diagnostic["errors"]},
                         {(MAIN, "nodes[0].image"), (PREVIEW, "nodes[0].image")})
        events.append({"addLocal": BLADE, "localId": "7"})
        write(self.root, HISTORY, self.files[HISTORY])
        with self.assertRaisesRegex(CookError, "reused_local"):
            scan_project(self.root)
        events[-1]["localId"] = "8"
        self.files[META]["import"]["slices"].append(dict(old, localId="8"))
        for path in (MAIN, PREVIEW):
            self.files[path]["nodes"][0]["image"]["localId"] = "8"
        for path in (META, HISTORY, MAIN, PREVIEW):
            write(self.root, path, self.files[path])
        self.assertEqual(len(referrers(scan_project(self.root), BLADE, "8")), 2)

    def test_whole_asset_retirement_seals_guid_and_key(self):
        events = self.files[HISTORY]["events"]
        (self.root / PREVIEW).unlink()
        with self.assertRaisesRegex(CookError, "missing_asset"):
            scan_project(self.root)
        events.append({"retire": PREVIEW_ID})
        write(self.root, HISTORY, self.files[HISTORY])
        self.assertNotIn(PREVIEW_ID, scan_project(self.root).assets)
        for bad in (dict(UNIT, guid=PREVIEW_ID), dict(UNIT, key="unit/preview")):
            with self.assertRaises(CookError):
                plan_copy(self.root, {MAIN_ID: bad})
        self.assertIn(CLONE, commit_copy(self.root, plan_copy(self.root, {MAIN_ID: UNIT})).assets)


def history(*events):
    return {"events": [{"allocate": BLADE, "key": KEY, "locals": ["7"]}, *events]}


class Merge(unittest.TestCase):
    def test_shard_order_and_parent_events(self):
        def shards(**events):
            return {"identityFiles": list(events),
                    "documents": {k: {"events": v} for k, v in events.items()}}

        old = history()["events"]
        other = [{"allocate": OTHER}]
        a = {"addLocal": BLADE, "localId": "8"}
        b = {"addLocal": BLADE, "localId": "9"}
        c = {"addLocal": OTHER, "localId": "8"}
        base = shards(one=old, two=other)
        left = shards(one=old + [a], two=other)
        right = shards(one=old, more=[b], two=other)
        third = shards(one=old, two=other + [c])
        merged = shards(one=old + [a], more=[b], two=other + [c])
        validate_merge(base, left, right, merged, third=third)
        for bad in (shards(one=old), shards(two=other, one=old),
                    shards(one=old, more=[a, b], two=other),
                    shards(one=old + [a], two=other, more=[b]),
                    shards(one=old + [a], more=[b], two=other),
                    shards(one=old, ONE=[], two=other)):
            with self.assertRaises(CookError):
                validate_merge(base, left, right, bad, third=third)
        with self.assertRaisesRegex(CookError, "independent_allocation"):
            validate_merge(base, left, shards(one=old, two=other + [a]), left)
        with self.assertRaisesRegex(CookError, "history_rewritten"):
            validate_merge(base, shards(one=old + other, two=[]), base, base)

    def test_early_shard_lifetime_cannot_disappear(self):
        def shards(extra):
            return {"identityFiles": ["one", "two"], "documents": {
                "one": history(*extra), "two": {"events": [{"allocate": OTHER}]}}}

        base = shards([])
        edited = shards([{"addLocal": BLADE, "localId": "8"}, {"retireLocal": BLADE, "localId": "8"}])
        with self.assertRaisesRegex(CookError, "history_lost_or_reordered"):
            validate_merge(base, edited, base, base)
        with self.assertRaisesRegex(CookError, "history_rewritten"):
            validate_merge(edited, edited, edited, base)
        validate_merge(base, edited, base, edited)

    def test_independent_allocation_conflicts_even_if_byte_identical(self):
        for event in ({"addLocal": BLADE, "localId": "8"}, {"allocate": OTHER}):
            with self.assertRaises(CookError) as error:
                validate_merge(history(), history(event), history(event), history(event))
            self.assertIn("left", str(error.exception))
            self.assertIn("right", str(error.exception))
        a = {"addLocal": BLADE, "localId": "8"}
        b = {"addLocal": BLADE, "localId": "9"}
        c = {"allocate": OTHER, "locals": ["8"]}
        validate_merge(history(), history(a), history(b), history(a, c, b), third=history(c))

    def test_replay_cannot_drop_lifetimes_or_rewrite_ancestor(self):
        a = {"addLocal": BLADE, "localId": "8"}
        b = {"retireLocal": BLADE, "localId": "8"}
        changed = {"rename": BLADE, "old": KEY, "new": "game:gear/sword", "redirect": True}
        with self.assertRaises(CookError):
            validate_merge(history(), history(a, b), history(changed), history(changed))
        with self.assertRaises(CookError):
            validate_merge(history(a, b), history(a, b), history(a, b), history())
        with self.assertRaises(CookError):
            validate_merge(history(), history(changed), history(), history(dict(changed, redirect=False)))
        validate_merge(history(), history(a, b), history(changed), history(a, changed, b))

    def test_retired_key_cannot_be_rebound_on_another_branch(self):
        retired = {"allocate": OTHER, "key": "game:temp"}
        left = history(retired, {"retire": OTHER})
        right = history(dict(retired, allocate=CLONE))
        with self.assertRaises(CookError):
            validate_merge(history(), left, right, right)
        right = history({"allocate": CLONE, "key": "game:temp2"})
        candidate = {"events": left["events"] + right["events"][1:]}
        validate_merge(history(), left, right, candidate)

    def test_retire_vs_edit_requires_explicit_decision_even_when_candidate_replays(self):
        edit = {"addLocal": BLADE, "localId": "8"}
        retire = {"retire": BLADE}
        args = (history(), history(retire), history(edit), history(edit, retire))
        with self.assertRaisesRegex(CookError, "retirement_conflict"):
            validate_merge(*args)
        validate_merge(*args, retire_after_edits=(BLADE,))
        with self.assertRaises(CookError):
            validate_merge(*args[:3], history(retire), retire_after_edits=(BLADE,))
