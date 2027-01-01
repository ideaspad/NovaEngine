"""PLEDIT-02 fixture driver for an isolated, declared Starport project copy."""
import argparse
import json
from pathlib import Path
import sys


REPO = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(REPO / "tools/asset_baker"), str(REPO / "tools/binding_generator")]
from nova_baker import edit_transaction as transaction, state_edit
from nova_baker.placement_patch import PatchError


BUTTON = state_edit.StateBinding(
    scene="c222000000000001", prefab="launch", prefab_guid="c222000000000002",
    node="9", component="11", type_guid="f222000000000001",
    selector="state", selector_id="2", field="width", field_id="1")
CHINESE_GROUND = 1
INHERITED = dict(effective=378, overrideExists=False)
WIDENED = dict(effective=420, overrideExists=True)


def selection(snapshot):
    facts = state_edit.inspect_state(snapshot, BUTTON, CHINESE_GROUND)
    if 2 not in facts["routes"]:
        raise PatchError("missing_independent_button", "state.2")
    return facts


def propose(snapshot, action):
    selection(snapshot)
    if action == "split":
        return state_edit.plan_split(snapshot, BUTTON, CHINESE_GROUND, expected=INHERITED)
    if action == "widen":
        return state_edit.plan_value(snapshot, BUTTON, CHINESE_GROUND, expected=INHERITED, raw_value=b"420")
    if action == "restore":
        return state_edit.plan_restore(snapshot, BUTTON, CHINESE_GROUND, expected=WIDENED)
    raise ValueError("unknown action")


def operate(project, action, *, dry_run=False, approved=None):
    if action != "inspect" and project.resolve().is_relative_to(REPO):
        raise PatchError("isolated_project_required", "project")
    current = transaction.snapshot(project)
    result = dict(ok=True, action=action, before=current.digest, committed=False)
    if action != "inspect":
        plan = propose(current, action)
        result.update(plan=plan.digest, changes=sorted(plan.updates), review=plan.review)
        if not dry_run:
            # This fixture's explicit action authorizes only the fixed test
            # operation above. Product callers supply their own approval.
            current = transaction.commit(plan, approved=plan.digest if approved is None else approved)
            result["committed"] = True
    facts = selection(current)
    return dict(result, digest=current.digest, width=facts["source"]["runtime"], **facts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--action", required=True, choices=("inspect", "split", "widen", "restore"))
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--dry-run", action="store_true", help="print a plan digest without committing")
    group.add_argument("--approved", help="commit only this previously inspected plan digest")
    args = parser.parse_args()
    try:
        report = operate(**vars(args))
    except (ValueError, OSError) as error:
        info = getattr(error, "diagnostic", {})
        report = dict(ok=False, action=args.action, error=dict(
            code=getattr(error, "code", info.get("code", "invalid_project")),
            path=getattr(error, "path", info.get("path")), message=str(error)))
    print(json.dumps(report, ensure_ascii=False, default=str))
    return 0 if report["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
