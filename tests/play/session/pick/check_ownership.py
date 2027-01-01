"""Cross-check real dual-load identity rows with synthetic CPU hit geometry only."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys


sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools/qa_cli"))
try:
    from agent_pick import select, validate
finally:
    del sys.path[0]


def check(accepted, reason):
    if not accepted:
        raise ValueError(reason)


def probe(record, order):
    check(record["instancesComplete"] is True and record["order"] == order, "wrong instance set")
    check(record["singleInstanceWrite"] == "shared_instance", "single-load source edit did not stop")
    rows = record["instances"]
    loads = sorted({row["load"] for row in rows})
    check(len(loads) == 2 and len(rows) == 6 and all(row["alive"] for row in rows), "expected two live loads")
    index = order.index("18")
    point = dict(viewport="synthetic", frame=1, submission=1, point=[index * 100 + 50, 50])
    obs = dict(instancesComplete=True, instances=rows, frames=[])
    check(select(obs, point)["reasons"] == ["unpresented"], "ownership data alone proved a screen hit")
    chosen = []
    for load in loads:
        active = [r for r in rows if r["load"] == load]
        check([r["address"]["placements"] for r in active] == [[k] for k in order], "order changed")
        # Three non-overlapping cells isolate identity and sharing from the actual game renderer.
        draws = [dict(instance=row["id"], objectGeneration=row["objectGeneration"], opacity=1,
                      input="target", clips=[], rect=[0, 0, 100, 100], transform=[1, 0, 0, 1, 100 * i, 0])
                 for i, row in enumerate(active)]
        obs["frames"] = [dict(viewport="synthetic", frame=1, submission=1, submitted=True,
                              presented=True, bounds=[0, 0, 300, 100], draws=draws)]
        validate(obs)
        ambiguous = select(obs, point)
        check(ambiguous["status"] == "refused" and ambiguous["reasons"] == ["shared_source"]
              and sorted(ambiguous["shared"]) == sorted(record["affected"]), "shared binding lost")
        target = active[index]
        explicit = dict(point, instance=target["id"], address=target["address"])
        bound = select(obs, explicit)
        check(bound["status"] == "selected" and bound["selected"] == target and not bound["writesAuthorized"]
              and bound["shared"] == ambiguous["shared"], "instance selection widened authority")
        check(target["runtime"] == 80 and [x["value"] for x in target["layers"]] == [15, 40, 80],
              "source or runtime layers changed")
        wrong = select(obs, dict(explicit, point=[(2 - index) * 100 + 50, 50]))
        check(wrong["status"] == "refused" and "instance_mismatch" in wrong["reasons"], "used array position")
        chosen.append(dict(load=load, object=target["object"], generation=target["objectGeneration"]))
    return dict(placement="18", arrayIndex=index, selected=chosen, sharedCount=len(ambiguous["shared"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--receipt", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    raw = args.receipt.read_bytes()
    check(sha256(raw).hexdigest() == args.pin, "ownership receipt changed")
    cases = json.loads(raw)["preview"]
    print(json.dumps(dict(inputSha256=args.pin, evidence="managed identities and synthetic CPU geometry",
                          devicePresentationVerified=False,
                          original=probe(cases["original"], ["16", "17", "18"]),
                          sorted=probe(cases["sorted"], ["18", "16", "17"])), sort_keys=True))


if __name__ == "__main__":
    main()
