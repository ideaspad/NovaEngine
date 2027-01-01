"""Offline PLVALUE-01 intake. No result, score, or approval is accepted."""

import argparse
import hashlib
import json
import math
import re
import sys
import unicodedata
from datetime import date
from pathlib import Path


ROOT = Path(__file__).resolve().parents[5]
RULES = {
    "baseline": "96b4899bdba65c604021d5a5e2fb576022f90135",
    "criteria_and_cost": "specs/012-game/contracts/pilot.md",
    "paired_trial": "tests/refactor/acceptance/trials/protocol.md",
    "comparison": "reports/architecture-639675f/validation.md#people",
}
BLIND = {"cases": 12, "rounds": 5, "arms": ["base", "plus"], "pairs": 60, "runs": 120}
TEXT = ("team", "release_goal", "project", "gameplay", "independent_reviewer",
        "independence_ref", "hard_requirements", "mature_solution", "agreement_ref")
FLAGS = ("independent_external_author", "unseen_original")
FIELDS = {*TEXT, *FLAGS, "protocol", "kind", "targets", "start", "first_delivery",
          "revisions", "review_date", "hours_per_solution", "blind"}
UNKNOWN = {"未定", "待定", "未知", "待确认", "未提供", "无", "tbd", "todo", "unknown", "none"}
PUBLIC = ("starfall", "starport", "星潮", "星港", "星辉商店", "starlightshop", "plhand", "plround",
          "stardodger", "potionworkshop")


