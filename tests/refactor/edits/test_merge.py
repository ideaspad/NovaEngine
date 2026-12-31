"""Fault injection on disposable NTFS copies. No device or live-host claims."""

from contextlib import contextmanager
from copy import deepcopy
from dataclasses import dataclass
from hashlib import sha256
import json
import multiprocessing
import os
from pathlib import Path
import subprocess
import sys
import traceback
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), *(str(ROOT / "tools" / name)
                            for name in ("qa_cli", "asset_baker", "binding_generator"))]
try:
    from run import fingerprint, project_files, write
    from test_proposal import Recorded, ADDRESS, SCENE, ensure
    from observation import replay
    from nova_baker import windows_commit as disk
    import merge_override as merge
finally:
    del sys.path[:4]


def pin(value):
    raw = json.dumps(value, sort_keys=True, allow_nan=False, ensure_ascii=False, separators=(",", ":"))
    return sha256(raw.encode()).hexdigest()


def stat_files(project):
    result = {}
    for name, raw in project_files(project).items():
        meta = (project / name).stat()
        result[name] = dict(id=meta.st_ino, time=meta.st_mtime_ns, digest=sha256(raw).hexdigest())
    return result


def rejected(action):
    try:
        action()
    except ValueError as error:
        ensure(str(error).strip(), "missing refusal reason")
        return str(error)
    raise AssertionError("unsafe operation accepted")


def _child(log, function, args):
    try:
        write(log, dict(pid=os.getpid(), value=function(*args)))
    except BaseException:
        write(log.with_suffix(".error.json"), dict(pid=os.getpid(), error=traceback.format_exc()))
        raise


def spawn(log, function, *args, exit_code=0):
    child = multiprocessing.get_context("spawn").Process(target=_child, args=(log, function, args))
    child.start()
    child.join(60)
    if child.is_alive():
        child.terminate()
        child.join()
        raise TimeoutError(f"timed out: {log}")
    ensure(child.pid != os.getpid() and child.exitcode == exit_code, f"child exit {child.exitcode}: {log}")
    if exit_code:
        return child.pid
    record = replay.decode(log.read_bytes())
    ensure(record["pid"] == child.pid, "wrong producer")
    return record["value"]


def replace_copy(path, scratch, raw):
    # Same bytes and timestamp with a new file identity must still invalidate approval.
    stat = path.stat()
    with scratch.open("xb") as stream:
        stream.write(raw)
    os.utime(scratch, ns=(stat.st_atime_ns, stat.st_mtime_ns))
    os.replace(scratch, path)


def competing_edit(project, action, payload=None):
    scene = project / SCENE
    types = project / "types.json"
    dependency = project / "assets/card.json"
    scratch = project.parent / "writer.tmp"
    if action in ("swap-scene", "swap-dependency"):
        path = scene if action == "swap-scene" else dependency
        replace_copy(path, scratch, path.read_bytes())
    elif action == "publish-copy":
        replace_copy(scene, scratch, payload)
    elif action == "touch":
        stat = scene.stat()
        os.utime(scene, ns=(stat.st_atime_ns, stat.st_mtime_ns + 2_000_000_000))
    elif action == "rewrite":
        stat = scene.stat()
        scene.write_bytes(scene.read_bytes())
        os.utime(scene, ns=(stat.st_atime_ns, stat.st_mtime_ns))
    elif action == "delete-field":
        document = replay.decode(types.read_bytes())
        sprite = next(t for t in document["types"] if t["guid"] == ADDRESS["typeGuid"])
        ensure([f["name"] for f in sprite["fields"]] == [ADDRESS["field"]], "missing Sprite.opacity")
        sprite["fields"] = []
        types.write_text(json.dumps(document, separators=(",", ":")), encoding="utf-8")
    elif action == "move-reference":
        stat = dependency.stat()
        dependency.write_bytes(dependency.read_bytes().replace(b'"4"', b'"5"'))
        os.utime(dependency, ns=(stat.st_atime_ns, stat.st_mtime_ns))
    elif action == "half-scene":
        scene.write_bytes(scene.read_bytes()[:80])
    elif action == "remove-dependency":
        dependency.unlink()
    elif action == "add-file":
        write(project / "assets/added.json", {"other": True})
    elif action == "add-dir":
        (project / "assets/extra").mkdir()
    elif action == "change-scene":
        scene.write_bytes(scene.read_bytes().replace(b"RightCard", b"OtherCard"))
    else:
        raise AssertionError(action)
    return stat_files(project)


