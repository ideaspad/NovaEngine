"""Local cooperative write reservations. Run inside the checkout being edited."""
import argparse
from contextlib import closing
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
from uuid import uuid4


class Conflict(Exception):
    pass


def checkout(claim):
    # Resolve the calling worktree, shared ledger and (only for a claim) its
    # baseline in one Git process, before taking the SQLite writer lock.
    command = ["git", "rev-parse", "--path-format=absolute", "--show-toplevel", "--git-common-dir"]
    if claim:
        command.extend(["--verify", "HEAD"])
    probe = subprocess.run(command, capture_output=True, encoding="utf-8")
    lines = probe.stdout.splitlines()
    if probe.returncode and claim and len(lines) == 2:
        # Unborn HEAD still prints both paths. Defer rejection so a conflict
        # takes precedence, just as it did when HEAD was queried after check().
        baseline = None
    else:
        if probe.stderr:
            sys.stderr.write(probe.stderr)
        probe.check_returncode()
        if len(lines) != (3 if claim else 2):
            raise ValueError("unexpected git rev-parse output")
        baseline = lines[2] if claim else None
    return Path(lines[0]).resolve(), Path(lines[1]), baseline


def identifier(value):
    if not value or value != value.strip() or any(ord(c) < 32 for c in value):
        raise ValueError("expected a non-empty identifier without surrounding whitespace")
    return value


def canonical(root, name):
    """Use component boundaries, even when a missing directory has no trailing slash."""
    name = identifier(name).replace("\\", "/").removesuffix("/")
    parts = name.split("/")
    if (any(not part or part in (".", "..") or part.endswith((" ", "."))
            or part.casefold() == ".git" for part in parts)
            or any(c in name for c in ':*?"<>|')):
        raise ValueError(f"expected a repository-relative literal path: {name!r}")
    target = (root / name).resolve()
    relative = target.relative_to(root)
    if not relative.parts or relative.parts[0].casefold() == ".git":
        raise ValueError("invalid reservation target")
    return relative.as_posix().casefold()


def legacy(root):
    """Conservatively preserve existing rendering assignments until reconciled."""
    ledger = root / "specs/rendering-work.md"
    found = []
    rows_seen = 0
    for line in ledger.read_text(encoding="utf-8-sig").splitlines():
        fields = [s.strip() for s in line.split("|")]
        if len(fields) < 2 or not fields[1].strip("`").startswith("R-"):
            continue
        rows_seen += 1
        if len(fields) < 9:
            raise ValueError("unrecognized reservation row in rendering-work.md")
        state = re.match(r"(?:Active|Review|Blocked|Done|Released)(?=$|[\s(（])", fields[7])
        if not state:
            raise ValueError(f"unknown reservation state: {fields[1]}")
        if state[0] in ("Done", "Released"):
            continue
        # Ignore bare filenames mentioned in exclusion notes. A directory in a
        # split-source note is intentionally conservative until manual handoff.
        paths = [canonical(root, p) for p in re.findall(r"`([^`]+)`", fields[5]) if "/" in p]
        if not paths:
            raise ValueError(f"missing reservation paths: {fields[1]}")
        found.append(dict(task=fields[1].strip("`"), owner=fields[3].strip("`"),
                          state=state[0], paths=paths, resources=[], source="rendering-work.md"))
    if not rows_seen:
        raise ValueError("cannot identify rendering-work.md reservations")
    # The integration writer is listed outside the assignment table.
    found.append(dict(task="rendering-integrator", owner="integrator", state="Review",
                      paths=["specs/rendering-work.md", "docs/handoff.md", "changelog.md",
                             "docs/engineering/production_readiness.md"],
                      resources=[], source="rendering-work.md"))
    return found


def overlaps(a, b):
    return (a + "/").startswith(b + "/") or (b + "/").startswith(a + "/")


