"""Recheck a post-install Starfall victory against the operator card and all three account files."""

from __future__ import annotations

import json
from pathlib import Path
import re
import struct
import sys

FLOW = Path(__file__).resolve().parents[2] / "flow"
sys.path.insert(0, str(FLOW / "flights"))
import flight_proof as proof
from flight_proof import CLAIM, LAUNCH, RETRY, digest, effect, image, require
from play import actionable, battle, entered, hangar, scene, state
from recording import Session, archived, save


MINIMUM = {"A": 6, "B": 8, "D": 8}
EMPTY = dict(requestId="", won=False, crystals=0, minimum=0, state="unclaimed")
FILES = {"ledger": "ledger/ledger.json", "progress": "client/progress.json",
         "credential": "client/credential.json"}


def encoded(value):
    return json.dumps(value, separators=(",", ":"), allow_nan=False).encode()


def account_files(requests):
    """Independently derive every persisted byte, including older tickets' original thresholds."""
    seen = set()
    paid = False
    for row in requests:
        request, gems, minimum = row["requestId"], row["crystals"], row["minimum"]
        require(not paid and re.fullmatch("[0-9a-f]{32}", request) and request not in seen,
                "duplicate request or delivery after credit")
        require(type(gems) is int and 6 <= gems <= 8 and type(minimum) is int
                and minimum in MINIMUM.values(), "invalid victory or threshold")
        paid = gems >= minimum
        require(row == dict(requestId=request, won=True, crystals=gems, minimum=minimum,
                            state="claimed" if paid else "rejected") and row["won"] is True,
                "wrong settlement for the recorded victory")
        seen.add(request)
    account = {}
    for kind in FILES:
        data = (dict(balance=int(paid), requests=requests) if kind == "ledger"
                else requests[-1] if requests else EMPTY)
        document = dict(version=1, kind=kind, app="starfall", player="local", activity="flight",
                        data=data, checksum="")
        document["checksum"] = digest(encoded(document))
        account[kind] = encoded(document)
    return account


def balance(requests):
    return int(bool(requests) and requests[-1]["state"] == "claimed")


def verify_view(frame, requests):
    badge = state(frame)["badge"]
    ticket = requests[-1] if requests else EMPTY
    require(badge["requestId"] == ticket["requestId"] and badge["status"] == ticket["state"]
            and badge["balance"] == balance(requests) and badge["requests"] == len(requests),
            "badge view disagrees with the ledger")


class Flight(Session):
    """The original Session constructor deliberately admits only A. Keep its frame and input checks."""

    def __init__(self, driver, folder, version):
        self.folder, self.driver = Path(folder), driver
        if driver:
            self.start = driver.start
        else:
            archive, self.capture_pin = archived(self.folder)
            self.frames, self.start = archive["frames"], archive["start"]
        self.save = Path(self.start["saveRoot"])
        if driver:
            require(self.save.resolve() == driver.local / "Nova/starfall/preview", "unrelated local account")
        require(version in MINIMUM and self.start["application"] == "starfall"
                and self.start["profile"] == "preview" and self.start["version"] == version,
                "not the expected Starfall preview business")
        require((self.start["logicalWidth"], self.start["logicalHeight"], self.start["divisor"],
                 self.start["width"], self.start["height"]) == (960, 540, 1, 960, 540),
                "wrong Starfall viewport")
        self.number = self.ticket = self.clock = self.samples = self.refresh = 0
        self.last = None
        self.ledgers = {}

    def inspect(self, name, expected=None):
        files = {}
        for kind, location in FILES.items():
            copy = self.folder / f"{name}.{kind}.json"
            if self.driver:
                save(copy, (self.save / "badge" / location).read_bytes())
            require(copy.resolve(strict=True).parent == self.folder.resolve(), "receipt outside capture")
            files[kind] = copy.read_bytes()
        if expected is None:
            expected = json.loads(files["ledger"])["data"]["requests"]
            require(type(expected) is list, "invalid opening ledger")
        require(files == account_files(expected), f"{name}: stale, extra or unrelated account record")
        self.ledgers[name] = {k: digest(v) for k, v in files.items()}
        return expected


def denied_pixels(rgb):
    # Independently sample the rose plate, both Ds, E, N and central I strokes.
    def pixel(x, y):
        i = (y * proof.WIDTH + x) * 3
        return tuple(rgb[i:i+3])
    require(all(pixel(x, 343) == (255, 152, 171) for x in (726, 757, 810)), "missing denial colour")
    # DENIED is centred on x=786. The first letter starts at 719.5.
    require(all(pixel(x, y) == (11, 27, 57) for x, y in
                [(721, 363), (735, 363), (751, 363), (767, 363), (781, 363),
                 (797, 363), (820, 363), (836, 363), (850, 363)]), "missing denial caption")


def settlement(frame, prior, version, gems):
    require(version in MINIMUM, "unexpected business version")
    decision = frame["observation"]["decision"]
    require(not balance(prior) and gems in (6, 7, 8) and decision, "claim not linked to an eligible click")
    paid = gems >= MINIMUM[version]
    status = "claimed" if paid else "rejected"
    request = decision["request"]
    require(decision["target"] == "badge" and decision["action"] == "claim"
            and decision["accepted"] is paid and decision["reason"] == status
            and decision["measure"] == "balance" and decision["before"] == 0
            and decision["after"] == int(paid) and decision["feedback"] is paid,
            "unexpected business decision")
    updated = [*prior, dict(requestId=request, won=True, crystals=gems,
                            minimum=MINIMUM[version], state=status)]
    account_files(updated)
    verify_view(frame, updated)
    require(not actionable(frame), "settled action still available")
    return updated


