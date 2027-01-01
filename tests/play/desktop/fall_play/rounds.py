"""Immutable plan for preview A-to-B transitions. All views, inputs and account files are observations."""
from __future__ import annotations

from contextlib import contextmanager, nullcontext
import json
from pathlib import Path
import sys
from uuid import UUID

from badge_flight import FLOW, proof, require, run

sys.path.insert(0, str(FLOW / "driver"))

# Each row uses a separate, initially empty LOCALAPPDATA directory. None means
# opening the hangar to stage B without creating a victory or a claim.
PLAN = {
    "lost": (("A", "five", "lost"), ("B", "five", "lost")),
    "owned": (("A", "six", "claimed"), ("B", "six", "owned"), ("B", "eight", "owned")),
    "seven-a": (("A", "seven", "claimed"),),
    "eight-a": (("A", "eight", "claimed"),),
    "retry": (("A", None, "ready"), ("B", "six", "rejected"), ("B", "eight", "claimed"),
              ("B", "six", "owned"), ("A", "six", "owned")),
    "seven-b": (("A", None, "ready"), ("B", "seven", "rejected")),
    "eight-b": (("A", None, "ready"), ("B", "eight", "claimed")),
}


def bind(report, inputs, version, health, stage, *, recovery=None):
    """Link process, host, selected bytes, game session, first presented frame and delivery order."""
    start, frames = report["start"], report["frames"]
    dispatch = inputs[version]
    host, identity = start["host"], start["identity"]
    require(report["exePin"] == inputs["exePin"] and host["sha256"] == inputs["hostPin"]
            and host["assembly"] == "Nova.Desktop.dll" and host["presentation"] == "device"
            and host["baselineSha256"] == inputs["baselinePin"]
            and start["application"] == inputs["application"] == "starfall"
            and start["profile"] == inputs["profile"] == "preview" and start["recovery"] == health["recovery"] == recovery
            and start["version"] == version == health["version"] == dispatch["version"]
            and identity["session"] == start["session"]
            and identity["runtimeId"] == report["pid"] == start["pid"] == health["pid"]
            and identity["buildId"] == host["manifestSha256"] == dispatch["manifestPin"] == health["manifestSha256"]
            and host["moduleSha256"] == dispatch["modulePin"] == health["moduleSha256"]
            and health["baselineSha256"] == inputs["baselinePin"] and health["entry"] == "Project.Game"
            and health["submission"] == frames[0]["receipt"]["completion"] and health == report["health"],
            "unrelated process, selected module, or first frame")
    for key in ("probe", "probeEnd"):
        probe = report[key]
        pins = probe["modulePins"]
        require(probe["pid"] == report["pid"] and probe["profile"] == "preview"
                and probe["ports"] == dict(tcp4=0, tcp6=0, udp4=0, udp6=0)
                and pins["starfall.exe"] == report["exePin"] and pins["nova.desktop.dll"] == host["sha256"]
                and {"d3d12.dll", "dxgi.dll"} <= set(probe["modules"])
                and {"coreclr.dll", "novasurface.dll", "novadirectpreview.dll"} <= set(pins),
                "unexpected process, modules, or network endpoints")
    if stage is not None:
        require(version == "A" and frames[0]["observed"] < stage["beginNs"]
                < stage["endNs"] < frames[1]["observed"],
                "B was not staged between two displayed frames of the running A")
    t = report["launchNs"]
    for frame in frames:
        require(frame["imagePins"] == host["imagePins"] and frame["contentRevision"] == identity["contentRevision"]
                and t < frame["observed"] < report["endNs"], "changed assets or process chronology")
        t = frame["observed"]
    return dict(launchNs=report["launchNs"], endNs=report["endNs"], pid=report["pid"],
                imagePins=host["imagePins"], contentRevision=identity["contentRevision"], health=health,
                saveRoot=start["saveRoot"], version=version)


