"""Inspect or edit one declared, offline Nova project copy.

inspect --project DIR [--request FILE]     List assets, resolve a field or query a receipt.
plan    --project DIR --request FILE       Preview a request, including its inverse.
commit  --project DIR --request FILE --approve DIGEST

Use the exact request and plan.digest from a dry run. Save undo as a new
request and repeat plan and commit for a separately approved inverse.
Requests are UTF-8 JSON objects. Use --request - to read standard input.
Use op=inspect with address, or binding and state. Edit operations are
add, remove, reorder, set, restore, split and undo. Query a commit using
op=status and operation=the approved digest. Only retry not_committed
with --retry-of in a fresh plan and a separately approved commit.
"""
import argparse
from dataclasses import replace
from hashlib import sha256
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / "binding_generator")]
from nova_baker import edit_transaction as tx, placement_edit, scene_edits, state_edit
from nova_baker.asset_impact import analyze_source
from nova_baker.ref_delivery import HISTORY, PROJECT
from nova_baker.registry import MAX_FILE_BYTES
from nova_baker.source_json import parse


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise tx.TransactionError("invalid_arguments", message)


class _Once(argparse.Action):
    def __call__(self, parser, args, value, option_string=None):
        if getattr(args, self.dest) is not None:
            parser.error("duplicate argument " + option_string)
        setattr(args, self.dest, value)


def _arguments(argv):
    parser = _Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                     allow_abbrev=False)
    parser.add_argument("command", choices=["inspect", "plan", "dry-run", "commit"])
    parser.add_argument("--project", required=True, action=_Once)
    parser.add_argument("--request", action=_Once)
    parser.add_argument("--approve", action=_Once, help="exact plan.digest for commit only")
    parser.add_argument("--retry-of", action=_Once, help="digest of a confirmed uncommitted attempt")
    parser.add_argument("--if-snapshot", action=_Once, help="require the inspected project revision")
    args = parser.parse_args(argv)
    if not args.project.strip():
        parser.error("--project requires one project directory")
    args.project = Path(args.project)
    if args.command == "inspect" and (args.retry_of is not None or args.if_snapshot is not None):
        parser.error("--retry-of and --if-snapshot require an edit")
    if args.command != "inspect" and not args.request:
        parser.error("--request is required for edits")
    if args.command == "commit":
        if not re.fullmatch("[0-9a-f]{64}", args.approve or ""):
            raise tx.TransactionError("approval_required", "--approve")
    elif args.approve is not None:
        parser.error("--approve is only valid for commit")
    return args


def _read(name):
    if name is None:
        return parse(b'{"op":"inspect"}')
    if name == "-":
        return parse(sys.stdin.buffer.read(MAX_FILE_BYTES + 1))
    with Path(name).open("rb") as src:
        return parse(src.read(MAX_FILE_BYTES + 1))


def _keys(data, required, optional=()):
    if type(data) is not dict:
        raise tx.TransactionError("invalid_request")
    missing = set(required) - data.keys()
    extra = data.keys() - set(required) - set(optional)
    if missing or extra:
        raise tx.TransactionError("missing_key" if missing else "unknown_key", min(missing or extra))


def _index(snapshot):
    graph = tx.graph(snapshot)
    files = snapshot.files
    config = parse(files[PROJECT]).value
    catalog = json.loads(files[config["declarations"]["path"]])
    assets = []
    for guid, path in sorted(graph.identities.paths.items()):
        if path.endswith(".meta"):
            metadata = parse(files[path]).value
            slices = metadata.get("import", {}).get("slices", [])
            assets.append(dict(guid=guid, key=metadata.get("key"), type="Texture", path=path,
                               image=path.removesuffix(".meta"),
                               entries=[dict(kind="slice", **row) for row in slices]))
            continue
        asset = graph.assets[guid]
        entries = []
        for local, entry in asset.entries.items():
            row = asset.at(entry.path)
            info = {k: row[k] for k in ("name", "type", "prefab") if k in row}
            if "prefab" in row:
                info["targetGuid"] = graph.targets[guid, entry.path + ("prefab",)]
            entries.append(dict(localId=local, kind=entry.kind, parentId=entry.parent, **info))
        value = asset.document.value
        assets.append(dict(guid=guid, key=value.get("key"), type=value["type"], path=path, entries=entries))
    return dict(namespace=config["namespace"], groups=config["groups"], assets=assets,
                declarations=config["declarations"], types=catalog["types"],
                readSet={k: v["sha256"] for k, v in snapshot.versions["files"].items()})


