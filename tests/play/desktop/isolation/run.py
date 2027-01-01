"""PLROUND-02. Update one preview per isolated LOCALAPPDATA shared by both games."""
from __future__ import annotations

import argparse
from hashlib import file_digest, sha256
import json
from pathlib import Path
import shutil
import sys
from uuid import UUID

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(HERE.parent / "fall_play"), str(HERE.parent / "port_play"),
                str(HERE.parents[1] / "flow/driver")]
import badge_flight as fall
import port_check as port
import rounds
import update
from recording import archived


require = fall.require
GAMES = ("Starfall", "Starport")
STEPS = ("peer-a", "stage-a", "cold-b", "peer-again")
SCHEMA = "nova.play.dual-isolation.v1"


def plan(target):
    require(target in GAMES, "unknown target")
    peer = GAMES[1 - GAMES.index(target)]
    return zip(STEPS, (peer, target, target, peer), ("A", "A", "B", "A"), strict=True)


def pin(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def save(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as out:
        json.dump(value, out, allow_nan=False, sort_keys=True, indent=2, ensure_ascii=False)
        out.write("\n")


def pinned(path, expected):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == expected, f"digest mismatch: {path.name}")
    return json.loads(raw)


def files(root):
    require(root.is_dir() and root.resolve(strict=True) == root, "expected isolated directory")
    items = {}
    for p in root.rglob("*"):
        require(p.resolve(strict=True) == p, f"linked file under {root}")
        if p.is_file():
            items[p.relative_to(root).as_posix()] = pin(p)
    return items


def previews(public, expected):
    config = pinned(public, expected)
    entries = pinned(public.with_name("matrix.json"), config["matrixPin"])
    live = {}
    for game in GAMES:
        item = entries[game]["preview"]
        live[game] = update.Live(item["app"], item["candidate"], config["dotnet"], config["issuer"],
                                 config["trust"], config["sdkPin"])
    release(public, expected, {game: item.inputs for game, item in live.items()}, external=True)
    return live


def release(public, expected, inputs, *, external=False):
    config = pinned(public, expected)
    entries = pinned(public.with_name("matrix.json"), config["matrixPin"])
    receipt = pinned(Path(config["receipt"]) if external else public.with_name("receipt.json"),
                     config["receiptPin"])
    require(all(config[key] == receipt[key] for key in ("sdkPin", "trustPin"))
            and receipt["sealedUtc"] == config["sealUtc"], "different SDK, issuer or A seal")
    for game, inp in inputs.items():
        item = entries[game]["preview"]
        reference, = [r["package"] for r in receipt["entries"]
                      if r["package"]["name"] == game and r["package"]["profile"] == "preview"]
        require(all(inp["A"][k] == reference[k] for k in ("version", *update.FILES))
                and all(inp[k] == reference[k] for k in ("baselinePin", "hostPin", "sdkPin"))
                and inp["exePin"] == reference["executablePin"]
                and inp["A"]["manifestPin"] == item["aManifestPin"]
                and inp["B"]["manifestPin"] == item["manifestPin"]
                and inp["application"] == reference["project"] == game.lower() and inp["profile"] == "preview"
                and inp["trustPin"] == config["trustPin"], "wrong app or release")
    return entries


def launch(folder, local, live, step, game, version, cards):
    from window import Window

    inp = live.inputs
    is_fall = game == "Starfall"
    display = () if is_fall else (port.CANVAS, port.DIVISOR)
    with Window(live.app, folder, *display, local=local, floating=True,
                expected_business=update.expected(inp, version)) as client:
        root = Path(client.start["saveRoot"])
        if version == "B":
            update.snapshot(inp, root, folder, "before", live)

        def publish():
            update.publish(inp, root, folder, live)

        def first(_):
            if step == "stage-a":
                publish()
            elif version == "B":
                update.snapshot(inp, root, folder, "after", live)

        if is_fall:
            fall.run(client, folder, version, "five" if step == "stage-a" else "six",
                     after_start=first, cards=cards)
        else:
            client.frame("initial", sample=True)
            if version == "B":
                first(None)
            port.drive(client, version, started=True, case="quick" if version == "B" else "normal",
                       publish=publish if step == "stage-a" else None)


def check_fall(folder, step, version, inp, health, stage, cards):
    route = "five" if step == "stage-a" else "six"
    value = fall.run(None, folder, version, route, cards=cards)
    capture, sha = archived(folder)
    value.update(rounds.bind(capture, inp, version, health, stage), capturePin=sha)
    expected = {"peer-a": "claimed", "peer-again": "owned", "cold-b": "rejected", "stage-a": "lost"}
    require(value["outcome"] == expected[step] and value["gems"] == (5 if route == "five" else 6)
            and value["balance"] == int(step.startswith("peer-")), "different victory or ownership")
    return value


def check_port(folder, version, inp, stage):
    case = "quick" if version == "B" else "normal"
    row = port.audit(folder, update.expected(inp, version), case=case)
    m = row["milestones"]
    require(all(row[k] == inp[k] for k in ("exePin", "hostPin", "baselinePin"))
            and m["ground-zh"]["chinese"] and m["launch"]["launched"]
            and m["switch-at-400"]["aboveFloor"] > 1.6 and m["first-ground"]["grounded"]
            and m["relaunch"]["launched"] and m["relaunch"]["landings"] == 1,
            "different initial input, descent or first landing")
    if stage:
        require(m["rise-5"]["observed"] < stage["beginNs"] < stage["endNs"] < m["air-en"]["observed"],
                "Starport stage did not occur during A's flight")
    if version == "B":
        require(m["denied"]["grounded"] and m["denied"]["picture"]["prompt"] == "切换"
                and m["ground-switch"]["grounded"] and m["no-auto-launch"]["grounded"],
                "B did not block the immediate relaunch or required a different input")
    else:
        require("denied" not in m and "ground-switch" not in m, "A inherited a B lock")
    return row


def expected_store(inp, health_pin, ticket, transition, previous):
    """Predict all files from the confirmed frame, business decisions and selected slot."""
    result = dict(previous)
    index = int("business/health-00.json" in previous)
    result["business/health.lock"] = sha256(bytes([index])).hexdigest()
    result[f"business/health-{index:02}.json"] = health_pin
    store = "business/" + inp["baselinePin"] + "/"
    permit = b""
    if transition is not None:
        journal = transition["journal"]
        slot = journal["Ready"] or journal["Current"]
        permission = slot["Id"] if journal["Ready"] else transition["attempt"]
        permit = UUID(permission).bytes_le
        result[store + "selection.json"] = transition["pin"]
        for field, filename in update.FILES.items():
            result[store + UUID(slot["Id"]).hex + "/" + filename] = inp["B"][field]
    result[store + "writer.lock"] = sha256(permit).hexdigest()
    if inp["application"] == "starfall":
        result["badge/.writer"] = sha256(b"").hexdigest()
        for k, data in fall.account_files(ticket).items():
            result["badge/" + fall.FILES[k]] = sha256(data).hexdigest()
    return result


def checkpoint(folder, stores):
    actual = files(folder)
    expected = {f"{game.lower()}/preview/{name}": digest
                for game, items in stores.items() for name, digest in items.items()}
    if actual != expected:
        changed = sorted(k for k in expected.keys() | actual.keys() if actual.get(k) != expected.get(k))
        raise ValueError(f"unexpected write in a shared local directory: {changed[:5]}")
    return actual


def local_state(local, stores):
    require({path.name for path in local.iterdir()} == {"Nova"}, "unexpected application data outside Nova")
    return checkpoint(local / "Nova", stores)


def first_action(trace, game):
    name, keys = (("launch", ("screen", "ticks", "gems", "lives", "x")) if game == "Starfall" else
                  ("ground-zh", ("language", "chinese", "launched", "grounded", "landings")))
    down, up = [frame for frame in trace["frames"] if frame["edges"]][:2]
    require(down["name"] == name + "-down" and up["name"] == name and down["mouse"][0] == "down"
            and up["mouse"] == ["up", *down["mouse"][1:]]
            and up["number"] == down["number"] + 1, "wrong first operation")
    return dict(name=name, point=up["mouse"][1:], frame=up["number"],
                state={k: up["observation"]["state"][k] for k in keys})


def peer_unchanged(game, first, last):
    require(first["saveRoot"] == last["saveRoot"] and first["session"] != last["session"]
            and first["version"] == last["version"] == "A", "peer did not restart in the same A account")
    if game == "Starfall":
        require(not first["opening"] and len(first["requests"]) == 1 and
                last["opening"] == first["requests"] == last["requests"] and
                first["ledgers"]["final"] == last["ledgers"]["opening"] == last["ledgers"]["final"],
                "previously earned six-crystal badge changed")
    else:
        require(list(first["requests"].values()) == list(last["requests"].values())
                and not (set(first["requests"]) & set(last["requests"])), "Starport gestures not independent")
        for label in ("ground-zh", "launch", "switch-at-400", "first-ground", "relaunch"):
            for field in ("chinese", "grounded", "launched", "aboveFloor", "landings", "pixels"):
                require(first["milestones"][label][field] == last["milestones"][label][field],
                        f"unchanged peer diverged at {label}/{field}")


def check_sequence(rows):
    seen, previous, roots = set(), 0, set()
    for target in GAMES:
        group = rows[target]
        users = set()
        actions = {}
        for step, game, version in plan(target):
            row = group[step]
            require(row["version"] == version and row["session"] not in seen
                    and previous < row["launchNs"] < row["endNs"], "wrong version or process order")
            previous = row["endNs"]
            seen.add(row["session"])
            root = Path(row["saveRoot"])
            require(root.is_absolute() and root.parts[-3:] == ("Nova", game.lower(), "preview"),
                    "wrong application save")
            users.add(root.parents[2])
            require(actions.setdefault(game, row["firstAction"]) == row["firstAction"],
                    "first operation or its result changed")
        require(len(users) == 1 and roots.isdisjoint(users), "two apps must share one new user per group")
        roots.update(users)
        peer_unchanged(GAMES[1-GAMES.index(target)], group["peer-a"], group["peer-again"])


def scope(inputs):
    require(set(inputs) == set(GAMES), "two games required")
    for game, inp in inputs.items():
        update.verify_inputs(inp)
        require(inp["application"] == game.lower() and inp["profile"] == "preview", "swapped preview")
    for key in ("sdkPin", "trustPin", "baselinePin"):
        distinct = 1 if key in ("sdkPin", "trustPin") else 2
        require(len({inp[key] for inp in inputs.values()}) == distinct, "incorrect sharing: " + key)


def inspect(folder, step, game, version, inp, ready, cards):
    health = update.health(inp, folder, version)
    stage = transition = before = None
    if step == "stage-a":
        stage = transition = update.publish(inp, None, folder)
    elif version == "B":
        before = update.snapshot(inp, None, folder, "before")
        after = update.snapshot(inp, None, folder, "after")
        update.verify_chain(inp, ready, before, after)
        require(before["generation"] == 2 and before["journal"]["Attempt"] == health["attempt"],
                "first displayed B frame did not confirm this attempt")
        transition = dict(after, attempt=health["attempt"])
    if game == "Starfall":
        row = check_fall(folder, step, version, inp, health, stage, cards)
        if step != "peer-again":
            require(not row["opening"], "unexpected pre-existing reward")
    else:
        row = check_port(folder, version, inp, stage)
    trace = pinned(folder / "capture.json", row["capturePin"])
    require(Path(trace["local"]) / "Nova" / inp["application"] / "preview" == Path(row["saveRoot"])
            and Path(trace["app"]).is_absolute() and Path(trace["exe"]).parent == Path(trace["app"])
            and trace["healthPin"] == pin(folder / "health.json"), "capture directory or health mismatch")
    row.update(app=trace["app"], game=game, health=health, healthPin=trace["healthPin"],
               firstAction=first_action(trace, game), before=before, transition=transition)
    return row


def experiment(out, inputs, public_pin, live=None):
    scope(inputs)
    entries = release(out / "public.json", public_pin, inputs)
    cards = fall.proof.oracle()
    groups, users, installs, originals, assets = {}, {}, {}, {}, {}
    if live:
        originals = {game: files(item.app) for game, item in live.items()}
    for target in GAMES:
        local = out / target / "local"
        require(not live or not local.exists(), "expected fresh LOCALAPPDATA")
        rows, stores, ready = {}, {}, None
        for step, game, version in plan(target):
            inp, folder = inputs[game], out / target / step
            if live:
                if stores:
                    local_state(local, stores)
                for item in live.values():
                    item.check()
                print(target, step, game, version, flush=True)
                launch(folder, local, live[game], step, game, version, cards)
                for item in live.values():
                    item.check()
            row = inspect(folder, step, game, version, inp, ready, cards)
            if live:
                require(Path(row["saveRoot"]).parents[2] == local and Path(row["app"]) == live[game].app,
                        "wrong live root")
            require(installs.setdefault(game, row["app"]) == row["app"]
                    and Path(row["app"]) == Path(entries[game]["preview"]["app"]), "installation moved")
            revision = (row["contentRevision"], row["imagePins"]) if game == "Starfall" else row["revision"]
            require(assets.setdefault(game, revision) == revision, "scene or artwork changed")
            if step == "stage-a":
                ready = row["transition"]
                manifest = pinned(folder / "delivery-retained/manifest.json", inp["B"]["manifestPin"])
                baseline = dict(manifest["baseline"]["files"])
                baseline.update({"business/" + filename: inp["A"][k] for k, filename in update.FILES.items()})
                require(originals.setdefault(game, baseline) == baseline, "installed files differ from sealed A")
            stores[game] = expected_store(inp, row["healthPin"], row["requests"],
                                          row["transition"], stores.get(game, {}))
            if live:
                local_state(local, stores)
                shutil.copytree(local / "Nova", folder / "stores", copy_function=shutil.copyfile)
            row["stores"] = checkpoint(folder / "stores", stores)
            rows[step] = row
        users[target] = stores
        groups[target] = rows
    check_sequence(groups)
    require(len({Path(p) for p in installs.values()}) == 2, "two independent installations required")
    for target in GAMES:
        local_state(out / target / "local", users[target])
        if live:
            require(files(live[target].app) == originals[target], "installation changed")
    all_rows = [row for group in groups.values() for row in group.values()]
    summary = dict(windows=len(all_rows), frames=sum(row["frames"] for row in all_rows),
                   samples=sum(row["samples"] for row in all_rows), staged=len(groups),
                   installedFiles=sum(len(data) for data in originals.values()),
                   checkpoints=len(all_rows) + len(users))
    return dict(schema=SCHEMA, inputs=inputs, publicPin=public_pin, oracle=fall.proof.PINS, groups=groups,
                originalFiles=originals, summary=summary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--public", type=Path)
    source.add_argument("--verify", metavar="REPORT_SHA256")
    parser.add_argument("--pin", metavar="PUBLIC_SHA256")
    args = parser.parse_args()
    out = args.out.resolve()
    report = out / "report.json"
    if args.verify is not None:
        require(args.pin is None, "use --pin only with --public")
        recorded = pinned(report, args.verify)
        observed = experiment(out, recorded["inputs"], recorded["publicPin"])
        require(recorded == json.loads(json.dumps(observed, allow_nan=False)), "different evidence")
    else:
        require(args.pin and not out.exists() and not out.is_relative_to(ROOT), "fresh external output and pin required")
        public = args.public.resolve(strict=True)
        live = previews(public, args.pin)
        require(not any(out.is_relative_to(p) for item in live.values() for p in (item.app, item.candidate)),
                "output overlaps inputs")
        out.mkdir(parents=True)
        try:
            config = pinned(public, args.pin)
            shutil.copyfile(public, out / "public.json")
            shutil.copyfile(public.with_name("matrix.json"), out / "matrix.json")
            shutil.copyfile(config["receipt"], out / "receipt.json")
            observed = experiment(out, {game: item.inputs for game, item in live.items()}, args.pin, live)
            save(report, observed)
        except Exception as error:
            save(out / "failure.json", dict(error=str(error), publicPin=args.pin))
            raise
    print(json.dumps(dict(ok=True, pin=pin(report), **observed["summary"])))


if __name__ == "__main__":
    main()
