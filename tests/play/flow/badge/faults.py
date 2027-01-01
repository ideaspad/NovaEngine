"""Check badge reconciliation at persisted record boundaries. This does not kill any process."""
from pathlib import Path
import json
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
try:
    from replay import dump, encode, KINDS, read_twice, require, sha, snapshot, stage, verify
finally:
    del sys.path[0]


def exercise(check, profile, dotnet):
    work = check / profile
    clear = snapshot(work / "cases/five")
    full = snapshot(work / "cases/six")
    request = json.loads(full["ledger"])["data"]["requests"][0]["requestId"]
    ticket = verify(full, request)
    pending = dict(ticket, state="pending")
    before_send = dict(clear, credential=encode("credential", pending))
    before_settle = dict(before_send, ledger=encode("ledger", dict(balance=0, requests=[pending])))
    before_save = dict(before_send, ledger=full["ledger"])
    before_confirm = dict(before_save, progress=full["progress"])
    cases = {
        "before-claim": (clear, clear),
        "before-send": (before_send, clear),
        "before-settle": (before_settle, full),
        "before-save": (before_save, full),
        "before-confirm": (before_confirm, full),
        "after-confirm": (full, full),
        "rollback-progress": (dict(full, progress=clear["progress"]), full),
        "rollback-credential": (dict(full, credential=clear["credential"]), full),
        "rollback-clients": (dict(clear, ledger=full["ledger"]), full),
        "rollback-ledger": (dict(full, ledger=clear["ledger"]), None),
        "malformed": (dict(full, progress=b"{"), None),
        "missing-ledger": ({k: v for k, v in full.items() if k != "ledger"}, None),
        "wrong-app": (dict(full, credential=encode("credential", ticket, "other")), None),
        "invalid-progress": (dict(full, progress=encode("progress", pending)), None),
        "wrong-request": (dict(full, progress=encode("progress", dict(ticket, requestId="1" * 32))), None),
        "bad-balance": (dict(full, ledger=encode("ledger", dict(balance=2, requests=[ticket]))), None),
        "double-receipt": (dict(full, ledger=encode("ledger", dict(balance=1, requests=[ticket, ticket]))), None),
        "bad-checksum": (dict(full, ledger=full["ledger"].replace(b'"balance":1', b'"balance":0')), None),
        "same-id-different-gems": (dict(full, credential=encode("credential", dict(ticket, crystals=7))), None),
        "missing-client": ({k: v for k, v in full.items() if k != "progress"}, None),
    }
    outcomes = {}
    for name, (source, expected) in cases.items():
        save = work / "recovery" / name
        stage(save, source)
        first = read_twice(dotnet, check, profile, save)
        actual = {kind: (save / "badge" / rel).read_bytes() for kind, rel in KINDS.items()
                  if (save / "badge" / rel).is_file()}
        require(actual == (expected or source), f"{name}: unexpected file mutation")
        require(first["credited"] is False, f"{name}: replay issued another credit")
        after = None
        if expected is None:
            require(first["status"] == "pending" and first["balance"] < 0, f"{name}: unknown treated as final")
            # Restore only the damaged input on this private copy and query
            # once more. Never reissue a command to repair a stale display.
            for kind, path in KINDS.items():
                if source.get(kind) != full[kind]:
                    dest = save / "badge" / path
                    dest.parent.mkdir(exist_ok=True)
                    dest.write_bytes(full[kind])
            after = read_twice(dotnet, check, profile, save, request)
            require(after["balance"] == 1 and after["credited"] is False and snapshot(save) == full,
                    f"{name}: recovery changed original result")
        elif expected == clear:
            require(first["status"] == "unclaimed" and first["requests"] == 0,
                    f"{name}: undelivered request got credited")
        else:
            require(first["status"] == "claimed" and first["balance"] == 1 and first["requestId"] == request,
                    f"{name}: wrong recovered result")
        outcomes[name] = dict(input={k: sha(v) for k, v in source.items()},
                              actual={k: sha(v) for k, v in actual.items()}, first=first, repaired=after)
    report = work / "recovery.json"
    report.write_bytes(dump(outcomes) + b"\n")
    return dict(recordLayouts=len(cases), repaired=sum(row["repaired"] is not None for row in outcomes.values()),
                pin=sha(report.read_bytes()))