def _target(data):
    if "binding" not in data:
        address = data["address"]
        _keys(address, ("rootGuid", "placements", "node", "component", "typeGuid", "stableId", "field"))
        return (address,)
    binding = data["binding"]
    _keys(binding, ("scene", "prefab", "prefab_guid", "node", "component", "type_guid",
                    "selector", "selector_id", "field", "field_id"), ("fallback",))
    if any(type(v) is not str for k, v in binding.items() if k != "fallback"):
        raise tx.TransactionError("invalid_binding", "binding")
    return state_edit.StateBinding(**binding), data["state"]


def _inspect(snapshot, data):
    if data.keys() == {"op"}:
        return _index(snapshot)
    if "binding" in data:
        _keys(data, ("op", "binding", "state"))
        return state_edit.inspect_state(snapshot, *_target(data))
    _keys(data, ("op", "address"))
    address, = _target(data)
    return dict(address=address, source=analyze_source(snapshot.files, address))


def _field(snapshot, request):
    data = request.value
    op = data["op"]
    target = ("binding", "state") if "binding" in data or op == "split" else ("address",)
    required = ("op", "expected", *target)
    _keys(data, required + ("value",) if op == "set" else required)
    args = _target(data)
    api = state_edit if "binding" in data else placement_edit
    if op == "set":
        raw = request.raw[slice(*request.spans["value",])]
        plan = api.plan_value(snapshot, *args, expected=data["expected"], raw_value=raw)
    elif op == "split":
        plan = api.plan_split(snapshot, *args, expected=data["expected"])
    else:
        plan = api.plan_restore(snapshot, *args, expected=data["expected"])

    def summary(address, facts):
        return dict(address=address, authoredText=facts["authoredText"], runtime=facts["runtime"],
                    layer=facts["layer"], file=facts["file"], path=facts["path"],
                    overrideExists=facts["override"]["supplied"], references=facts["references"])

    if "binding" in data:
        current = state_edit.inspect_state(snapshot, *args)
        address = current["address"]
        details = dict(state=data["state"], before=summary(address, current["source"]))
        if op == "split":
            local = parse(plan.updates[HISTORY]).value["events"][-1]["localId"]
            address = args[0].address(local)
    else:
        address, = args
        details = dict(before=summary(address, analyze_source(snapshot.files, address)))
    details["after"] = summary(address, analyze_source(snapshot.files | plan.updates, address))
    return plan, details


def _difference(old, new):
    """Single exact replacement. Offsets refer to UTF-8 bytes at code point boundaries."""
    start = 0
    limit = min(len(old), len(new))
    while start < limit and old[start] == new[start]:
        start += 1
    while 0 < start < len(old) and old[start] & 0xC0 == 0x80:
        start -= 1
    left, right = len(old), len(new)
    while min(left, right) > start and old[left - 1] == new[right - 1]:
        left, right = left - 1, right - 1
    while left < len(old) and old[left] & 0xC0 == 0x80:
        left, right = left + 1, right + 1
    return (dict(start=start, end=left, replacement=new[start:right].decode("utf-8")),
            dict(start=start, end=right, replacement=old[start:left].decode("utf-8")))


def _undo(snapshot, data):
    _keys(data, ("op", "operation", "changes"))
    receipt = _receipt(snapshot.root, data["operation"])
    if receipt["state"] != "committed" or receipt["recovered"] or receipt["after"] != snapshot.digest:
        raise tx.TransactionError("stale", operation=data["operation"])
    changes = data["changes"]
    if type(changes) is not dict or not changes:
        raise tx.TransactionError("invalid_inverse", "changes")
    files, original = snapshot.files, {}
    for name, patch in changes.items():
        _keys(patch, ("start", "end", "replacement"))
        start, end, text = patch["start"], patch["end"], patch["replacement"]
        if (name not in files or type(start) is not int or type(end) is not int
                or not 0 <= start <= end <= len(files[name]) or type(text) is not str):
            raise tx.TransactionError("invalid_inverse", name)
        raw = files[name]
        original[name] = raw[:start] + text.encode("utf-8") + raw[end:]
    # resume verifies the receipt, original file hashes, exact write set and
    # current revision. Never interpret changes as arbitrary writable paths.
    plan = tx.resume(snapshot, data["operation"], original)
    if HISTORY not in plan.updates:
        return tx.undo_plan(plan, snapshot), {}
    event = parse(plan.updates[HISTORY]).value["events"][-1]
    if "addLocal" in event:
        return scene_edits.plan_undo_add(plan, snapshot), {}
    restored, mapping = scene_edits.plan_reinsert(plan, snapshot)
    return restored, dict(remap=mapping)