def probe_locks(project, names, payload):
    # Try both in-place open and atomic replacement while the other process is paused.
    operation = payload.parent.name
    active = merge.query(project, payload.parent.parent, operation)
    ensure(active == dict(operation=operation, state="unknown"), "premature result during commit")
    errors = dict(during=active)
    for name in names:
        try:
            with (project / name).open("r+b"):
                raise AssertionError(f"unlocked dependency {name}")
        except OSError as error:
            ensure(isinstance(error, PermissionError) or error.winerror == 6800, str(error))
            errors[name] = dict(errno=error.errno, winerror=error.winerror)
    for key, path in (("replace", project / SCENE), ("payload", payload)):
        scratch = project.parent / f"{key}.tmp"
        scratch.write_bytes(b"unexpected writer")
        try:
            os.replace(scratch, path)
        except OSError as error:
            ensure(error.winerror in (5, 32, 6800), str(error))
            errors[key] = error.winerror
        ensure(key in errors, "replacement permitted while locked")
    return errors


@dataclass
class Source:
    views: Path
    original: dict
    candidate: dict
    proofs: dict
    report: dict

    def case(self, name, *, register=True):
        folder = self.views.parent / name
        folder.mkdir()
        project, journal = folder / "project", folder / "journal"
        project.mkdir()
        journal.mkdir()
        for key, raw in self.original.items():
            path = project / key
            path.parent.mkdir(exist_ok=True)
            with path.open("xb") as stream:
                stream.write(raw)
        if register:
            merge.register_test_copy(project, journal)
        return Case(self, project, journal)


@dataclass
class Case:
    source: Source
    project: Path
    journal: Path

    @property
    def folder(self):
        return self.project.parent

    @contextmanager
    def stage(self):
        live = Recorded(self.source.views / "a", self.source.proofs["a"])

        @contextmanager
        def preview(files):
            ensure(files == self.source.candidate, "unexpected candidate")
            yield Recorded(self.source.views / "b", self.source.proofs["b"])

        request = deepcopy(self.source.report["request"])
        with merge.stage(self.project, self.journal, live, live.observe(), request, preview) as pending:
            review = pending.review
            ensure(review["operation"] == pin({k: v for k, v in review.items() if k != "operation"}),
                   "incorrect operation binding")
            expected = {SCENE: sha256(self.source.candidate[SCENE]).hexdigest()}
            ensure(review["writeSet"] == expected and pin(review["proposal"]) == pin(self.source.report),
                   "unreviewed edit or scope")
            ensure(review["versions"] == disk.capture(self.project)[1], "unreviewed read versions")
            write(self.folder / "review.json", review)
            yield pending, deepcopy(review), live

    def approve(self, review):
        saved = replay.decode((self.folder / "review.json").read_bytes())
        ensure(pin(saved) == pin(review), "approval received another proposal")
        return merge.approval(review, actor="RFEDIT-03 fixture reviewer")

    def query(self, review, state):
        before = stat_files(self.project)
        journal = fingerprint(self.journal)
        command = [sys.executable, "-B", "-X", "utf8", str(ROOT / "tools/qa_cli/merge_override.py"),
                   "--project", str(self.project), "--journal", str(self.journal),
                   "--operation", review["operation"]]
        if sys.flags.optimize:
            command.insert(1, "-O")
        raw = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=60)
        write(self.folder / "query.json", dict(argv=command, code=raw.returncode,
                                             out=raw.stdout.decode(), err=raw.stderr.decode()))
        ensure(raw.returncode == 0, f"query failed: {self.folder}")
        receipt = replay.decode(raw.stdout)
        ensure(receipt["operation"] == review["operation"] and receipt["state"] == state,
               f"unexpected recovery state: {self.folder}")
        again = merge.query(self.project, self.journal, review["operation"])
        ensure(pin(again) == pin(receipt) and before == stat_files(self.project), "query changed project or receipt")
        ensure(fingerprint(self.journal) == journal, "query rewrote the journal")
        return receipt


