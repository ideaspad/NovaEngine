"""Replay PLRISK-02 events against their independent input pin and raw packages."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import sys
from uuid import UUID

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "refactor/targets/web"))
import run
from verify import check_frame
from build import digest, identity, require, snapshot

SCRIPTS = ("challenge.js", "capture.py", "evidence.py")
FLAGS = [*run.AUTOMATIC, "--disable-sync", "--disable-component-update", "--no-proxy-server",
         "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1"]
ACTIONS = ("ready first stage no_query error unknown abort quarantined stage hold foreign isolation owner "
           "recovered stage confirm foreign owner stage retain stage pending foreign error revoke owner "
           "recovered source error missing cached "
           "source error wrong cached source repair cached disconnect offline").split()


def script(name):
    # Only these test sources are portable across Git checkout line endings.
    # The event log, browser site and all signed artifacts use actual bytes.
    return (HERE / name).read_bytes().replace(b"\r\n", b"\n")


def script_pins():
    return {name: sha256(script(name)).hexdigest() for name in SCRIPTS}


def match(actual, expected, label):
    # Type checks matter here. A successful IDB request is not a commit and
    # a missing status must not count as a null DOMException.
    require(identity(actual) == identity(expected), label)


def installation(out, events):
    seal = events[2]
    files = snapshot(out / "install/site")
    require(snapshot(out / "install") == seal["files"], "installation changed")
    require(files.pop("files.json") == seal["site"] == identity(files), "site pin")
    host = seal["host"]
    require(identity({k: v for k, v in files.items() if k != "client.json" and not k.startswith("baseline/")})
            == host["host"], "immutable host")
    require(digest(out / "install/Binding.dll") == host["binding"] and files["scores.json"] == host["content"]
            and [v for k, v in files.items() if k.endswith(".wasm")] == [seal["wasm"]]
            and [v for k, v in files.items() if k.startswith("_framework/Binding.") and k.endswith(".dll")]
            == [host["binding"]], "runtime binding")
    require({k: files[k] for k in ("store.js", "boot.js", "worker.js")} ==
            {k: seal["inputs"]["probes/refactor/targets/web/" + k]
             for k in ("store.js", "boot.js", "worker.js")}, "host sources")
    delivered, = [e for e in events if e["action"] == "delivered"]
    extended, = [e for e in events if e["action"] == "extended"]
    packages = snapshot(out / "packages")
    require(packages == extended["files"] and {k: v for k, v in packages.items()
            if not k.startswith("B5/")} == delivered["files"], "packages changed")
    manifests = {}
    for row in (x for x in events if x["action"] == "issued"):
        fields = row["manifest"]
        key = fields["version"]
        require(key in {"A", "B", "B2", "B3", "B4", "Wrong", "B5"} and key not in manifests, "issuer versions")
        path = out / ("install/site/baseline" if key == "A" else "packages/" + key)
        require(snapshot(path) == row["files"] and digest(path / "manifest.json") == identity(fields)
                and digest(path / "Rule.dll") == fields["module"] and (path / "manifest.sig").stat().st_size == 64,
                "rule bytes")
        require(fields["eligibility"] == ("" if key == "A" else digest(path / "Eligibility.dll")), "helper bytes")
        for k, expected in host.items():
            require(fields[k] == ("0" * 64 if key == "Wrong" and k == "binding" else expected), "host contract")
        manifests[key] = fields
    require(list(manifests) == ["A", "B", "B2", "B3", "B4", "Wrong", "B5"] and
            manifests["A"]["module"] != manifests["B"]["module"] and
            all(manifests[k]["module"] == manifests["B"]["module"] and
                manifests[k]["eligibility"] == manifests["B"]["eligibility"] for k in ("B2", "B3", "B4", "B5")),
            "rule identity")
    return seal, manifests


def validate(events, seal, manifests, headless):
    # Do not infer an offline execution from an HTTP failure alone.
    actions = [e["action"] for e in events]
    expected = ["environment", "issued", "sealed", "launched"]
    for event in ACTIONS:
        expected.append("browser")
        if event == "first":
            expected.extend(["issued"] * 5 + ["delivered", "issued", "extended"])
        if event == "source":
            expected.append("response")
        if event == "disconnect":
            expected.extend(["closed", "reopen", "ping"])
    require(actions == expected + ["end"], "issuance, origin or offline order")
    clock = [e["timeNs"] for e in events]
    require(all(type(n) is int and n > 0 for n in clock) and clock == sorted(clock), "event clocks")
    launched = events[3]
    require(launched["headless"] is headless and launched["flags"] == FLAGS + (["--headless=new"] if headless else [])
            and type(launched["port"]) is int and 1024 <= launched["port"] <= 65535
            and type(launched["pid"]) is int and launched["pid"] > 0
            and re.fullmatch("[a-f0-9]{64}", launched["browserDigest"]), "Chrome mode")
    reports = [event["report"] for event in events if event["action"] == "browser"]
    require([r["event"] for r in reports] == ACTIONS, "browser sequence")
    ready = reports[0]
    require(ready["worker"] == "/worker.js?pin=" + seal["site"] and ready["score"] == seal["host"]["content"]
            and ready["platform"].startswith("Win") and re.search(r"Chrome/\d+", ready["browser"])
            and ("HeadlessChrome/" in ready["browser"]) == headless, "desktop origin")
    ids = {k: identity(fields) for k, fields in manifests.items()}
    ids[None] = None
    attempts, instances, bindings = set(), set(), set()
    responses = iter([row for row in events if row["action"] == "response"])

    def state(generation, pending=None, attempt=None, current=None, denied=(), permit=False):
        return dict(generation=generation, pending=ids[pending], attempt=attempt, current=ids[current],
                    previous=None, quarantined=[ids[x] for x in denied], permit=permit)

    def receipt(row, name, generation, reason=None, attempt=None, fault=None):
        r = row["receipt"]
        require(r["site"] == seal["site"] and r["host"] == seal["host"]["host"] and
                r["version"] == name and r["id"] == ids[name] and r["generation"] == generation and
                r["reason"] == reason and r["attempt"] == attempt, "actual selection " + row["event"])
        match(r.get("fault"), fault, "actual launch fault")
        frame = r["result"]
        check_frame(frame, manifests[name], 1)
        instance = UUID(frame["instance"])
        require(instance not in instances, "reused managed instance")
        instances.add(instance)
        bindings.add(UUID(frame["binding"]))

    def select(row, before, after, expected_writes=()):
        match(row["before"], before, "before " + row["event"])
        match(row["after"], after, "after " + row["event"])
        match(row["writes"], expected_writes, "journal " + row["event"])

    def write(value, aborted=False):
        row = dict(put={k: v for k, v in value.items() if k != "permit"}, success=True,
                   outcome="abort" if aborted else "complete")
        return row | dict(error=None) if aborted else row

    def fault(name, generation, phase="attempt"):
        return dict(id=ids[name], generation=generation, event="abort", error=None, phase=phase)

    def new_attempt(row):
        token = row["writes"][0]["put"]["attempt"]
        require(UUID(token).version == 4 and token not in attempts, "reused attempt")
        attempts.add(token)
        return token

    def staged(row, name, gen, expected):
        match(row, dict(event="stage", name=name, staged=dict(id=ids[name], generation=gen), after=expected),
              "stage " + name)

    first, no_query, unknown_error, unknown, abort, restart = (reports[i] for i in (1, 3, 4, 5, 6, 7))
    select(first, state(0), state(0))
    receipt(first, "A", 0)
    ready_b = state(1, "B", permit=True)
    staged(reports[2], "B", 1, ready_b)
    select(no_query, ready_b, ready_b)
    receipt(no_query, "A", 1, "lock_query_required",
            fault=dict(id=ids["B"], generation=1, phase="attempt", event="unavailable", error="lock_query_required"))
    match(unknown_error["fault"], fault("B", 2), "unknown commit diagnostic")
    require("commit_unknown" in unknown_error["error"] and "not_started" in unknown["receipt"]["probe"],
            "no fallback with unknown outcome")
    select(unknown, ready_b, ready_b, [write(state(2, "B", new_attempt(unknown)), True),
                                     dict(read=True, outcome="abort")])
    fallback = state(2, denied=["B"])
    select(abort, ready_b, fallback, [write(state(2, "B", new_attempt(abort)), True), write(fallback)])
    receipt(abort, "A", 2, "attempt_aborted", fault=fault("B", 2))
    select(restart, fallback, fallback)
    receipt(restart, "A", 2)

    for offset, name, gen, denied in ((8, "B2", 3, ["B"]), (14, "B3", 6, ["B", "B2"])):
        stage, active, foreign = reports[offset:offset + 3]
        ready_state = state(gen, name, denied=denied, permit=True)
        staged(stage, name, gen, ready_state)
        attempt = new_attempt(active)
        live = state(gen + 1, name, attempt, denied=denied, permit=True)
        select(active, ready_state, live, [write(live)])
        receipt(active, name, gen + 1, attempt=attempt)
        match(foreign, dict(event="foreign", name=name, rejection="stale_health", after=live), "foreign page")
        if name == "B2":
            isolation, late, recovered = reports[11:14]
            revoked = live | dict(permit=False)
            healed = state(5, denied=["B", "B2"])
            select(isolation, live, revoked, [write(healed, True)])
            receipt(isolation, "A", 4, "unconfirmed", fault=fault("B2", 5, "quarantine"))
            match(late, dict(event="owner", name=name, result=dict(rejection="stale_health"), after=revoked),
                  "late receipt after abort")
            select(recovered, revoked, healed, [write(healed)])
            receipt(recovered, "A", 5, "unconfirmed")
        else:
            confirmed = state(8, current="B3", denied=denied)
            match(reports[17], dict(event="owner", name=name, result=dict(confirmation=8), after=confirmed),
                  "instance-owned confirmation")

    pending = state(9, "B4", current="B3", denied=["B", "B2"], permit=True)
    staged(reports[18], "B4", 9, pending)
    retain = reports[19]
    retry = pending | dict(generation=10, attempt=new_attempt(retain))
    restored = state(10, current="B3", denied=["B", "B2", "B4"])
    remove = dict(remove="permit", success=True, outcome="abort", error=None)
    select(retain, pending, restored, [write(retry, True), remove, write(restored)])
    receipt(retain, "B3", 10, "attempt_aborted", fault=fault("B4", 10))

    # A separate cold start encounters a live owner and cannot assume the
    # failed revocation took effect. The old owner must lose its permit.
    stage, active, foreign, error, locked, late, recovered = reports[20:27]
    pending = restored | dict(generation=11, pending=ids["B5"], permit=True)
    staged(stage, "B5", 11, pending)
    attempt = new_attempt(active)
    live = pending | dict(generation=12, attempt=attempt)
    select(active, pending, live, [write(live)])
    receipt(active, "B5", 12, attempt=attempt)
    match(foreign, dict(event="foreign", name="B5", rejection="stale_health", after=live), "foreign B5")
    match(error["fault"], fault("B5", 12, "revoke"), "lost permit")
    require("revoke_aborted" in error["error"] and "not_started" in locked["receipt"]["probe"],
            "rival ran after failed revocation")
    revoked = live | dict(permit=False)
    select(locked, live, revoked, [remove])
    match(late, dict(event="owner", name="B5", result=dict(rejection="stale_health"), after=revoked),
          "late receipt after revocation failure")
    stable = state(13, current="B3", denied=["B", "B2", "B4", "B5"])
    select(recovered, revoked, stable, [write(stable)])
    receipt(recovered, "B3", 13, "unconfirmed")

    for offset, mode, status, expected in ((27, "missing", 503, sha256(b"").hexdigest()),
                                          (31, "wrong", 200, sha256(b"[0,0,0,0]").hexdigest()),
                                          (35, "repair", 200, ready["score"])):
        match(reports[offset], dict(event="source", label=mode, before=None), "eviction")
        response = next(responses)
        require(response["mode"] == mode and response["status"] == status and response["sha"] == expected,
                "origin response")
        idx = offset + (1 if mode == "repair" else 2)
        row = reports[idx]
        select(row, stable, stable)
        if mode == "repair":
            receipt(row, "B3", 13)
        else:
            require("not_started" in row["receipt"]["probe"] and reports[idx-1]["error"], "started without scores")
        match(reports[idx+1], dict(event="cached", label=mode, after=expected if mode == "repair" else None),
              "cache after " + mode)
    require(next(responses, None) is None, "extra server response")
    offline = reports[-1]
    receipt(offline, "B3", 13)
    frame = offline["receipt"]
    before, after = offline["failures"]
    closed, reopen = events[-5:-3]
    require(offline["phase"] == "offline" and closed["port"] == reopen["port"] == launched["port"]
            and closed["timeNs"] / 1e6 < frame["navigationMs"] <= before["wallMs"] < frame["wallMs"]
            <= after["wallMs"] <= offline["offlineEnd"] < reopen["timeNs"] / 1e6
            and frame["transfer"] == 0 and all(x["failure"] in ("TypeError", "TimeoutError") for x in (before, after)),
            "missing offline navigation")
    require(len(bindings) == 1, "managed binding changed")
    return dict(site=seal["site"], browser=ready["browser"], headless=headless, attempts=len(attempts),
                instances=len(instances), offline=frame["version"], android="unmeasured", ios="unmeasured")


def verify(out, pin, headless=False):
    path = out / "events.jsonl"
    require(digest(path) == pin, "event pin")
    events = run.read_rows(path)
    match(events[3]["scripts"], script_pins(), "probe changed")
    seal, manifests = installation(out, events)
    return dict(events=pin, **validate(events, seal, manifests, headless))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--headless", action="store_true")
    print(json.dumps(verify(**vars(parser.parse_args())), indent=2))
