"""PLEDIT-01/02 Hangar. Edit sources, observe two live Worlds, then compare shipping packs."""

import argparse
from dataclasses import asdict, replace
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
from unittest.mock import patch


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TYPES = ROOT / "tests/play/types"
sys.path[:0] = [str(d) for d in (HERE, TYPES / "consumer", ROOT / "tools/qa_cli",
                                 ROOT / "tools/asset_baker", ROOT / "tools/binding_generator")]

from checks import (FIRST, HANGAR, INITIAL, LEDGER, REORDERED, REPAIRED, SCENE, TEMPLATE,
                    THREE, TUNED, address, check_motion, check_view, expected, live_selection, require, same_active)
from inspect_impact import revision
from nova_baker import edit_transaction as tx
from nova_baker import scene_edits as scene
from nova_baker.placement_edit import plan_restore, plan_value, validate_live
from nova_baker.ref_delivery import build_delivery
from nova_baker.source_json import parse
from nova_baker.structured_graph import GraphError
from probe import Probe, build_probe


FIELDS = ("children", 0, "components", 0, "fields")
VALUE = ("children", 2, "overrides", 0, "value")


def save(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) + "\n", encoding="utf-8")


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def code_inputs():
    consumer = TYPES / "consumer"
    baker = ROOT / "tools/asset_baker/nova_baker"
    paths = [HERE / "run.py", HERE / "checks.py", ROOT / "tools/qa_cli/inspect_impact.py",
             ROOT / "tools/binding_generator/project_types.py",
             ROOT / "sdk/packaging/authoring/SceneClient/ProjectScene.cs",
             *(consumer / name for name in ("probe.py", "Probe.csproj", "Consumer.cs", "Program.cs")),
             *(baker / (name + ".py") for name in ("asset_impact", "edit_transaction", "placement_edit",
                                                   "placement_patch", "ref_delivery", "scene_edits",
                                                   "windows_commit"))]
    return {path.relative_to(ROOT).as_posix(): digest(path) for path in paths}


def verify(profile, build, pin):
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", ROOT / "tools/binding_generator/project_types.py",
               "--verify", build, "--pin", pin]
    result = subprocess.run(command, capture_output=True, timeout=60)
    require(result.returncode == 0, f"invalid {profile} input {result.stdout!r} {result.stderr!r}")
    receipt = json.loads(result.stdout)
    require(receipt["ok"] and receipt["namespace"] == "starfall" and receipt["profile"] == profile,
            f"expected Starfall {profile}")
    original = ROOT / "games/authoring/Starfall"
    manifest = json.loads((build / "build.json").read_bytes())
    require(manifest["project"] == {f.relative_to(original).as_posix(): digest(f)
                                    for f in original.rglob("*") if f.is_file()}, "wrong source project")
    for name, expected_digest in manifest["project"].items():
        if name != "nova.project.json":
            require(digest(build / "project" / name) == expected_digest, "source changed in type build")
    return receipt


def copy_files(root, files):
    root.mkdir(parents=True)
    for name, raw in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(raw)
    return root


def tune(current, old, new, live=None):
    return plan_value(current, address(), expected=old, raw_value=str(new).encode("ascii"), live=live)


