"""Review and apply one live placement proposal to a registered disposable copy.

The project supplies the live display and a separate, trusted approval callback.
Only the in-process stage context can submit. The command line only queries a
previous operation, including after a process exited before returning a receipt.
See tests/refactor/edits/merge.md for authoring and recovery commands.
"""

import argparse
from contextlib import contextmanager
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import sys

_REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(_REPO / "tools" / name) for name in ("qa_cli", "asset_baker", "binding_generator")]
try:
    import preview_override as preview
    from inspect_impact import digest, plain, read_file, revision, same, snapshot
    from nova_baker import windows_commit
    from nova_baker.placement_patch import plan_patch, verify_patch
    from nova_observe import decode, encode, require
finally:
    del sys.path[:3]

capture = windows_commit.capture


def _pin(value):
    text = json.dumps(value, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    return sha256(text.encode()).hexdigest()


def _directories(project, journal):
    roots = []
    for path in (project, journal):
        path = Path(path).absolute()
        require(".." not in path.parts and path.parent != path, "expected a dedicated directory")
        for part in (*reversed(path.parents), path):
            plain(part, True)
        root = path.resolve(strict=True)
        require(not root.is_relative_to(_REPO) and not _REPO.is_relative_to(root), "outside checkout only")
        roots.append(root)
    project, journal = roots
    require(not project.is_relative_to(journal) and not journal.is_relative_to(project)
            and project.stat().st_dev == journal.stat().st_dev, "expected independent same-volume directories")
    return project, journal


def _registration(project, versions):
    identity = {key: versions["project"][key] for key in ("volume", "id", "created")}
    return dict(scope="test-copy", project=str(project), identity=identity)


def register_test_copy(project, journal):
    """Opt a new external fixture in to the test. This alone never authorizes a merge."""
    project, journal = _directories(project, journal)
    require(not any(journal.iterdir()), "expected a fresh journal")
    files, versions = capture(project)
    require(files == snapshot(project), "unexpected source inventory")
    marker = _registration(project, versions)
    with (journal / "test-copy.json").open("xb") as output:
        output.write(encode(marker))
        output.flush()
        os.fsync(output.fileno())
    return marker


def _registered(project, journal, versions=None):
    marker = journal / "test-copy.json"
    require(marker.exists(), "unregistered test copy")
    require(marker.lstat().st_nlink == 1, "linked registration")
    record = decode(read_file(marker, 65536))
    require(record.get("scope") == "test-copy" and record.get("project") == str(project),
            "unregistered test copy")
    if versions is not None:
        require(same(record, _registration(project, versions)), "changed test copy")


def _verified_copy(project, journal, files, versions):
    _registered(project, journal, versions)
    current, actual = capture(project)
    require(current == files and same(actual, versions), "changed source version")


def _candidate(files, report):
    request = report["request"]
    require(report["status"] == "previewed" and report["writesAuthorized"] is False
            and same(request["base"], report["before"])
            and revision(files) == report["before"]["source"]
            and {name: sha256(data).hexdigest() for name, data in files.items()} == request["readSet"],
            "preview is for a different source")
    options = dict(expected=request["expected"], raw_value=json.dumps(request["write"], allow_nan=False).encode())
    target = request["target"]
    candidate, edit = plan_patch(files, target, **options)
    path = edit["file"]
    require(same(report["edit"], edit) and same(verify_patch(files, candidate, target, **options), edit)
            and set(candidate) == set(files) and [k for k in files if files[k] != candidate[k]] == [path]
            and revision(candidate) == report["after"]["source"], "unexpected write scope")
    return path, candidate


def _review(files, versions, report):
    path, candidate = _candidate(files, report)
    review = dict(schema=1, scope="test-copy", action="apply", proposal=report, versions=versions,
                  writeSet={path: sha256(candidate[path]).hexdigest()})
    review["operation"] = _pin(review)
    return review


def approval(review, *, actor):
    """Build the approver's response after independent inspection of the full review."""
    require(type(actor) is str and 0 < len(actor) <= 128 and actor.isprintable() and actor == actor.strip(),
            "expected a named approver")
    require(type(review) is dict and digest(review.get("operation"))
            and review["operation"] == _pin({k: v for k, v in review.items() if k != "operation"}),
            "review was changed")
    return dict(action="approve", operation=review["operation"], actor=actor, reviewPin=_pin(review))


def _validate_grant(review, grant):
    require(type(grant) is dict and same(grant, approval(review, actor=grant.get("actor"))),
            "explicit approval of this review is required")


def _check_receipt(receipt, operation):
    require(receipt["operation"] == operation
            and receipt["state"] in ("committed", "not_committed", "unknown", "missing"),
            "unexpected receipt")
    if receipt["state"] == "committed":
        record = receipt["record"]
        review = record["review"]
        _validate_grant(review, record["approval"])
        path = receipt["path"]
        require(review["operation"] == operation and same(review["versions"], receipt["before"])
                and review["writeSet"] == {path: receipt["after"]["files"][path]["sha256"]},
                "commit evidence mismatch")
    return receipt


def query(project, journal, operation):
    """Read the recorded outcome without acquiring another grant or issuing a write."""
    require(digest(operation), "invalid operation")
    project, journal = _directories(project, journal)
    _registered(project, journal)
    return _check_receipt(windows_commit.query(project, journal, operation), operation)


class _Pending:
    def __init__(self, project, journal, live, proof, files, versions, report):
        self._project, self._journal = project, journal
        self._live, self._proof = live, proof
        self._files = files
        self._review = _review(files, versions, report)
        self._active = True
        self._attempted = False
        self._submitted = False

    @property
    def review(self):
        return deepcopy(self._review)

    def apply(self, *, approve=None):
        """Consume this proposal once, even on refusal. Later submissions are queries."""
        require(self._active, "closed proposal")
        review = self._review
        operation = review["operation"]
        if self._submitted:
            return query(self._project, self._journal, operation)
        require(not self._attempted, "discarded proposal; locate and preview again")
        self._attempted = True
        require(callable(approve), "expected an independent approver")
        offered = self.review
        grant = deepcopy(approve(offered))
        require(same(offered, review), "approval changed the reviewed scope")
        _validate_grant(review, grant)
        project, journal = self._project, self._journal
        files, versions, report = self._files, review["versions"], review["proposal"]
        _verified_copy(project, journal, files, versions)
        path, candidate = _candidate(files, report)

        def recheck():
            # The writer holds the project locks here. The display reads its own A.
            require(self._active, "closed proposal")
            _registered(project, journal, versions)
            _validate_grant(review, grant)
            policy = preview._policy(self._live)
            require(preview._pin(policy) == report["before"]["policyPin"], "changed project policy")
            preview._check_original(self._live, self._proof, report["request"], report["before"], files, policy)

        recheck()
        self._submitted = True
        receipt = windows_commit.commit(project, journal, operation, versions, files, path, candidate[path],
                                        recheck=recheck, record=dict(review=review, approval=grant))
        _check_receipt(receipt, operation)
        if receipt["state"] == "committed":
            actual, after = capture(project)
            require(actual == candidate and same(after, receipt["after"]) and actual == snapshot(project),
                    "commit recorded but disk changed; query before proceeding")
            request = report["request"]
            edit = verify_patch(files, actual, request["target"], expected=request["expected"],
                                raw_value=json.dumps(request["write"], allow_nan=False).encode())
            require(same(edit, report["edit"]), "on-disk edit differs from approved change")
        return receipt


@contextmanager
def stage(project, journal, live, proof, request, preview_context):
    """Capture the project before preview and invalidate the proposal on context exit."""
    project, journal = _directories(project, journal)
    display = Path(live.project).resolve(strict=True)
    require(not display.is_relative_to(project) and not project.is_relative_to(display),
            "keep the original display separate from the write target")
    files, versions = capture(project)
    _registered(project, journal, versions)
    require(files == snapshot(display), "different working copy")
    proof = deepcopy(proof)
    report = preview.propose(live, proof, request, preview_context)
    _verified_copy(project, journal, files, versions)
    pending = _Pending(project, journal, live, proof, files, versions, report)
    try:
        yield pending
    finally:
        pending._active = False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--journal", type=Path, required=True)
    parser.add_argument("--operation", required=True)
    try:
        sys.stdout.buffer.write(encode(query(**vars(parser.parse_args()))))
    except (ValueError, LookupError, OSError, TypeError) as error:
        print(f"cannot verify operation: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