def authorization_cases(source):
    refused = {}
    unregistered = source.case("unregistered", register=False)
    before = stat_files(unregistered.project)

    def unauthorized():
        with unregistered.stage():
            raise AssertionError("unregistered project accepted")

    refused["unregistered"] = rejected(unauthorized)
    ensure(before == stat_files(unregistered.project), "unregistered project changed")

    for name in ("missing", "empty", "boolean", "preview-only", "empty-actor", "wrong-action", "wrong-operation",
                 "wrong-review", "more-rights", "swap-frame", "other-field", "extend-writes",
                 "changed-version", "changed-old-value", "host-closed", "changed-policy"):
        case = source.case(name)
        before = stat_files(case.project)
        with case.stage() as (pending, review, live):
            def invalid(current):
                ticket = case.approve(current)
                if name == "empty":
                    return None
                if name == "boolean":
                    return True
                if name == "preview-only":
                    return current["proposal"]
                if name == "empty-actor":
                    return dict(ticket, actor=" ")
                if name == "wrong-action":
                    return dict(ticket, action="build")
                if name == "wrong-operation":
                    return dict(ticket, operation="1" * 64)
                if name == "wrong-review":
                    return dict(ticket, reviewPin="1" * 64)
                if name == "more-rights":
                    return dict(ticket, release=True)
                if name == "host-closed":
                    live.fail = "before"
                    return ticket
                if name == "changed-policy":
                    live.policy["write"] = .75
                    return ticket
                # Generate a complete approval, but for a different review.
                other = deepcopy(current)
                request = other["proposal"]["request"]
                if name == "swap-frame":
                    request["base"]["frame"] += 1
                elif name == "other-field":
                    request["target"]["placements"] = ["16", "4"]
                elif name == "extend-writes":
                    other["writeSet"]["types.json"] = "2" * 64
                elif name == "changed-version":
                    other["versions"] = {}
                elif name == "changed-old-value":
                    request["expected"]["effective"] = .75
                else:
                    raise AssertionError(name)
                del other["operation"]
                other["operation"] = pin(other)
                return merge.approval(other, actor=ticket["actor"])

            refuse = pending.apply if name == "missing" else lambda: pending.apply(approve=invalid)
            refused[name] = rejected(refuse)
            rejected(lambda: pending.apply(approve=case.approve))
        ensure(stat_files(case.project) == before, f"{name} changed project")
        ensure(merge.query(case.project, case.journal, review["operation"])["state"] == "missing",
               f"{name} wrote an intent")
    return refused


def conflicts(source):
    refused = {}
    actions = ("swap-scene", "swap-dependency", "touch", "rewrite", "delete-field", "move-reference",
               "half-scene", "remove-dependency", "add-file", "change-scene")
    for name in actions:
        case = source.case(name)
        first = stat_files(case.project)
        write(case.folder / "before.json", first)
        with case.stage() as (pending, review, _):
            def allow(current):
                ticket = case.approve(current)
                spawn(case.folder / "writer.json", competing_edit, case.project, name)
                return ticket

            refused[name] = rejected(lambda: pending.apply(approve=allow))
        writer = replay.decode((case.folder / "writer.json").read_bytes())["value"]
        ensure(writer == stat_files(case.project), f"lost new edit: {name}")
        ensure((first == writer) == (name == "rewrite"), f"wrong change: {name}")
        if name == "rewrite":
            versions = disk.capture(case.project)[1]
            ensure(versions["files"][SCENE]["usn"] != review["versions"]["files"][SCENE]["usn"],
                   "missed in-place write")
            write(case.folder / "versions.json", versions)
        if name in ("swap-scene", "swap-dependency", "touch", "move-reference"):
            target = SCENE if name in ("swap-scene", "touch") else "assets/card.json"
            key = {"touch": "time", "move-reference": "digest"}.get(name, "id")
            expected = deepcopy(first)
            expected[target][key] = writer[target][key]
            ensure(expected == writer, f"{name} varied more than {key}")
        ensure(merge.query(case.project, case.journal, review["operation"])["state"] == "missing",
               f"{name} conflict journaled as an attempt")
    # Race the last live check *after* the first version check and before locking.
    case = source.case("late-swap")
    with case.stage() as (pending, review, live):
        original = live.recheck

        def race(proof):
            live.recheck = original
            spawn(case.folder / "writer.json", competing_edit, case.project, "swap-dependency")
            return original(proof)

        live.recheck = race
        refused["late-swap"] = rejected(lambda: pending.apply(approve=case.approve))
    writer = replay.decode((case.folder / "writer.json").read_bytes())["value"]
    ensure(writer == stat_files(case.project) and project_files(case.project) == source.original,
           "late same-content replacement was lost")
    ensure(merge.query(case.project, case.journal, review["operation"])["state"] == "missing",
           "late conflict created a commit intent")

    for action in ("add-file", "add-dir"):
        label = action + "-under-lock"
        case = source.case(label)

        def add(stage):
            ensure(stage == "intent", "committed after inventory changed")
            spawn(case.folder / "writer.json", competing_edit, case.project, action)

        with case.stage() as (pending, review, _), patch.object(disk, "_checkpoint", add):
            refused[label] = rejected(lambda: pending.apply(approve=case.approve))
        writer = replay.decode((case.folder / "writer.json").read_bytes())["value"]
        ensure(writer == stat_files(case.project) and project_files(case.project)[SCENE] == source.original[SCENE],
               "concurrent inventory change overwritten")
        if action == "add-dir":
            ensure((case.project / "assets/extra").is_dir(), "new directory removed")
        case.query(review, "unknown" if action == "add-file" else "not_committed")
    return refused