@contextmanager
def withhold(inputs, local, folder, ready, live, evidence):
    """Remove a module only from our newly generated private save. Keep the installation intact."""
    import update
    from recording import save
    save_root = local / "Nova/starfall/preview"
    if live:
        folder.mkdir()
    previous = update.snapshot(inputs, save_root, folder, "before", live)
    update.verify_chain(inputs, ready, previous, previous, first=False)
    store = save_root / "business" / inputs["baselinePin"]
    slot = UUID(previous["journal"]["Current"]["Id"]).hex
    source, removed = store / slot / "Game.Business.dll", folder / "withheld.dll"
    if live:
        require(source.resolve(strict=True).is_relative_to(local.resolve())
                and proof.digest(source.read_bytes()) == inputs["B"]["modulePin"], "not the test-owned B")
        source.rename(removed)
    try:
        require(proof.digest(removed.read_bytes()) == inputs["B"]["modulePin"]
                and (not live or not source.exists()), "B not withheld")
        yield
        journal = folder / "rollback.json"
        if live:
            save(journal, (store / "selection.json").read_bytes())
        raw = journal.read_bytes()
        require(json.loads(raw) ==
                dict(Generation=4, Current=None, Previous=None, Ready=None, Attempt=None,
                     Quarantined=[inputs["B"]["manifestPin"]]), "confirmed B was not isolated")
        evidence.update(before=previous, withheldPin=proof.digest(removed.read_bytes()),
                        rollbackPin=proof.digest(raw))
    finally:
        if live:
            save(source, removed.read_bytes())


def recovery_health(folder):
    health = json.loads((folder / "health.json").read_bytes())
    require(health["schema"] == "nova.business.health.v1" and health["application"] == "starfall"
            and health["profile"] == "preview" and health["version"] == "A" and health["generation"] == 4
            and health["recovery"] == "confirmed_changed" and health["attempt"] is None,
            "expected fallback from a missing confirmed B")
    return health


def continuity(runs):
    sessions = set()
    saves = set()
    previous = 0
    assets = None
    for label, route in PLAN.items():
        prior = []
        save_root = None
        for i, (version, card, expected) in enumerate(route):
            result = runs[f"{label}-{i}"]
            require(previous < result["launchNs"] < result["endNs"] and result["session"] not in sessions,
                    "overlapping or reused process")
            previous = result["endNs"]
            sessions.add(result["session"])
            if i == 0:
                save_root = result["saveRoot"]
                require(save_root.casefold() not in saves, "two cases share a user directory")
                saves.add(save_root.casefold())
            require(result["saveRoot"] == save_root and result["opening"] == prior,
                    "request history or account switched across launches")
            require(result["version"] == version and result["card"] == card and result["outcome"] == expected,
                    f"{label}-{i}: wrong rule outcome")
            current = result["contentRevision"], result["imagePins"]
            assets = assets or current
            require(assets == current, "the update changed the installed scene or textures")
            prior = result["requests"]


def execute(out: Path, cards, inputs, live=None, app=None):
    import update
    from recording import archived
    if live is not None:
        from window import Window
    require(inputs["A"]["modulePin"] != inputs["B"]["modulePin"], "candidate reused bundled code")
    runs = {}
    for label, route in PLAN.items():
        local = out / "users" / label
        require(live is None or not local.exists(), "account was not empty")
        ready = None
        for i, (version, card, _) in enumerate(route):
            name = f"{label}-{i}"
            folder = out / name
            first = i == 1
            rollback = i > 0 and version == "A"
            api = (nullcontext() if live is None else
                   Window(app, folder, local=local, floating=True, expected_business=update.expected(inputs, version)))
            evidence = {}
            fault = withhold(inputs, local, out / "missing-b", ready, live, evidence) if rollback else nullcontext()
            with fault, api as driver:
                save = Path(driver.start["saveRoot"]) if driver else None
                if version == "B":
                    before = update.snapshot(inputs, save, folder, "before", live)
                    require(before["generation"] == (2 if first else 3), "missing persisted launch selection")
                    evidence["before"] = before

                def first_display(_):
                    nonlocal ready
                    if i == 0 and len(route) > 1:
                        ready = update.publish(inputs, save, folder, live)
                        evidence["ready"] = ready
                    elif version == "B":
                        after = update.snapshot(inputs, save, folder, "after", live)
                        update.verify_chain(inputs, ready, before, after, first=first)
                        evidence["after"] = after

                result = run(driver, folder, version, card, after_start=first_display, cards=cards)
            capture, pin = archived(folder)
            health = recovery_health(folder) if rollback else update.health(inputs, folder, version, first=first)
            if version == "B":
                require(before["journal"]["Attempt"] == health["attempt"], "first frame belongs to another attempt")
            result.update(bind(capture, inputs, version, health, evidence.get("ready"),
                               recovery="confirmed_changed" if rollback else None))
            result.update(card=card, capturePin=pin, transition=evidence)
            runs[name] = result
            if live:
                print(name, version, result["outcome"], result["balance"], pin, flush=True)
    continuity(runs)
    return runs