class Run:
    def __init__(self, out):
        self.out = out
        self.cases = {}
        self.failures = {}
        self.operations = 0

    def record(self, stage, **data):
        with (self.out / "trace.jsonl").open("a", encoding="utf-8") as trace:
            print(json.dumps(dict(stage=stage, **data), ensure_ascii=False, allow_nan=False), file=trace)

    def reject(self, stage, current, code, operation):
        try:
            operation()
        except ValueError as error:
            require(getattr(error, "code", None) == code, f"{stage} expected {code}, got {error}")
            result = dict(code=code, path=error.path, message=str(error))
        else:
            raise ValueError(f"{stage} should have failed")
        require(tx.snapshot(current.root) == current, f"{stage} mutated source or version")
        self.failures[stage] = result
        self.record(stage, refusal=result)
        return result

    def commit(self, stage, change, targets=(SCENE,), recheck=None):
        require(set(change.updates) == set(targets), f"{stage} unexpected write set")
        self.record(stage, review=change.review, approved=change.digest)
        after = tx.commit(change, approved=change.digest, recheck=recheck)
        require(after.files == change.before.files | change.updates, f"{stage} unexpected changes")
        require(tx.snapshot(after.root) == after, f"{stage} different on disk")
        receipt = tx.query(after.root, change.digest)
        require(receipt["state"] == "committed" and receipt["after"] == after.digest
                and receipt["operation"] == change.digest, "missing receipt")
        self.record(stage, committed=receipt)
        self.operations += 1
        return after

    def preview(self, probe, name, snapshot, speeds, override=None, session="a"):
        view = probe.request(dict(project=str(snapshot.root), session=session))
        require(view.get("session") == session, f"{name} wrong session {view}")
        facts = check_view(view, snapshot.files, speeds, revision(snapshot.files), override)
        require(name not in self.cases, f"duplicate stage {name}")
        self.cases[name] = snapshot, speeds, override
        self.record(name, preview=view, source=facts, dynamicUsers="unknown")
        return view

    def additions(self, current):
        change = scene.plan_add(current, HANGAR, "ship")
        self.reject("missing-ledger", current, "invalid_candidate",
                    lambda: tx.plan(current, {SCENE: change.updates[SCENE]}, action="omit ledger"))
        self.reject("duplicate-local", current, "reused_local",
                    lambda: scene.plan_add(current, HANGAR, "ship", local_id="17"))
        self.reject("unapproved", current, "approval_required", lambda: tx.commit(change, approved=""))

        interrupted = tx.snapshot(copy_files(self.out / "interrupted", current.files))
        pending = scene.plan_add(interrupted, HANGAR, "ship")
        checkpoints = []

        def interrupt(stage):
            if stage.startswith("moved:"):
                checkpoints.append(stage)
                raise OSError("injected failure after first transactional move")

        with patch.object(tx, "_checkpoint", interrupt):
            self.reject("between-moves", interrupted, "write_failed",
                        lambda: tx.commit(pending, approved=pending.digest))
        require(checkpoints == ["moved:" + SCENE], "missed first move")
        status = tx.query(interrupted.root, pending.digest)
        require(status["state"] == "not_committed", f"ambiguous rollback {status}")
        self.record("between-moves", receipt=status, checkpoints=checkpoints)

        after = self.commit("allocate", change, (SCENE, LEDGER))
        old = json.loads(current.files[LEDGER])["events"]
        require(json.loads(after.files[LEDGER])["events"] == old + [dict(addLocal=HANGAR, localId="18")],
                "wrong allocation")
        return after

    def shared(self, probe, current):
        first = self.preview(probe, "added", current, THREE)
        other = self.preview(probe, "second-world", current, THREE, session="b")
        require(first["process"] == other["process"] and first["world"] != other["world"], "World isolation")

        def observe(session):
            view = probe.request(dict(observe=True, session=session))
            require(view.get("ok") is True and view["session"] == session, "observation failed")
            return view

        def fresh():
            return live_selection([observe("a"), observe("b")])

        inherited = expected(40, False)
        for speed in (40, 76):
            masked = probe.request(dict(session="b", project=str(current.root),
                                        argument=dict(placement="18", speed=speed)))
            self.record(f"argument-{speed}", response=masked)
            require(masked.get("ok") is True and masked["revision"] == first["revision"],
                    f"argument load failed {masked}")
            check_motion(masked["items"], {**INITIAL, "18": speed})
            target = masked["items"][-1]
            require([v["runtimeOverride"] for v in masked["items"]] == [False, False, True]
                    and target["layers"][:-1] == other["items"][-1]["layers"]
                    and target["layers"][-1] == dict(layer="argument", value=speed, sourceName="speed",
                                                     file="arguments", path="/speed"),
                    "wrong runtime argument source")
            live = fresh()
            self.reject(f"masked-{speed}", current, "masked", lambda: tune(current, inherited, 80, live))
            same_active(first, observe("a"))
        other = self.preview(probe, "unmasked", current, THREE, session="b")
        old = fresh()
        require(len(old.instances) == 2, "shared placement missing")
        self.record("shared-source", address=address(), observed=asdict(old))
        for code, alteration in (("shared_instance", dict(scope="instance")),
                                 ("incomplete_instances", dict(complete=False)),
                                 ("ambiguous_instance", dict(instances=(old.selected, old.selected)))):
            selection = replace(old, **alteration)
            self.reject(code, current, code, lambda: tune(current, inherited, 80, selection))
        for code, expectation in (("value_mismatch", expected(41, False)),
                                  ("override_mismatch", expected(40, True))):
            self.reject(code, current, code, lambda: plan_value(
                current, address(), expected=expectation, raw_value=b"80", live=old))

        pending = tune(current, inherited, 80, old)
        reopened = self.preview(probe, "same-source-reopen", current, THREE)
        require(reopened["world"] == first["world"] and reopened["generation"] > first["generation"]
                and reopened["instance"] != first["instance"], "stale instance not replaced")
        self.reject("instance-replaced", current, "stale_instance", lambda: tx.commit(
            pending, approved=pending.digest, recheck=lambda: validate_live(old, fresh())))
        approved = fresh()
        change = tune(current, inherited, 80, approved)
        self.reject("missing-recheck", current, "recheck_required",
                    lambda: tx.commit(change, approved=change.digest))
        self.reject("old-approval", current, "approval_required", lambda: tx.commit(
            change, approved=pending.digest, recheck=lambda: validate_live(approved, fresh())))

        def recheck():
            validate_live(approved, fresh())

        updated = self.commit("source-80", change, recheck=recheck)
        require(tx.commit(change, approved=change.digest, recheck=recheck) == updated, "repeated edit")
        same_active(reopened, observe("a"))
        same_active(other, observe("b"))
        active = self.preview(probe, "speed-80", updated, TUNED, "18")
        same_active(other, observe("b"))
        supplied = expected(80, True)
        self.reject("expired-selection", updated, "stale_instance",
                    lambda: tune(updated, supplied, 60, replace(fresh(), selected=approved.selected)))
        self.preview(probe, "other-reopened", updated, TUNED, "18", session="b")
        same_active(active, observe("a"))

        approval = fresh()
        failure = self.reject("negative-speed", updated, "field_out_of_range",
                              lambda: tune(updated, supplied, -1, approval))
        pointer = "/children/2/overrides/0/value"
        require(failure["path"] == SCENE + pointer, "planner missed negative speed location")
        bad = parse(updated.files[SCENE]).replace(VALUE, b"-1")
        invalid = copy_files(self.out / "negative", updated.files | {SCENE: bad.raw})
        failed = probe.request(dict(project=str(invalid), session="a"))
        require(failed["ok"] is False and (failed["code"], failed["file"], failed["path"], failed["offset"])
                == ("field_out_of_range", SCENE, pointer, bad.spans[VALUE][0]), "loader missed negative speed")
        same_active(active, failed)
        same_active(active, observe("a"))
        self.failures["invalid-reload"] = {k: failed[k] for k in ("code", "file", "path", "offset")}
        self.record("invalid-reload", response=failed, refusal=self.failures["invalid-reload"])
        repaired = self.commit("repair", tune(updated, supplied, 60, approval),
                               recheck=lambda: validate_live(approval, fresh()))
        require(repaired.files[SCENE] == parse(updated.files[SCENE]).replace(VALUE, b"60").raw,
                "speed edit touched unrelated bytes")
        self.preview(probe, "speed-60", repaired, REPAIRED, "18")
        return repaired, updated

    def inheritance(self, probe, current):
        ordered = self.commit("move-18", scene.plan_reorder(current, HANGAR, FIRST))
        self.preview(probe, "reordered", ordered, REORDERED, "18")
        observed = live_selection([probe.request(dict(session=name, observe=True)) for name in ("a", "b")])
        change = plan_restore(ordered, address(), expected=expected(60, True), live=observed)

        def recheck():
            views = [probe.request(dict(session=name, observe=True)) for name in ("a", "b")]
            validate_live(observed, live_selection(views))

        restored = self.commit("restore", change, recheck=recheck)
        self.preview(probe, "inherited", restored, dict.fromkeys(FIRST, 40))
        for label, path, raw, value in (("template-60", FIELDS + ("speed",), b"60", 60),
                                        ("default-15", FIELDS, b"{}", 15)):
            ship = parse(restored.files[TEMPLATE]).replace(path, raw)
            change = tx.plan(restored, {TEMPLATE: ship.raw}, action=label)
            restored = self.commit(label, change, (TEMPLATE,))
            self.preview(probe, label, restored, dict.fromkeys(FIRST, value))

    def branches(self, probe, initial, added, tuned):
        def branch(name, base):
            return tx.snapshot(copy_files(self.out / "branches" / name, base.files))

        def structure(stage, change):
            return self.commit(stage, change, (SCENE, LEDGER))

        before = branch("retirement", initial)
        create = scene.plan_add(before, HANGAR, "ship")
        current = structure("branch-add", create)
        removed = scene.plan_undo_add(create, current)
        retired = structure("undo-add", removed)
        events = json.loads(retired.files[LEDGER])["events"]
        require(events == json.loads(added.files[LEDGER])["events"] + [dict(retireLocal=HANGAR, localId="18")],
                "retirement erased history")
        require(retired.files[SCENE] == initial.files[SCENE], "undo-add changed existing placements")
        self.preview(probe, "retired", retired, INITIAL)
        self.reject("reuse-retired", retired, "reused_local",
                    lambda: scene.plan_reinsert(removed, retired, local_id="18"))
        insert, remap = scene.plan_reinsert(removed, retired)
        require(remap == {"18": "19"}, "wrong remap")
        self.record("remap", identity=remap)
        remapped = structure("reinsert", insert)
        self.preview(probe, "remapped", remapped, {**INITIAL, "19": 40})

        before = branch("sort-first", added)
        ordered = self.commit("sort-first", scene.plan_reorder(before, HANGAR, FIRST))
        require(ordered.files == self.cases["inherited"][0].files, "restore changed unrelated bytes")
        edited = self.commit("edit-after-sort", tune(ordered, expected(40, False), 80))
        self.preview(probe, "sorted-80", edited, {"18": 80, **INITIAL}, "18")
        deleted = scene.plan_remove(edited, HANGAR, "18")
        without = structure("delete-tuned", deleted)
        self.preview(probe, "without-18", without, INITIAL)
        restore, remap = scene.plan_reinsert(deleted, without)
        require(remap == {"18": "19"}, "deleted override remap")
        new_ship = structure("restore-tuned", restore)
        self.preview(probe, "sorted-19", new_ship, {"19": 80, **INITIAL}, "19")

        for mode in ("undo", "template", "move", "rewrite"):
            before = branch(mode, tuned)
            change = tune(before, expected(80, True), 60)
            after = self.commit(mode + "-to-60", change)
            inverse = tx.undo_plan(change, after)
            if mode == "undo":
                reverted = self.commit("undo-to-80", inverse)
                require(reverted.files == tuned.files, "undo changed unrelated bytes")
                self.preview(probe, "undone", reverted, TUNED, "18")
                continue

            # Another writer changes a dependency after review in an isolated copy.
            template = after.root / TEMPLATE
            if mode == "template":
                template.write_bytes(parse(after.files[TEMPLATE]).replace(FIELDS + ("speed",), b"70").raw)
            elif mode == "move":
                template.rename(template.with_name("moved.json"))
            else:
                template.write_bytes(after.files[TEMPLATE])
            concurrent = tx.snapshot(after.root)
            require(concurrent.digest != after.digest, "concurrent version not observed")
            result = self.reject("stale-" + mode, concurrent, "stale",
                                 lambda: tx.commit(inverse, approved=inverse.digest))
            require(TEMPLATE in result["message"], "dependency missing from conflict list")
            fresh = tune(concurrent, expected(60, True), 80)
            self.reject("reauthorize-" + mode, concurrent, "approval_required",
                        lambda: tx.commit(fresh, approved=inverse.digest))
            reopened = self.commit("reauthorized-" + mode, fresh)
            require(reopened.files == concurrent.files | {SCENE: tuned.files[SCENE]},
                    "lost concurrent dependency")

    def shipping(self, probe, pack):
        factory = digest(pack / "bin/Game.Factory.dll")
        types = digest(pack / "types.json")
        invalid = self.out / "negative"
        rejected = self.out / "releases/negative"
        try:
            build_delivery(invalid, rejected, target="windows", build_id=factory, abi=1, types_sha256=types)
        except GraphError as error:
            require((error.code, error.file, error.path, error.offset) ==
                    ("field_out_of_range", SCENE, VALUE, parse((invalid / SCENE).read_bytes()).spans[VALUE][0]),
                    "packaging rejected a different field")
            require(not rejected.exists(), "partially published invalid delivery")
            self.failures["pack-negative"] = dict(code=error.code, file=error.file, path=error.path,
                                                   offset=error.offset)
            self.record("pack-negative", refusal=self.failures["pack-negative"])
        else:
            raise ValueError("invalid speed published")
        results = {}
        for name, (current, speeds, override) in self.cases.items():
            files = current.files
            source = copy_files(self.out / "sources" / name, files)
            release = self.out / "releases" / name
            receipt = build_delivery(source, release, target="windows", build_id=factory,
                                     abi=1, types_sha256=types)
            delivery = shutil.copytree(release / "delivery", self.out / "player" / name)
            require({p.name for p in delivery.iterdir()} == {"catalog.json", "startup.pack"},
                    "unexpected payload in startup-only delivery")
            pin = receipt["contentRevision"]
            actual = probe.request(dict(pack=str(delivery), pin=pin, buildId=factory))
            origins = json.loads((release / "sources.json").read_bytes())
            check_view(actual, files, speeds, pin, override, origins)
            self.record(name, pack=actual)
            results[name] = dict(contentRevision=pin, sourceRevision=revision(files),
                                 order=list(speeds), speed=[row["value"] for row in actual["items"]],
                                 dx=[row["dx"] for row in actual["items"]])
        return results


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("preview", "pack", "dotnet", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--preview-pin", help="approved SHA-256 of preview build.json")
    parser.add_argument("--pack-pin", help="approved SHA-256 of pack build.json")
    args = parser.parse_args()
    out, dotnet = args.out.resolve(), args.dotnet.resolve(strict=True)
    builds = {k: getattr(args, k).resolve(strict=True) for k in ("preview", "pack")}
    require(not any(out.is_relative_to(root) for root in (ROOT, dotnet.parent, *builds.values())),
            "use a fresh external output")
    out.mkdir(parents=True)
    pins = {k: getattr(args, k + "_pin") or digest(v / "build.json") for k, v in builds.items()}
    inputs = {k: verify(k, v, pins[k]) for k, v in builds.items()}
    require(all(inputs["preview"][k] == inputs["pack"][k] for k in ("sdkPin", "digest")), "different SDK or types")
    code = code_inputs()
    save(out / "inputs.json", dict(args=sys.orig_argv, cwd=os.getcwd(), platform=platform.platform(),
                                   python=sys.version, builds=inputs, code=code))
    apps = {k: build_probe(dotnet, v / "bin", "starfall", k, out / ("build-" + k)) for k, v in builds.items()}
    run = Run(out)
    project = shutil.copytree(builds["preview"] / "project", out / "project")
    initial = tx.snapshot(project)
    with Probe(dotnet, apps["preview"], out / "preview") as probe:
        run.preview(probe, "initial", initial, INITIAL)
        added = run.additions(initial)
        repaired, tuned = run.shared(probe, added)
        run.inheritance(probe, repaired)
    with Probe(dotnet, apps["preview"], out / "branches-probe") as probe:
        run.branches(probe, initial, added, tuned)
    with Probe(dotnet, apps["pack"], out / "pack") as probe:
        cases = run.shipping(probe, builds["pack"])
    require(inputs == {k: verify(k, v, pins[k]) for k, v in builds.items()}, "type builds changed during test")
    require(code == code_inputs(), "editor or probe changed during test")
    summary = dict(ok=True, mode="headless", frameMeaning="World.Advance(0.5f) + EndFrame",
                   inputs=digest(out / "inputs.json"), trace=digest(out / "trace.jsonl"),
                   profiles=list(builds), transactions=run.operations, refusals=run.failures, cases=cases)
    save(out / "result.json", summary)
    print(json.dumps(dict(ok=True, previewAndPack=len(cases), transactions=run.operations,
                          refusals=len(run.failures), report=str(out / "result.json"))))


if __name__ == "__main__":
    main()