def committed(source):
    case = source.case("locked")
    initial = stat_files(case.project)
    checkpoints = []

    def contention(stage):
        checkpoints.append(stage)
        if stage == "intent":
            payload = case.journal / review["operation"] / "payload"
            spawn(case.folder / "contender.json", probe_locks, case.project, sorted(initial), payload)

    with case.stage() as (pending, review, _), patch.object(disk, "_checkpoint", contention):
        result = pending.apply(approve=case.approve)
        after = stat_files(case.project)
        ensure(result["state"] == "committed" and project_files(case.project) == source.candidate,
               "committed tree differs from approved bytes")
        expected = dict(initial)
        expected[SCENE] = after[SCENE]
        ensure(initial[SCENE]["id"] != after[SCENE]["id"] and expected == after,
               "not a single-file replacement")
        repeat = pending.apply()
        ensure(pin(repeat) == pin(result) and stat_files(case.project) == after, "duplicate submission")
    rejected(lambda: pending.apply(approve=case.approve))
    ensure(checkpoints == ["intent", "replaced", "committed"], "wrong transaction order")
    receipt = case.query(review, "committed")
    ensure(pin(result) == pin(receipt) and receipt["record"]["review"] == review and
           receipt["record"]["approval"] == case.approve(review), "journal lost its authorization")
    return dict(operation=review["operation"], steps=checkpoints, receipt=pin(receipt),
                locked=len(initial), duplicate="same-receipt")


def terminate(case, point):
    def leave(stage):
        if stage == point:
            write(case.folder / "exit.json", dict(pid=os.getpid(), point=stage))
            os._exit(73)  # Kill only this disposable commit worker, without finally blocks.

    with case.stage() as (pending, _, _), patch.object(disk, "_checkpoint", leave):
        pending.apply(approve=case.approve)
    raise AssertionError(f"missed checkpoint {point}")


def expired_under_lock(source):
    case = source.case("expired-under-lock")
    initial = stat_files(case.project)
    steps = []
    with case.stage() as (pending, review, live):
        def expire(stage):
            steps.append(stage)
            live.fail = "before"

        with patch.object(disk, "_checkpoint", expire):
            refusal = rejected(lambda: pending.apply(approve=case.approve))
            ensure(steps == ["intent"] and "closed host" in refusal, "live check missed under lock")
            repeat = pending.apply()
    ensure(initial == stat_files(case.project), "expired display caused a write")
    ensure(case.query(review, "not_committed") == repeat, "lost rollback state")
    return refusal


def recovery(source):
    states = {}
    for stage, external, wanted in (("intent", None, "not_committed"), ("replaced", None, "committed"),
                                    ("committed", None, "committed"), ("replaced", "change-scene", "unknown"),
                                    ("intent", "publish-copy", "unknown"), ("replaced", "swap-scene", "unknown"),
                                    ("committed", "change-scene", "committed")):
        name = "exit-" + stage + ("-" + external if external else "")
        case = source.case(name)
        initial = stat_files(case.project)
        pid = spawn(case.folder / "worker.json", terminate, case, stage, exit_code=73)
        exit_record = replay.decode((case.folder / "exit.json").read_bytes())
        ensure(exit_record == dict(pid=pid, point=stage), "wrong crash boundary")
        current = project_files(case.project)
        ensure(current == (source.original if stage == "intent" else source.candidate), "unexpected crash state")
        if stage == "intent":
            ensure(initial == stat_files(case.project), "changed source before replacement")
        if external:
            previous = stat_files(case.project)
            altered = spawn(case.folder / "writer.json", competing_edit, case.project, external,
                            source.candidate[SCENE])
            ensure(previous != altered == stat_files(case.project), "intervening change missed")
            if external == "change-scene":
                ensure(current != project_files(case.project), "competing edit missed")
            else:
                ensure(source.candidate == project_files(case.project) and altered[SCENE]["id"]
                       != previous[SCENE]["id"], "expected identical B bytes with independent identity")
        review = replay.decode((case.folder / "review.json").read_bytes())
        receipt = case.query(review, wanted)
        if wanted != "unknown":
            ensure(receipt["recovered"] is (stage != "committed"), "wrong recovery source")
        states[name] = dict(state=receipt["state"], operation=review["operation"], receipt=pin(receipt))
    return states


def exercise(source):
    original = fingerprint(source.views)
    try:
        success = committed(source)
        refused = authorization_cases(source)
        refused["expired-under-lock"] = expired_under_lock(source)
        races = conflicts(source)
        states = recovery(source)
        return dict(committed=success, authorization=refused, conflicts=races, restarted=states)
    finally:
        ensure(fingerprint(source.views) == original, "modified preview inputs")