def burst(frame, event):
    # A rejected request occupies one ledger row. The second request must present
    # its own serial, so the original A helper's first-event-only check cannot apply.
    badge = state(frame)["badge"]
    fx = badge["effect"]
    stars = [row for row in proof.rows(frame) if 3500 <= row[7] < 3512]
    require(badge["credit"] is True and fx["eventId"] == event and
            fx["requested"] == fx["accepted"] == fx["live"] == fx["drawn"] == len(stars) == 12
            and fx["clipped"] == fx["budgetDropped"] == fx["dropped"] == 0
            and [row[7] for row in stars] == list(range(3500, 3512)), "wrong burst serial or count")
    for row in stars:
        width, _, x, _, height, y = struct.unpack("<6f", struct.pack("<6I", *row[:6]))
        require(row[8] == 5 and row[6] & 255 and width > 0 and height > 0
                and (round(x + width / 2, 2), round(y + height / 2, 2)) == (712, 171),
                "credit stars not emitted at the reward")


def claim_or_refuse(w, version, result, previous):
    final = w.last
    verify_view(final, previous)
    w.inspect("before", previous)
    won = result["screen"] == "Won"
    offered = won and not balance(previous)
    require(actionable(final) == (["claim"] if offered else []), "claim button availability")
    if won:
        original = image(w.folder, final)
        proof.badge_plate(original, owned=bool(balance(previous)))
    if not offered:
        ignored = w.tap("not-claimable", CLAIM, elapsed=proof.TICK)
        require(not ignored["observation"]["decision"] and not actionable(ignored), "unexpected credit")
        verify_view(ignored, previous)
        effect(ignored, 0)
        w.inspect("unchanged", previous)
        return previous, "owned" if won else "lost"
    down = w.step("claim-down", mouse=("down", *CLAIM), sample=True)
    require(state(down)["badge"]["held"] and not down["observation"]["decision"], "premature credit")
    w.inspect("pressed", previous)
    answer = w.step("claim", proof.TICK, mouse=("up", *CLAIM), sample=True)
    requests = settlement(answer, previous, version, result["gems"])
    w.inspect("settled", requests)
    fresh = image(w.folder, answer)
    result["buttonPixels"] = proof.changes(original, fresh, (652, 330, 862, 402))
    paid = balance(requests)
    if paid:
        burst(answer, len(requests))
        proof.badge_plate(fresh, owned=True)
    else:
        effect(answer, 0)
        denied_pixels(fresh)
    visible = None
    for age in (125, 250, 375, 501):
        f = w.step(f"burst-{age}", (126 if age == 501 else 125) * 1_000_000, sample=age in (125, 501))
        require(state(f)["ticks"] == 2500 and state(f)["screen"] == "Won"
                and not f["observation"]["decision"], "battle or request resumed under reward")
        effect(f, 12 if paid and age < 500 else 0, dispersed=bool(paid and age == 125))
        if age == 125:
            visible = image(w.folder, f)
    settled = image(w.folder, f)
    if paid:
        result["burstPixels"] = proof.changes(visible, settled, (580, 85, 840, 262))
    else:
        denied_pixels(settled)
    ignored = w.tap("claimed-again", CLAIM, elapsed=proof.TICK)
    require(not ignored["observation"]["decision"] and not actionable(ignored), "duplicate claim")
    effect(ignored, 0)
    verify_view(ignored, requests)
    w.inspect("repeated", requests)
    return requests, requests[-1]["state"]


def run(driver, folder, version, route, *, after_start=None, cards=None):
    """Run inside a live Window or supply None to replay its commands, screenshots and receipts.

    A route of None is a short installation start for staging on an unused account.
    The caller owns the launch, checks its business pins, and controls the update schedule.
    """
    w = Flight(driver, folder, version)
    initial = w.step("start", sample=True)
    hangar(initial, 0)
    opening = w.inspect("opening")
    verify_view(initial, opening)
    if after_start:
        after_start(w)
    ready = w.step("half-second", 500_000_000, sample=True)
    hangar(ready, 20)
    require(scene(initial) == scene(ready) and ready["screen"] != initial["screen"], "immobile hangar")
    if route is None:
        result = dict(outcome="ready", screen="Hangar")
        requests = opening
    else:
        require(route in ("five", "six", "seven", "eight"), "unsupported route")
        steps, plan = (cards or proof.oracle())[route]
        launch = w.tap("launch", LAUNCH)
        entered(ready, launch)
        proof.combat(state(launch), 0, plan["retry"], 336)
        result = battle(w, steps, plan)
        end = w.last
        require(result["ticks"] == 2500 and result["gems"] == plan["result"]["gems"]
                and (result["screen"] == "Won") == (result["gems"] >= 6), "changed combat victory rule")
        requests, result["outcome"] = claim_or_refuse(w, version, result, opening)
        retry = w.tap("play-again", RETRY, elapsed=25_000_000)
        require(scene(end) == scene(retry) and state(retry)["player"] != state(end)["player"],
                "retry did not start the next battle")
        proof.combat(state(retry), 0, plan["retry"], 336)
        effect(retry, 0)
    w.inspect("final", requests)
    if driver is None:
        require(len(w.frames) == w.number, "extra unverified frames")
    return dict(**result, opening=opening, requests=requests, balance=balance(requests),
                frames=w.number, samples=w.samples, ledgers=w.ledgers, session=w.start["session"])
