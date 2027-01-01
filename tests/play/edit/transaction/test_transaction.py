"""PLEDIT-01/02. Exercise real NTFS transactions in disposable project copies."""
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator")]
try:
    from nova_baker import edit_transaction as tx
finally:
    del sys.path[:2]

SCENE, PREFAB, IDS = "assets/hangar.json", "assets/ship.json", "assets.ids.json"
HANGAR, SHIP = "c000000000000001", "c000000000000002"


def encode(value):
    return json.dumps(value, ensure_ascii=False, indent=2).encode() + b"\n"


def fixture(root):
    speed = dict(name="speed", member="Speed", stableId="1", type="int32", unit="px/s",
                 finite=False, referenceType=None, development=False, required=False,
                 aliases=[], permissions=["create", "read", "update", "prefab"],
                 minimumText="0", maximumText=None, defaultText="15")
    thruster = dict(name="Thruster", guid="e000000000000001", origin="native",
                    provider="Project", retiredIds=[], fields=[speed])
    types = encode(dict(schemaVersion=1, version=1, development=False, types=[thruster]))
    project = dict(namespace="game", assetRoots=["assets"], identityFiles=[IDS],
                   declarations=dict(path="types.json", version=1, sha256=sha256(types).hexdigest()),
                   groups=dict(startup=["game:hangar"]))
    scene = dict(schemaVersion=1, guid=HANGAR, key="hangar", type="Scene",
                 children=[dict(localId=i, prefab=dict(key="ship")) for i in ("16", "17")])
    engine = dict(localId="11", type="Thruster", fields=dict(speed=40))
    ship = dict(schemaVersion=1, guid=SHIP, key="ship", type="Prefab",
                children=[dict(localId="9", components=[engine])])
    events = [dict(allocate=HANGAR, key="game:hangar", locals=["16", "17"]),
              dict(allocate=SHIP, key="game:ship", locals=["9", "11"])]
    files = {"nova.project.json": encode(project), IDS: encode(dict(events=events)),
             "types.json": types, SCENE: encode(scene), PREFAB: encode(ship)}
    (root / "assets").mkdir(parents=True)
    for name, raw in files.items():
        (root / name).write_bytes(raw)
    return files


def add(source, local="18"):
    scene, history = (json.loads(source.files[k]) for k in (SCENE, IDS))
    scene["children"].append(dict(localId=local, prefab=dict(key="ship")))
    history["events"].append(dict(addLocal=HANGAR, localId=local))
    return {SCENE: encode(scene), IDS: encode(history)}


def retire(source):
    history = json.loads(source.files[IDS])
    history["events"].append(dict(retireLocal=HANGAR, localId="18"))
    return {IDS: encode(history)}


def bind(root):
    """Mirror the authoring session's code inventory, including a nested source."""
    (root.parent / "client").mkdir()
    (root / "Types/Motion").mkdir(parents=True)
    code = {"Motion/Thruster.cs": b'[DeclaredField(1, "speed", "px/s", "read", "update")]',
            "Ship.cs": b"class Ship {}"}
    for name, raw in code.items():
        (root / "Types" / name).write_bytes(raw)
    session = dict(schema="nova.scene.client.v1", profile="preview", namespace="game",
                   digest=sha256((root / "types.json").read_bytes()).hexdigest(),
                   files=dict(client={}, code={k: sha256(v).hexdigest() for k, v in code.items()}))
    (root.parent / "session.json").write_bytes(encode(session))
    return root / "Types/Motion/Thruster.cs"


def child(root, operation, stage):
    before = tx.snapshot(root)
    proposal = tx.plan(before, add(before), action="add")

    def stop_at_checkpoint(current):
        if current == stage:
            # No Python stack unwinding. Cleanup belongs to the transaction manager.
            os._exit(73)

    tx._checkpoint = stop_at_checkpoint
    tx.commit(proposal, approved=operation)