def _receipt(project, operation):
    if type(operation) is not str or not re.fullmatch("[0-9a-f]{64}", operation):
        raise tx.TransactionError("invalid_operation", "operation")
    return tx.query(project, operation)


def _proposal(snapshot, request):
    data = request.value
    op = data["op"]
    extra = {}
    if op == "add":
        _keys(data, ("op", "scene", "prefab"), ("localId", "parentId"))
        plan = scene_edits.plan_add(snapshot, data["scene"], data["prefab"],
                                    local_id=data.get("localId"), parent_id=data.get("parentId"))
    elif op == "remove":
        _keys(data, ("op", "scene", "localId"))
        plan = scene_edits.plan_remove(snapshot, data["scene"], data["localId"])
    elif op == "reorder":
        _keys(data, ("op", "scene", "order"), ("parentId",))
        plan = scene_edits.plan_reorder(snapshot, data["scene"], data["order"],
                                        parent_id=data.get("parentId"))
    elif op in ("set", "restore", "split"):
        plan, extra = _field(snapshot, request)
    elif op == "undo":
        plan, extra = _undo(snapshot, data)
    else:
        raise tx.TransactionError("invalid_operation", "op")
    if HISTORY in plan.updates:
        extra["identity"] = parse(plan.updates[HISTORY]).value["events"][-1]
    # Even two requests yielding identical bytes can have different scopes,
    # e.g. changing the addressed source or changing a particular state.
    intent = sha256(plan.action.encode() + b"\0" + request.raw).hexdigest()
    return replace(plan, action=f"offline.{op}:{intent}"), extra


def _execute(args):
    request = _read(args.request)
    data = request.value
    op = data.get("op")
    result = dict(ok=True, command=args.command, op=op, scope="source", dynamicUsers="unknown")
    if args.command == "inspect" and op == "status":
        _keys(data, ("op", "operation"))
        return dict(result, receipt=_receipt(args.project, data["operation"]))
    snapshot = tx.snapshot(args.project)
    result.update(project=str(snapshot.root), snapshot=snapshot.digest)
    if args.command == "inspect":
        if op != "inspect":
            raise tx.TransactionError("invalid_operation", "op")
        return dict(result, **_inspect(snapshot, data))
    if args.if_snapshot is not None and snapshot.digest != args.if_snapshot:
        raise tx.TransactionError("stale", "--if-snapshot")
    if type(op) is not str:
        raise tx.TransactionError("invalid_operation", "op")
    plan, extra = _proposal(snapshot, request)
    if args.retry_of is not None:
        plan = tx.retry(plan, args.retry_of)
    files, changes, inverse = snapshot.files, {}, {}
    for name, raw in plan.updates.items():
        changes[name], inverse[name] = _difference(files[name], raw)
    undo = dict(op="undo", operation=plan.digest, changes=inverse)
    result.update(plan=dict(plan.review, digest=plan.digest, changes=changes, **extra),
                  committed=False, undo=undo)
    if args.command == "commit":
        after = tx.commit(plan, approved=args.approve)
        result.update(committed=True, snapshot=after.digest)
    return result


def main(argv=None):
    try:
        result = _execute(_arguments(argv))
    except (ValueError, OSError, RecursionError, ArithmeticError) as exc:
        info = getattr(exc, "diagnostic", {})
        error = dict(code=getattr(exc, "code", info.get("code", "invalid_input")),
                     message=str(exc), path=getattr(exc, "path", info.get("path", getattr(exc, "filename", None))))
        for key in ("paths", "operation", "offset", "file"):
            if getattr(exc, key, None) is not None:
                error[key] = getattr(exc, key)
        result = dict(ok=False, error=error)
    print(json.dumps(result, ensure_ascii=True, allow_nan=False, separators=(",", ":")))
    return 0 if result["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