def strict_object(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("duplicate key")
    return obj


def strict_number(text):
    value = float(text)
    if not math.isfinite(value):
        raise ValueError("nonfinite number")
    return value


def decode(raw):
    obj = json.loads(raw.decode("utf-8-sig"), object_pairs_hook=strict_object,
                     parse_float=strict_number, parse_constant=strict_number)
    # JSON escape sequences can contain isolated UTF-16 surrogates.
    json.dumps(obj, ensure_ascii=False).encode("utf-8")
    return obj


def label(value):
    if not isinstance(value, str):
        return ""
    return unicodedata.normalize("NFKC", value).casefold().strip()


def key(value):
    return "".join(c for c in label(value).removeprefix("synthetic/") if c.isalnum())


def issues_for(item):
    if not isinstance(item, dict):
        return ["object_required"]
    issues = []
    synthetic = item.get("kind") == "synthetic"

    def text(name, value):
        token = key(value)
        normalized = label(value)
        if not token or token in UNKNOWN or normalized.removeprefix("synthetic/").strip() == "n/a":
            issues.append(name + ".required")
        elif not synthetic and any(mark in normalized for mark in ("synthetic", "fixture", "自测", "合成样例")):
            issues.append(name + ".not_external")
        elif synthetic and name in {"team", "project", "independence_ref", "agreement_ref"}:
            if not value.startswith("synthetic/"):
                issues.append(name + ".synthetic_label_required")

    if item.keys() - FIELDS:
        issues.append("unexpected_fields")
    if item.get("protocol") != "PLVALUE-01@96b4899":
        issues.append("protocol.mismatch")
    if item.get("kind") not in ("external", "synthetic"):
        issues.append("kind.invalid")
    for field in TEXT:
        text(field, item.get(field))
    for field in FLAGS:
        if item.get(field) is not True:
            issues.append(field + ".required")
    team = key(item.get("team"))
    if team and team not in UNKNOWN and team == key(item.get("independent_reviewer")):
        issues.append("independent_reviewer.same_team")
    project = key(item.get("project"))
    if project in {"circuit", "orbit"} or any(mark in project for mark in PUBLIC):
        issues.append("project.public_handoff")

    targets = item.get("targets")
    if not isinstance(targets, list) or not targets:
        issues.append("targets.required")
    else:
        for i, target in enumerate(targets):
            fields = ("device", "region", "channel", "target_ref")
            if not isinstance(target, dict) or target.keys() != set(fields):
                issues.append(f"targets[{i}].fields")
                continue
            for field in fields:
                text(f"targets[{i}].{field}", target[field])

    hours = item.get("hours_per_solution")
    if type(hours) not in (int, float) or hours <= 0:
        issues.append("hours_per_solution.positive_number_required")
    dates = [("start", item.get("start")), ("first_delivery", item.get("first_delivery"))]
    revisions = item.get("revisions")
    if not isinstance(revisions, list) or len(revisions) != 2:
        issues.append("revisions.two_required")
    else:
        changes = set()
        for i, row in enumerate(revisions):
            if not isinstance(row, dict) or row.keys() != {"change", "due"}:
                issues.append(f"revisions[{i}].fields")
                continue
            text(f"revisions[{i}].change", row["change"])
            change = key(row["change"])
            if change and change not in UNKNOWN and change in changes:
                issues.append("revisions.duplicate")
            changes.add(change)
            dates.append((f"revisions[{i}].due", row["due"]))
    dates.append(("review_date", item.get("review_date")))
    prior = None
    for name, value in dates:
        try:
            current = date.fromisoformat(value)
            if current.isoformat() != value:
                raise ValueError
        except (TypeError, ValueError):
            issues.append(name + ".date_required")
            continue
        if prior and current < prior:
            issues.append(name + ".out_of_order")
        prior = current

    blind = item.get("blind")
    if blind != BLIND or any(type(blind[k]) is not type(v) for k, v in BLIND.items()):
        issues.append("blind.fixed_denominator_required")
    return issues


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def inspect(raw, previous=None, inherited_kind=None):
    kind = None
    try:
        item = decode(raw)
        if isinstance(item, dict) and item.get("kind") in ("synthetic", "external"):
            kind = item["kind"]
        issues = issues_for(item)
    except (ValueError, RecursionError):
        issues = ["invalid_json"]
    if inherited_kind and kind and kind != inherited_kind:
        raise ValueError("mixed history")
    if issues:
        state = "blocked"
    elif kind == "synthetic":
        state = "synthetic_only"
    else:
        state = "pending_independent_review"
    return {"kind": kind or inherited_kind, "state": state, "issues": issues, "input_sha256": digest(raw),
            "previous_report_sha256": previous, "rules": RULES, "planned_blind": BLIND}


def encode(report):
    return (json.dumps(report, sort_keys=True, indent=2) + "\n").encode("ascii")


def link_previous(folder, expected):
    raw = (folder / "report.json").read_bytes()
    if digest(raw) != expected.lower():
        raise ValueError
    old = decode(raw)
    if not isinstance(old, dict) or old.get("kind") not in (None, "external", "synthetic"):
        raise ValueError
    parent = old.get("previous_report_sha256")
    if parent is not None and (not isinstance(parent, str) or not re.fullmatch("[a-f0-9]{64}", parent)):
        raise ValueError
    inherited = old.get("kind") if parent else None
    if raw != encode(inspect((folder / "input.json").read_bytes(), parent, inherited)):
        raise ValueError
    return digest(raw), old["kind"]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check").add_argument("input", type=Path)
    freeze = commands.add_parser("freeze")
    freeze.add_argument("input", type=Path)
    freeze.add_argument("--out", required=True, type=Path)
    freeze.add_argument("--previous", type=Path)
    freeze.add_argument("--previous-sha256", help="independently retained SHA-256 of the previous report.json")
    args = parser.parse_args(argv)
    error = "input_unreadable"
    try:
        raw = args.input.read_bytes()
        if args.command == "check":
            report = inspect(raw)
        else:
            error = "new_external_directory_required"
            out = args.out.resolve()
            if out.is_relative_to(ROOT) or (args.previous and out.is_relative_to(args.previous.resolve())):
                raise ValueError
            error = "previous_invalid_or_kind_changed"
            if (args.previous is None) != (args.previous_sha256 is None):
                raise ValueError
            prior = link_previous(args.previous, args.previous_sha256) if args.previous else (None, None)
            report = inspect(raw, *prior)
            error = "new_external_directory_required"
            out.mkdir(parents=True, exist_ok=False)
            error = "incomplete_snapshot"
            for name, data in (("input.json", raw), ("report.json", encode(report))):
                with (out / name).open("xb") as stream:
                    stream.write(data)
    except (OSError, ValueError, RuntimeError):
        print(json.dumps({"state": "error", "issues": [error]}))
        return 1
    print(encode(report).decode("ascii"), end="")
    return 2 if report["state"] == "blocked" else 0


if __name__ == "__main__":
    sys.exit(main())