def check(request, held):
    for other in held:
        paths = [p for p in request["paths"] if any(overlaps(p, q) for q in other["paths"])]
        resources = set(request["resources"]).intersection(other["resources"])
        if paths or resources or request["task"].casefold() == other["task"].casefold():
            raise Conflict(f"{other['owner']} holds {other['task']} ({other['state']}): "
                           f"{paths or sorted(resources) or 'same task'}")


def execute(db, root, args, baseline):
    # A single database in the common Git directory covers all linked worktrees.
    # The read/check/append is one transaction, including multi-path reservations.
    db.execute("BEGIN IMMEDIATE")
    db.execute("CREATE TABLE IF NOT EXISTS events (id INTEGER PRIMARY KEY, task TEXT, entry TEXT)")
    if args.action == "history":
        return [json.loads(row[0]) for row in db.execute("SELECT entry FROM events ORDER BY id")]
    current = {}
    for row in db.execute("SELECT entry FROM events WHERE id IN (SELECT max(id) FROM events GROUP BY task)"):
        record = json.loads(row[0])
        if record["state"] != "Released":
            current[record["task"].casefold()] = record
    if args.action == "list":
        return list(current.values()) + (legacy(root) if args.legacy else [])
    task = identifier(args.task) if args.action != "check" else ""
    key = task.casefold()
    if args.action in ("check", "claim"):
        paths = sorted({canonical(root, path) for path in args.path})
        resources = sorted({identifier(r).casefold() for r in args.resource})
        if not paths and not resources:
            raise ValueError("specify --path or --resource")
        record = dict(task=task, paths=paths, resources=resources, state="Active")
        check(record, [*current.values(), *legacy(root)])
        if args.action == "check":
            return dict(paths=paths, resources=resources, reserved=False)
        if not baseline:
            raise ValueError("cannot verify HEAD for claim")
        record.update(owner=identifier(args.owner), baseline=baseline, checkout=str(root))
    else:
        if key not in current:
            raise Conflict(f"no local reservation for {task}")
        record = current[key]
        if record["owner"] != args.owner:
            raise Conflict(f"owner mismatch, held by {record['owner']}")
        if args.action == "handoff":
            if identifier(args.to) == args.owner:
                raise ValueError("handoff requires a different recipient")
            record["owner"] = args.to
        record["state"] = {"block": "Blocked", "review": "Review", "resume": "Active",
                           "release": "Released", "handoff": "Active"}[args.action]
    record.update(action=args.action, actor=args.owner, note=identifier(args.note) if args.note else "",
                  time=datetime.now(timezone.utc).isoformat())
    db.execute("INSERT INTO events(task,entry) VALUES(?,?)", (key, json.dumps(record)))
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("new-id", help="print an optional owner ID to reuse for this session")
    commands.add_parser("list").add_argument("--legacy", action="store_true")
    commands.add_parser("history")
    for name in ("check", "claim", "review", "block", "resume", "handoff", "release"):
        command = commands.add_parser(name)
        if name != "check":
            command.add_argument("task")
            command.add_argument("--owner", required=True, type=identifier,
                                 help="stable, case-sensitive participant ID (any provider)")
            command.add_argument("--note", required=name != "claim", type=identifier)
        if name in ("check", "claim"):
            command.add_argument("--path", action="append", default=[])
            command.add_argument("--resource", action="append", default=[])
        if name == "handoff":
            command.add_argument("--to", required=True, type=identifier, help="new owner's ID")
    args = parser.parse_args()
    if args.action == "new-id":
        print(uuid4())
        return 0
    try:
        root, common, baseline = checkout(args.action == "claim")
        with closing(sqlite3.connect(common / "nova-claims.sqlite3", timeout=10)) as db, db:
            result = execute(db, root, args, baseline)
        # A successful reservation must remain readable on legacy console encodings.
        output = json.dumps(result, ensure_ascii=False, indent=2)
        try:
            print(output)
        except UnicodeEncodeError:
            print(json.dumps(result, ensure_ascii=True, indent=2))
        return 0
    except Conflict as exc:
        print(exc, file=sys.stderr)
        return 1
    except (ValueError, OSError, sqlite3.Error, subprocess.CalledProcessError) as exc:
        print(exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