@unittest.skipUnless(os.name == "nt", "requires Windows NTFS with per-file USN and TxF")
class TransactionTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.base = Path(temp.name)
        self.root = self.base / "project"
        self.files = fixture(self.root)
        try:
            self.before = tx.snapshot(self.root)
        except tx.TransactionError as exc:
            if exc.code == "usn_unavailable":
                self.skipTest("use a TEMP directory on an NTFS volume with readable USNs")
            raise
        self.updates = add(self.before)
        self.proposal = tx.plan(self.before, self.updates, action="add")

    def reject(self, code, fn, *args, **kwargs):
        with self.assertRaises(tx.TransactionError) as caught:
            fn(*args, **kwargs)
        self.assertEqual(caught.exception.code, code)
        return caught.exception

    def interrupt(self, proposal, stage):
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(Path(__file__).resolve()),
                   "--child", str(proposal.before.root), proposal.digest, stage]
        run = subprocess.run(command, capture_output=True, timeout=30)
        self.assertEqual(run.returncode, 73, run.stderr.decode("utf-8", "replace"))

    def cli(self, command, request, *options, error=None):
        run = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8",
                              ROOT / "tools/asset_baker/nova_edit.py", command,
                              "--project", self.root, "--request", "-", *options],
                             input=encode(request), capture_output=True, timeout=30)
        self.assertEqual(run.returncode, 2 if error else 0, (run.stdout, run.stderr))
        data = json.loads(run.stdout)
        if error:
            self.assertEqual(data["error"]["code"], error, data)
        return data

    def test_bound_cli_revocation_invalidates_approval_but_preserves_receipt(self):
        source = bind(self.root)
        request = dict(op="add", scene=HANGAR, prefab="ship")
        view = self.cli("inspect", dict(op="inspect"))
        self.assertEqual(view["readSet"].keys(), self.files.keys())
        p = self.cli("plan", request)
        applied = self.cli("commit", request, "--approve", p["plan"]["digest"])
        status = dict(op="status", operation=applied["plan"]["digest"])
        receipt = self.cli("inspect", status)["receipt"]
        self.assertEqual((receipt["state"], receipt["after"]), ("committed", applied["snapshot"]))
        pending = self.cli("plan", request)
        options = ("--approve", pending["plan"]["digest"], "--if-snapshot", pending["snapshot"])
        saved = {k: (self.root / k).read_bytes() for k in self.files}
        original = source.read_bytes()
        source.write_bytes(original.replace(b', "update"', b""))
        self.cli("inspect", dict(op="inspect"), error="rebuild_required")
        self.cli("plan", request, error="rebuild_required")
        self.cli("commit", request, *options, error="rebuild_required")
        self.assertEqual(self.cli("inspect", status)["receipt"], receipt)
        self.assertEqual(tx.query(self.root, pending["plan"]["digest"])["state"], "missing")
        source.write_bytes(original)
        self.cli("commit", request, *options, error="stale")
        self.cli("plan", applied["undo"], error="stale")
        self.assertEqual(tx.snapshot(self.root).files, saved)

    def test_bound_catalog_session_and_code_inventory_cannot_drift(self):
        source = bind(self.root)
        before = tx.snapshot(self.root)
        self.assertEqual(before.files, self.files)
        self.assertEqual(set(before.versions["binding"]), {"../session.json", "../client", "Types",
                         "Types/Ship.cs", "Types/Motion", "Types/Motion/Thruster.cs"})
        p = tx.plan(before, self.updates, action="add")
        catalog = self.root / "types.json"
        catalog.write_bytes(self.files["types.json"] + b" ")
        self.reject("catalog_digest_mismatch", tx.snapshot, self.root)
        self.reject("catalog_digest_mismatch", tx.commit, p, approved=p.digest)
        catalog.write_bytes(self.files["types.json"])
        extra = self.root / "Types/Motion/Extra.cs"
        extra.write_bytes(b"class Extra {}")
        self.reject("rebuild_required", tx.snapshot, self.root)
        extra.unlink()
        moved = source.rename(source.with_name("Other.cs"))
        self.reject("rebuild_required", tx.snapshot, self.root)
        moved.rename(source)
        receipt = self.base / "session.json"
        original = receipt.read_bytes()
        for damaged in (b"{}", b"{", original.replace(b'"preview"', b'"pack"')):
            receipt.write_bytes(damaged)
            self.reject("rebuild_required", tx.snapshot, self.root)
        receipt.unlink()
        self.reject("rebuild_required", tx.snapshot, self.root)
        self.reject("rebuild_required", tx.commit, p, approved=p.digest)
        receipt.write_bytes(original)
        (self.base / "client").rmdir()
        self.reject("rebuild_required", tx.snapshot, self.root)
        receipt.unlink()
        # Detached bare projects remain supported, but cannot inherit a grant.
        self.assertNotIn("binding", tx.snapshot(self.root).versions)
        self.reject("stale", tx.commit, p, approved=p.digest)

    def test_same_bytes_new_session_or_code_version_requires_new_review(self):
        source = bind(self.root)
        for path in (source, self.base / "session.json"):
            with self.subTest(path=path.name):
                before = tx.snapshot(self.root)
                p = tx.plan(before, self.updates, action="add")
                stamp = path.stat()
                path.write_bytes(path.read_bytes())
                os.utime(path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
                current = tx.snapshot(self.root)
                self.assertNotEqual(current.digest, before.digest)
                self.reject("stale", tx.commit, p, approved=p.digest)
                self.assertEqual(current.files, self.files)
        reviewed = tx.plan(current, self.updates, action="add")
        self.assertEqual(tx.commit(reviewed, approved=reviewed.digest).files, self.files | self.updates)

    def test_bound_handles_and_final_inventory_are_checked_inside_transaction(self):
        source = bind(self.root)
        p = tx.plan(tx.snapshot(self.root), self.updates, action="add")
        checks = []

        def inject(stage):
            if stage == "intent":
                for path in (source, self.base / "session.json", self.root / "types.json"):
                    with self.assertRaises(OSError):
                        path.write_bytes(b"interference")
                    checks.append(path)
            if stage == "moved:" + SCENE:
                (source.parent / "Late.cs").write_bytes(b"class Late {}")

        with patch.object(tx, "_checkpoint", inject):
            self.reject("rebuild_required", tx.commit, p, approved=p.digest)
        self.assertEqual(len(checks), 3)
        self.assertEqual(tx.query(self.root, p.digest)["state"], "not_committed")
        self.assertEqual({k: (self.root / k).read_bytes() for k in self.files}, self.files)

    def test_interrupted_commit_with_later_code_change_only_supports_status(self):
        source = bind(self.root)
        p = tx.plan(tx.snapshot(self.root), self.updates, action="add")
        self.interrupt(p, "replaced")
        source.write_bytes(b"// changed after the crash")
        self.reject("rebuild_required", tx.snapshot, self.root)
        status = tx.query(self.root, p.digest)
        self.assertEqual((status["state"], status["recovered"], status["after"]), ("committed", True, None))
        self.reject("repair_required", tx.commit, p, approved=p.digest)
        self.reject("retry_denied", tx.retry, p, p.digest)

    def test_review_pins_action_project_dependencies_and_write_bytes(self):
        other = self.base / "other"
        fixture(other)
        proposals = [tx.plan(self.before, self.updates, action="other"),
                     tx.plan(self.before, self.updates, action="add", require_recheck=True),
                     tx.plan(self.before, add(self.before, "19"), action="add"),
                     tx.plan(tx.snapshot(other), self.updates, action="add")]
        for item in proposals:
            self.reject("approval_required", tx.commit, item, approved=self.proposal.digest)
        for invalid in (None, False, "", "approve"):
            self.reject("approval_required", tx.commit, self.proposal, approved=invalid)
        self.assertEqual(tx.query(self.root, self.proposal.digest)["state"], "missing")
        self.assertEqual(tx.snapshot(self.root).files, self.files)
        self.assertEqual(tx.snapshot(other).files, self.files)

    def test_rejects_invalid_paths_missing_history_and_rewritten_events(self):
        for key in ("nova.project.json", "types.json", "foo.json", "../assets/ship.json",
                    "assets/../assets/ship.json", "assets/SHIP.json", str(self.root / PREFAB)):
            self.reject("invalid_target", tx.plan, self.before, {key: b"{}"}, action="add")
        self.reject("invalid_update", tx.plan, self.before, {SCENE: self.files[SCENE]}, action="add")
        self.reject("invalid_candidate", tx.plan, self.before, {SCENE: self.updates[SCENE]}, action="add")
        self.reject("invalid_candidate", tx.plan, self.before, {IDS: self.updates[IDS]}, action="add")
        self.reject("invalid_candidate", tx.plan, self.before,
                    {PREFAB: self.files[PREFAB].replace(b"40", b"-1")}, action="speed")
        invalid = json.loads(self.updates[IDS])
        invalid["events"][:2] = reversed(invalid["events"][:2])
        self.reject("history_rewrite", tx.plan, self.before, self.updates | {IDS: encode(invalid)},
                    action="add")
        reformatted = self.updates[IDS].replace(b'": "', b'":"', 1)
        self.reject("history_rewrite", tx.plan, self.before, self.updates | {IDS: reformatted}, action="add")
        hidden = json.loads(self.updates[IDS])
        hidden["events"].extend([dict(addLocal=HANGAR, localId="19"),
                                 dict(retireLocal=HANGAR, localId="19")])
        self.reject("unexpected_event", tx.plan, self.before, self.updates | {IDS: encode(hidden)},
                    action="add")
        self.assertEqual(tx.snapshot(self.root).digest, self.before.digest)

    def test_atomic_add_repeat_resume_retire_and_reinsert(self):
        proposal = self.proposal
        self.updates.clear()
        proposal.updates.clear()
        proposal.before.files.clear()
        after = tx.commit(proposal, approved=proposal.digest)
        self.assertEqual(after.files, self.files | add(self.before))
        self.assertEqual(after.digest, tx.commit(proposal, approved=proposal.digest).digest)
        self.assertEqual(tx.query(self.root, proposal.digest)["after"], after.digest)
        original = {k: self.files[k] for k in proposal.updates}
        for bad in ({}, original | {PREFAB: b"x"}, original | {IDS: self.files[IDS] + b" "}):
            self.reject("invalid_inverse", tx.resume, after, proposal.digest, bad)
        resumed = tx.resume(tx.snapshot(self.root), proposal.digest, original)
        self.assertEqual(resumed.digest, proposal.digest)
        self.reject("history_rewrite", tx.undo_plan, resumed, after)
        inverse = tx.undo_plan(resumed, after, updates=retire(after))
        undone = tx.commit(inverse, approved=inverse.digest)
        self.assertEqual(undone.files, self.files | retire(after))
        self.reject("invalid_candidate", tx.plan, undone, add(undone), action="reuse")
        reinsert = tx.undo_plan(inverse, undone, updates=add(undone, "19"))
        final = tx.commit(reinsert, approved=reinsert.digest)
        self.assertEqual(final.files, undone.files | add(undone, "19"))
        self.reject("stale", tx.commit, proposal, approved=proposal.digest)

    def test_live_guard_rechecked_before_moves_but_never_on_replay(self):
        calls = []

        def validate(files):
            self.assertEqual(files, self.files | self.updates)
            calls.append("validate")
            files.clear()

        p = tx.plan(self.before, self.updates, action="add", validate=validate, require_recheck=True)
        self.reject("recheck_required", tx.commit, p, approved=p.digest)
        completed = tx.commit(p, approved=p.digest, recheck=lambda: calls.append("live"))
        self.assertEqual(tx.commit(p, approved=p.digest).digest, completed.digest)
        self.assertEqual(calls, ["validate", "validate", "live"])
        old = {k: self.files[k] for k in p.updates}
        self.reject("recheck_required", tx.resume, completed, p.digest, old)
        undo = tx.undo_plan(p, completed, updates=retire(completed))
        self.reject("recheck_required", tx.commit, undo, approved=undo.digest)
        self.reject("stale", tx.commit, undo, approved=undo.digest, recheck=lambda: False)
        self.assertEqual(tx.snapshot(self.root).files, completed.files)

    def test_full_read_set_detects_moved_template_and_same_value_rewrites(self):
        for name in (PREFAB, "types.json", SCENE, IDS, "nova.project.json"):
            with self.subTest(name=name):
                source = tx.snapshot(self.root)
                p = tx.plan(source, self.updates, action="add")
                path = self.root / name
                old = path.stat()
                path.write_bytes(self.files[name])
                os.utime(path, ns=(old.st_atime_ns, old.st_mtime_ns))
                error = self.reject("stale", tx.commit, p, approved=p.digest)
                self.assertIn(name, error.paths)
                self.assertEqual(tx.snapshot(self.root).files, self.files)
        p = tx.plan(tx.snapshot(self.root), self.updates, action="add")
        moved = (self.root / PREFAB).rename(self.root / "assets/moved.json")
        self.reject("stale", tx.commit, p, approved=p.digest)
        self.assertEqual(moved.read_bytes(), self.files[PREFAB])

    def test_same_value_replacement_invalidates_pending_undo_and_receipt(self):
        speed = self.files[PREFAB].replace(b"40", b"60")
        p = tx.plan(self.before, {PREFAB: speed}, action="speed")
        after = tx.commit(p, approved=p.digest)
        undo = tx.undo_plan(p, after)
        replacement = self.base / "replacement"
        replacement.write_bytes(speed)
        replacement.replace(self.root / PREFAB)
        current = tx.snapshot(self.root)
        self.assertEqual(current.files, after.files)
        self.assertNotEqual(current.digest, after.digest)
        self.reject("stale", tx.undo_plan, p, current)
        self.reject("stale", tx.commit, undo, approved=undo.digest)
        self.reject("stale", tx.commit, p, approved=p.digest)
        self.assertEqual(tx.snapshot(self.root).digest, current.digest)

    def test_unsupported_filesystems_do_not_fall_back(self):
        with patch.object(tx.win, "_usn", side_effect=tx.win.CommitError("usn_unavailable")):
            self.reject("usn_unavailable", tx.snapshot, self.root)
        with patch.object(tx.win, "_move", None):
            self.reject("transaction_unavailable", tx.commit, self.proposal, approved=self.proposal.digest)
        failure = tx.win.CommitError("lock_failed", IDS)
        failure.__cause__ = OSError("unsupported transaction")
        failure.__cause__.winerror = 6853
        with patch.object(tx, "_locked", side_effect=failure):
            self.reject("transaction_unavailable", tx.commit, self.proposal, approved=self.proposal.digest)
        self.assertEqual(tx.snapshot(self.root).digest, self.before.digest)

    def test_unlabelled_os_error_identifies_the_rolled_back_write_set(self):
        p = self.proposal

        def fail_after_move(stage):
            if stage.startswith("moved:"):
                raise OSError("unlabelled write failure")

        with patch.object(tx, "_checkpoint", fail_after_move):
            failure = self.reject("write_failed", tx.commit, p, approved=p.digest)
        self.assertEqual(tx.snapshot(self.root).files, self.files)
        self.assertEqual(tx.query(self.root, p.digest)["state"], "not_committed")
        self.assertEqual(failure.operation, p.digest)
        self.assertEqual(failure.paths, tuple(sorted(p.updates)))
        self.assertEqual(failure.path, failure.paths[0])
        self.assertEqual(tx.TransactionError("failed", None).path, "")
        self.assertEqual(tx.TransactionError("failed", SCENE, paths=p.updates).path, SCENE)

    def test_error_on_second_move_rollback_and_no_retry(self):
        real_move = tx.win._move
        seen = []

        def fail_second(*args):
            seen.append(args[1])
            return real_move(*args) if len(seen) == 1 else False

        p = self.proposal
        with patch.object(tx.win, "_move", fail_second):
            self.reject("move_failed", tx.commit, p, approved=p.digest)
        self.assertEqual(len(seen), 2)
        self.assertEqual(tx.query(self.root, p.digest)["state"], "not_committed")
        self.reject("not_committed", tx.commit, p, approved=p.digest)
        self.assertEqual(tx.snapshot(self.root).files, self.files)

    def test_only_an_explicit_reapproved_attempt_can_follow_known_rollback(self):
        for i, stage in enumerate(("intent", "moved:" + IDS, "moved:" + SCENE)):
            with self.subTest(stage=stage):
                root = self.base / str(i) / "project"
                fixture(root)
                p = tx.plan(tx.snapshot(root), self.updates, action="add")
                self.interrupt(p, stage)
                self.reject("not_committed", tx.commit, p, approved=p.digest)
                self.reject("retry_denied", tx.retry, p, "0" * 64)
                before = tx.snapshot(root)
                for other in (tx.plan(before, self.updates, action="different"),
                              tx.plan(before, self.updates, action="add", require_recheck=True),
                              tx.plan(before, add(before, "19"), action="add")):
                    self.reject("retry_denied", tx.retry, other, p.digest)
                fresh = tx.plan(before, self.updates, action="add")
                retry = tx.retry(fresh, p.digest)
                self.assertNotEqual(retry.digest, p.digest)
                self.assertEqual(retry.review["retryOf"], p.digest)
                self.reject("approval_required", tx.commit, retry, approved=p.digest)
                after = tx.commit(retry, approved=retry.digest)
                self.assertEqual(after.files, self.files | self.updates)
                self.reject("retry_denied", tx.retry, fresh, retry.digest)
                self.assertEqual(tx.commit(retry, approved=retry.digest).digest, after.digest)
                old = {k: self.files[k] for k in retry.updates}
                self.assertEqual(tx.resume(after, retry.digest, old).digest, retry.digest)

    def test_changed_inventory_at_final_recheck_rejects_writes(self):
        p = self.proposal
        extra = self.root / "assets/extra.json"

        def change_inventory():
            extra.write_bytes(b"{}")

        self.reject("stale", tx.commit, p, approved=p.digest, recheck=change_inventory)
        self.assertEqual(tx.snapshot(self.root).files, self.files | {"assets/extra.json": b"{}"})

    def test_broken_receipt_is_never_overwritten_or_used_to_undo(self):
        p = self.proposal
        after = tx.commit(p, approved=p.digest)
        receipt = tx._folder(self.root, p.digest) / "result.json"
        receipt.write_bytes(b"{")
        self.assertEqual(tx.query(self.root, p.digest)["state"], "unknown")
        self.reject("repair_required", tx.commit, p, approved=p.digest)
        self.reject("stale", tx.undo_plan, p, after, updates=retire(after))
        self.reject("retry_denied", tx.retry, p, p.digest)
        self.assertEqual(receipt.read_bytes(), b"{")
        self.assertEqual(tx.snapshot(self.root).digest, after.digest)

    def test_old_receipt_cannot_be_applied_to_another_project_at_same_path(self):
        p = self.proposal
        tx.commit(p, approved=p.digest)
        saved = self.base / "saved"
        self.assertTrue(all(path.resolve().parent == self.base.resolve() for path in (self.root, saved)))
        self.assertFalse(saved.exists())
        self.root.rename(saved)
        fixture(self.root)
        self.assertEqual(tx.query(self.root, p.digest)["state"], "unknown")
        self.reject("repair_required", tx.commit, p, approved=p.digest)
        self.assertEqual(tx.snapshot(self.root).files, self.files)
        self.assertEqual(tx.snapshot(saved).files, self.files | self.updates)

    def test_process_death_before_between_and_after_moves(self):
        for i, stage in enumerate(("intent", "moved:" + IDS, "moved:" + SCENE,
                                   "replaced", "committed")):
            with self.subTest(stage=stage):
                root = self.base / str(i) / "project"
                fixture(root)
                p = tx.plan(tx.snapshot(root), self.updates, action="add")
                self.interrupt(p, stage)
                committed = stage in ("replaced", "committed")
                current = tx.snapshot(root)
                self.assertEqual(current.files, self.files | self.updates if committed else self.files)
                receipt = tx.query(root, p.digest)
                self.assertEqual(receipt["state"], "committed" if committed else "not_committed")
                self.assertEqual(receipt["recovered"], stage != "committed")
                self.assertEqual(tx.query(root, p.digest), receipt)
                self.assertEqual(tx.snapshot(root).digest, current.digest)
                if stage == "committed":
                    old = {k: self.files[k] for k in p.updates}
                    self.assertEqual(tx.resume(current, p.digest, old).digest, p.digest)
                elif stage == "replaced":
                    self.reject("repair_required", tx.commit, p, approved=p.digest)
                    self.reject("stale", tx.undo_plan, p, current, updates=retire(current))

    def test_unknown_commit_preserves_foreign_changes_and_reports_paths(self):
        p = self.proposal
        self.interrupt(p, "replaced")
        external = self.files[PREFAB].replace(b"40", b"100")
        (self.root / PREFAB).write_bytes(external)
        receipt = tx.query(self.root, p.digest)
        self.assertEqual(receipt["state"], "unknown")
        self.assertEqual(receipt["paths"], [PREFAB])
        error = self.reject("repair_required", tx.commit, p, approved=p.digest)
        self.assertEqual(error.operation, p.digest)
        self.assertEqual(error.paths, (PREFAB,))
        self.assertEqual(tx.snapshot(self.root).files, self.files | self.updates | {PREFAB: external})


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        child(*sys.argv[2:])
    else:
        unittest.main()
