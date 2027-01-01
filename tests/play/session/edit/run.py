"""PLTRACE-02. Real S2 project copies with controlled presentation records."""
import argparse
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[4]
CLI = ROOT / "tools/qa_cli/nova_agent.py"
sys.path[:0] = [str(ROOT / "tools" / name) for name in ("qa_cli", "asset_baker", "binding_generator")]
import agent_edit as edit
import agent_project
import nova_agent
from nova_baker import edit_transaction as tx, scene_edits, state_edit


def write(path, value):
    data = json.dumps(value, ensure_ascii=False, allow_nan=False).encode()
    path.write_bytes(data)
    return sha256(data).hexdigest()


class Checks:
    def setUp(self):
        # Only the working copy and its sibling journal can be edited.
        temporary = TemporaryDirectory(dir=self.work, prefix="会话 ")
        self.addCleanup(temporary.cleanup)
        self.home = Path(temporary.name)
        self.root = self.home / self.game
        shutil.copytree(self.projects / ("preview-" + self.game) / "project",
                        self.root, copy_function=shutil.copyfile)
        self.observation = self.home / "observed.json"
        self.grant = self.home / "project-grant.json"
        original = tx.snapshot(self.root)
        added = self.setup_placement(original)
        self.before = tx.commit(added, approved=added.digest)
        self.scene, = {name for name in added.updates if name.startswith("Assets/")}
        self.selection = dict(viewport="primary", point=[160, 180], instance="A")
        self.request = dict(op="set", address=self.address, selection=self.selection, scope="source",
                            expected=dict(effective=self.old, overrideExists=False), value=self.new)
        self.capture(1)

    def capture(self, number):
        source = tx.snapshot(self.root)
        view = agent_project.describe(source)
        data = agent_project.inspect(source, self.address)
        self.selection.update(frame=number, submission=number + 100)
        instances = [dict(id=key, world="W", load=key, object="button-or-ship", objectGeneration=1,
                          alive=True, address=self.address, layers=data["layers"],
                          runtime=data["source"]["runtime"], runtimeOverride=False, dynamic=False)
                     for key in ("A", "B")]
        draw = dict(instance="A", objectGeneration=1, rect=[0, 0, 100, 100], input="target",
                    transform=[1, 0, 0, 1, 100, 100], clips=[[100, 100, 100, 100]], opacity=1)
        frame = dict(viewport="primary", frame=number, submission=number + 100, submitted=True,
                     presented=True, bounds=[0, 0, 800, 600], draws=[draw])
        self.obs = dict(schema="nova.session.v1", session="b" * 32, runtimeId=2, generation=3,
                        mountGeneration=number, sdkId=view["sdkId"], buildId=view["buildId"],
                        contentRevision=view["contentRevision"], sourceRevision=source.digest,
                        host=dict(kind="managed", assembly="Fixture.dll", sha256="a" * 64, presentation="cpu"),
                        frames=[frame], instances=instances, instancesComplete=True)
        self.authorize()

    def authorize(self, **changes):
        self.grant_data = dict(schema="nova.agent.grant.v1", actor="测试负责人", project=str(self.root),
                               observationPin=write(self.observation, self.obs), address=self.address,
                               scope="source", permissions=["editSource"]) | changes
        self.options = dict(observation=self.observation, grant=self.grant,
                            grant_pin=write(self.grant, self.grant_data), select=nova_agent.select)

    def command(self, action, request, *, approved=None, error=None):
        path = self.home / "request.json"
        write(path, request)
        args = [sys.executable, "-I", "-B", "-S", "-X", "utf8", CLI, action,
                "--project", self.root, "--request", path]
        if action != "status":
            args.extend(["--observation", self.observation, "--grant", self.grant,
                         "--grant-pin", self.options["grant_pin"]])
        if approved:
            args.extend(["--approve", approved])
        result = subprocess.run(args, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 2 if error else 0, (result.stdout, result.stderr))
        data = json.loads(result.stdout)
        self.assertEqual(data["ok"], error is None)
        if error:
            self.assertEqual(data["error"]["code"], error)
        return data

    def propose(self, request=None):
        return edit.plan(self.root, request or self.request, **self.options)

    def submit(self, proposal, request=None):
        return edit.commit(self.root, request or self.request, approved=proposal["plan"]["digest"], **self.options)

    def reject(self, code, function, *args, **kwargs):
        with self.assertRaises(ValueError) as caught:
            function(*args, **kwargs)
        self.assertEqual(getattr(caught.exception, "code", None), code, caught.exception)

    def test_cli_plan_commit_status_and_independent_undo(self):
        planned = self.command("plan", self.request)
        review = planned["plan"]
        self.assertFalse(planned["committed"])
        self.assertEqual(tx.snapshot(self.root).digest, self.before.digest)
        self.assertEqual(review["before"]["effective"], self.old)
        self.assertEqual(review["after"]["effective"], self.new)
        self.assertEqual(set(review["writeSet"]), {self.scene})
        self.assertEqual(review["readSet"], self.before.versions)
        self.assertEqual(review["frame"]["shared"], ["A", "B"])
        self.assertEqual(review["frame"]["selected"], "A")
        self.assertEqual(review["dynamicUsers"], "unknown")
        self.assertFalse(review["reload"]["automatic"])
        self.command("commit", self.request, approved="0" * 64, error="approval_required")
        committed = self.command("commit", self.request, approved=review["digest"])
        self.assertEqual(committed["plan"], review)
        self.assertEqual(committed["readback"]["runtime"], self.new)
        self.assertEqual(committed["snapshot"], tx.snapshot(self.root).digest)
        self.command("commit", self.request, approved=review["digest"], error="already_submitted")
        self.grant.unlink()
        self.observation.unlink()
        status = self.command("status", dict(operation=review["digest"]))
        self.assertEqual(status["receipt"], committed["receipt"])
        self.assertEqual(status["receipt"]["state"], "committed")
        self.capture(2)
        undo = committed["undo"]
        self.command("plan", undo, error="stale_frame")
        undo["selection"] = self.selection
        reverse = self.command("plan", undo)
        self.assertNotEqual(reverse["plan"]["digest"], review["digest"])
        self.command("commit", undo, approved=review["digest"], error="already_submitted")
        restored = self.command("commit", undo, approved=reverse["plan"]["digest"])
        self.assertEqual(restored["readback"]["runtime"], self.old)
        self.assertEqual(tx.snapshot(self.root).files, self.before.files)
        self.assertNotEqual(tx.snapshot(self.root).digest, self.before.digest)

    def test_project_authority_does_not_come_from_observation_or_request(self):
        self.reject("grant_required", edit.plan, self.root, self.request, **(self.options | {"grant": None}))
        self.reject("invalid_request", self.propose, self.request | {"approved": True})
        for changes in (dict(project=str(self.home)), dict(permissions=["drive"]),
                        dict(permissions=["build", "publish"]), dict(scope="instance"),
                        dict(address=self.address | {"placements": ["17"]})):
            with self.subTest(changes=changes):
                self.authorize(**changes)
                self.reject("grant_denied", self.propose)
        self.obs["permissions"] = ["editSource"]
        self.authorize()
        self.reject("unexpected_authority", self.propose)
        self.assertEqual(tx.snapshot(self.root).digest, self.before.digest)

    def test_double_load_and_masked_or_incomplete_instances(self):
        self.authorize(scope="instance")
        self.reject("shared_instance", self.propose, self.request | {"scope": "instance"})
        self.obs["instances"][0]["runtimeOverride"] = True
        self.authorize()
        self.reject("runtime_override", self.propose)
        self.obs["instances"][0]["runtimeOverride"] = False
        self.obs["instances"][1]["dynamic"] = True
        self.authorize()
        self.reject("masked", self.propose)
        self.obs["instancesComplete"] = False
        self.authorize()
        self.reject("incomplete_instances", self.propose)
        self.assertEqual(tx.snapshot(self.root).digest, self.before.digest)

    def test_stale_headless_closed_and_ambiguous_presentations(self):
        partial = deepcopy(self.request)
        del partial["selection"]["instance"]
        self.reject("shared_source", self.propose, partial)
        frame = self.obs["frames"][0]
        self.obs["frames"].append(frame | dict(frame=2, submission=102))
        self.authorize()
        self.reject("stale_frame", self.propose)
        self.obs["frames"] = [frame | dict(presented=False)]
        self.authorize()
        self.reject("unpresented", self.propose)
        self.obs.update(frames=[frame], hostClosed=True)
        self.authorize()
        self.reject("stale_observation", self.propose)
        self.assertEqual(tx.snapshot(self.root).digest, self.before.digest)

    def test_field_permission_must_survive_even_a_valid_new_project_grant(self):
        types = self.root / "types.json"
        manifest = self.root / "nova.project.json"
        catalog, config = json.loads(types.read_bytes()), json.loads(manifest.read_bytes())
        field = next(f for t in catalog["types"] if t["guid"] == self.address["typeGuid"]
                     for f in t["fields"] if f["stableId"] == self.address["stableId"])
        field["permissions"].remove("update")
        config["declarations"]["sha256"] = write(types, catalog)
        write(manifest, config)
        self.capture(2)
        updated = tx.snapshot(self.root)
        self.reject("read_only", self.propose)
        self.assertEqual(tx.snapshot(self.root).digest, updated.digest)

    def test_same_value_authority_replacement_expires_old_approval(self):
        for path in (self.observation, self.grant):
            with self.subTest(path=path.name):
                planned = self.propose()
                stamp = path.stat()
                path.write_bytes(path.read_bytes())
                os.utime(path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
                fresh = self.propose()
                self.assertNotEqual(planned["plan"]["digest"], fresh["plan"]["digest"])
                self.reject("approval_required", self.submit, planned)
                self.assertEqual(edit.status(self.root, planned["plan"]["digest"])["state"], "missing")
        self.assertEqual(tx.snapshot(self.root).digest, self.before.digest)

    def test_revoke_or_change_frame_after_durable_intent(self):
        for cause in ("revoke", "change_frame", "same_value_capture"):
            with self.subTest(cause=cause):
                self.capture(1)
                proposal = self.propose()

                def change(stage):
                    if stage != "intent":
                        return
                    if cause == "revoke":
                        write(self.grant, self.grant_data | {"permissions": []})
                    elif cause == "change_frame":
                        self.obs["frames"][0]["frame"] += 1
                        write(self.observation, self.obs)
                    else:
                        self.observation.write_bytes(self.observation.read_bytes())

                with patch.object(tx, "_checkpoint", change):
                    self.reject("grant_revoked" if cause == "revoke" else "stale_observation",
                                self.submit, proposal)
                self.assertEqual(edit.status(self.root, proposal["plan"]["digest"])["state"], "not_committed")
                self.assertEqual(tx.snapshot(self.root).files, self.before.files)

    def test_grant_and_capture_stay_locked_during_rename(self):
        seen = []

        def change(stage):
            if stage == "moved:" + self.scene:
                for path in (self.observation, self.grant):
                    with self.assertRaises(OSError):
                        path.write_bytes(b"unapproved")
                    seen.append(path)

        with patch.object(tx, "_checkpoint", change):
            submitted = self.submit(self.propose())
        self.assertTrue(submitted["committed"])
        self.assertEqual(seen, [self.observation, self.grant])

    def test_dependency_move_and_same_value_version_block_old_approval(self):
        path = self.root / self.template
        for cause in ("rewrite", "move"):
            with self.subTest(cause=cause):
                self.capture(1)
                old = self.propose()
                if cause == "move":
                    target = path.with_name("moved.json")
                    self.assertEqual(target.resolve().parent, path.resolve().parent)
                    self.assertFalse(target.exists())
                    path = path.rename(target)
                else:
                    before = path.stat()
                    path.write_bytes(path.read_bytes())
                    os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
                self.reject("stale", self.submit, old)
                self.assertEqual((self.root / self.scene).read_bytes(), self.before.files[self.scene])
                self.assertEqual(edit.status(self.root, old["plan"]["digest"])["state"], "missing")
        self.capture(2)
        self.assertEqual(self.submit(self.propose())["readback"]["effective"], self.new)

    def test_undo_rejects_tampering_and_same_value_replacement(self):
        result = self.submit(self.propose())
        self.capture(2)
        inverse = result["undo"] | {"selection": self.selection}
        damaged = deepcopy(inverse)
        damaged["inverse"]["proof"]["patch"]["replacement"] = "unrelated"
        self.reject("invalid_inverse", self.propose, damaged)
        approved = self.propose(inverse)
        current = tx.snapshot(self.root)
        path = self.root / self.scene
        path.write_bytes(path.read_bytes())
        self.reject("stale", self.submit, approved, inverse)
        self.capture(3)
        self.reject("stale", self.propose, inverse)
        self.assertEqual(tx.snapshot(self.root).files, current.files)

    def test_fresh_selection_cannot_undo_through_another_authors_reorder(self):
        result = self.submit(self.propose())
        reorder = scene_edits.plan_reorder(tx.snapshot(self.root), self.address["rootGuid"], ["18", "16", "17"])
        latest = tx.commit(reorder, approved=reorder.digest)
        self.capture(3)
        inverse = result["undo"] | {"selection": self.selection}
        self.reject("stale", self.propose, inverse)
        self.assertEqual(tx.snapshot(self.root).digest, latest.digest)

    def test_lost_readback_preserves_operation_and_never_reapplies_it(self):
        planned = self.propose()
        number = planned["plan"]["digest"]
        read, events = tx.snapshot, []

        def unavailable(path):
            if "committed" in events:
                raise OSError("reader disconnected")
            return read(path)

        with patch.object(tx, "_checkpoint", events.append), patch.object(tx, "snapshot", unavailable):
            with self.assertRaises(tx.TransactionError) as caught:
                self.submit(planned)
        self.assertEqual((caught.exception.code, caught.exception.operation), ("readback_failed", number))
        current = tx.snapshot(self.root)
        receipt = edit.status(self.root, number)
        self.assertEqual((receipt["state"], receipt["after"]), ("committed", current.digest))
        self.reject("already_submitted", self.submit, planned)
        self.assertEqual(tx.snapshot(self.root).digest, current.digest)

    def test_restore_then_undo_restores_entire_previous_source(self):
        self.submit(self.propose())
        own = tx.snapshot(self.root)
        self.capture(2)
        clear = dict(op="restore", address=self.address, scope="source", selection=self.selection,
                     expected=dict(effective=self.new, overrideExists=True))
        result = self.submit(self.propose(clear), clear)
        self.assertFalse(result["readback"]["overrideExists"])
        self.assertEqual(result["readback"]["runtime"], self.old)
        self.capture(3)
        undo = result["undo"] | {"selection": self.selection}
        self.submit(self.propose(undo), undo)
        self.assertEqual(tx.snapshot(self.root).files, own.files)


class Starfall(Checks, unittest.TestCase):
    game, template, old, new = "Starfall", "Assets/ship.json", 40, 80
    address = dict(rootGuid="c211000000000001", placements=["18"], node="9", component="11",
                   typeGuid="f211000000000001", stableId="1", field="speed")

    def setup_placement(self, original):
        return scene_edits.plan_add(original, self.address["rootGuid"], "ship")


class Starport(Checks, unittest.TestCase):
    game, template, old, new = "Starport", "Assets/launch.json", 378, 420
    binding = state_edit.StateBinding("c222000000000001", "launch", "c222000000000002", "9", "11",
                                     "f222000000000001", "state", "2", "width", "1")
    address = binding.address("18")

    def setup_placement(self, original):
        return state_edit.plan_split(original, self.binding, 1,
                                     expected=dict(effective=self.old, overrideExists=False))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--projects", type=Path, required=True, help="S2 preview-Starfall and preview-Starport parent")
    parser.add_argument("--work", type=Path, required=True, help="existing private NTFS temporary directory")
    options, args = parser.parse_known_args()
    Checks.projects = options.projects.resolve(strict=True)
    Checks.work = options.work.resolve(strict=True)
    if Checks.work.is_relative_to(ROOT) or Checks.work.is_relative_to(Checks.projects):
        parser.error("work directory must be outside repository and source projects")
    unittest.main(argv=[sys.argv[0], *args])
