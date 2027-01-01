"""Check the fault boundaries against an existing CPU capture, with in-memory negative controls."""
from argparse import ArgumentParser
import json
from pathlib import Path
from runpy import run_path
from unittest.mock import patch


JOINT = run_path(str(Path(__file__).with_name("joint.py")))


def challenge(out, pin):
    JOINT["replay"](out, pin)
    report = json.loads((out / "report.json").read_bytes())
    inputs = report["inputs"]
    progress = None if report["schema"] == JOINT["LEGACY"] else "progress"
    parallel = report["schema"] == JOINT["CURRENT"]
    trace = out / "trace"
    original_case = trace / (progress or "")
    original = Path.read_bytes
    count = 0

    def reject(gems, path, reason, change, cut=progress):
        nonlocal count
        folder = trace / (cut or "") / str(gems)
        target = folder / path
        altered = change(json.loads(original(target)))

        def read(file):
            return JOINT["BADGE"]["dump"](altered) if file == target else original(file)

        # Exercise semantic checks past the outer file hashes without modifying evidence.
        with patch.object(Path, "read_bytes", read):
            try:
                JOINT["examine"](folder, inputs, gems, cut, parallel)
            except ValueError as error:
                if reason != str(error):
                    raise
                count += 1
                return
            raise AssertionError(f"unexpected acceptance of {path} for {gems} crystals")

    reject(8, "hold/frame.json", "wrong game entry or recovery", lambda row: dict(row, confirmed=True))
    reject(8, "hold/process.json", "wrong process boundary", lambda row: dict(row, terminated=False, exit=0))
    reject(8, "hold/progress.json", "wrong saved progress",
           lambda _: json.loads((original_case / "8/hold/draft.json").read_bytes()))
    reject(8, "offline/selection.json", "unexpected quarantine or confirmation",
           lambda row: dict(row, Quarantined=[]))
    reject(8, "offline/frame.json", "wrong game entry or recovery", lambda row: dict(row, recovery=None))
    reject(8, "recover/frame.json", "startup did not reconcile the original request",
           lambda row: dict(row, start=dict(row["start"], ledger=None)))
    reject(8, "repeat/process.json", "wrong process boundary", lambda row: dict(row, beginNs=1))
    reject(8, "repeat/ledger.json", "wrong saved ledger",
           lambda row: json.loads(JOINT["encode"]("ledger", dict(row["data"], balance=2))))
    reject(6, "recover/ledger.json", "reused a declined request",
           lambda row: dict(row, data=dict(row["data"], requests=[row["data"]["requests"][0]] * 2)))
    reject(6, "recover/frame.json", "wrong entitlement button", lambda row: dict(row, after=row["before"]))
    reject(6, "repeat/frame.json", "unexpected reward sparks",
           lambda row: dict(row, duplicate=json.loads((original_case / "6/recover/frame.json").read_bytes())["after"]))
    if progress:
        reject(8, "hold/frame.json", "unexpected claim", lambda row: dict(row, after=row["before"]), "before")
        reject(8, "hold/frame.json", "wrong read barrier", lambda row: dict(row, blocked=False), "credential")
        reject(6, "hold/credential.json", "wrong saved credential",
               lambda _: json.loads((trace / "credential/6/hold/draft.json").read_bytes()), "credential")
        reject(6, "hold/ledger.json", "wrong saved ledger",
               lambda _: json.loads((trace / "delivery/6/hold/draft.json").read_bytes()), "delivery")
        reject(8, "hold/process.json", "wrong draft path",
               lambda row: dict(row, draftFile=row["draftFile"].replace("ledger", "client")), "received")
        reject(8, "hold/ledger.json", "wrong saved ledger",
               lambda _: json.loads((trace / "received/8/hold/draft.json").read_bytes()), "received")
        reject(6, "recover/frame.json", "startup did not reconcile the original request",
               lambda row: dict(row, start=dict(row["start"], credential=None)), "received")
        reject(8, "hold/progress.json", "wrong saved progress",
               lambda _: json.loads((trace / "progress/8/hold/progress.json").read_bytes()), "complete")
        reject(6, "hold/frame.json", "wrong entitlement button",
               lambda row: dict(row, after=row["before"]), "complete")
    if parallel:
        reject(8, "hold/failure.json", "wrong replacement failure",
               lambda row: dict(row, error="80070002"), "delivery")
        reject(8, "hold/failure.json", "wrong replacement failure",
               lambda row: dict(row, pid=row["pid"] + 1), "credential")
        reject(6, "hold/failure.json", "wrong replacement failure",
               lambda row: dict(row, atNs=0), "received")
        reject(6, "hold/failure.json", "publication changed during cleanup",
               lambda row: dict(row, published=dict(row["published"], ledger="0" * 64)), "delivery")
        reject(8, "hold/failure.json", "wrong unpublished bytes",
               lambda row: dict(row, drafts=dict(list(row["drafts"].items())[1:])), "credential")
        reject(6, "hold/failure.json", "wrong unpublished bytes",
               lambda row: dict(row, drafts=dict(row["drafts"], extra=next(iter(row["drafts"].values())))))
        reject(8, "hold/failure.json", "wrong unpublished path",
               lambda row: dict(row, drafts={k.replace("ledger", "client"): v
                                             for k, v in row["drafts"].items()}), "received")
        def swap(row):
            first, second = [k for k in row["drafts"] if k.startswith("client/credential.")]
            drafts = row["drafts"]
            drafts[first], drafts[second] = drafts[second], drafts[first]
            return row
        reject(8, "hold/failure.json", "wrong blocked draft", swap, "credential")
        reject(6, "hold/process.json", "unpublished files survived cleanup",
               lambda row: dict(row, remaining=[row["draftFile"]]), "credential")
        reject(8, "offline/process.json", "draft replaced during restart",
               lambda row: dict(row, draftFile="client/progress.json"))
    JOINT["replay"](out, pin)
    return count


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--verify", required=True)
    args = parser.parse_args()
    print(json.dumps(dict(rejected=challenge(args.out.resolve(), args.verify))))
