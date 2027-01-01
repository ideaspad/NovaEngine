"""Reconstruct PLROUND-02 selections from signed packages, disk snapshots and preview replies."""
from __future__ import annotations

from base64 import b64decode
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import sys
from uuid import UUID

HERE = Path(__file__).resolve().parent
PLAY = HERE.parents[1]
ROOT = PLAY.parents[1]
MODULE = "Game.Business.dll"
MANIFEST = "manifest.json"
SIGNATURE = "manifest.sig"
ZERO = bytes(16).hex()


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


checks = load_module("_round_rejection", HERE.parent / "rejection" / "run.py")
signature = load_module("_round_signature", ROOT / "tools/cli/verify/seal/signature.py")
inventory, require, digest, save = checks.inventory, checks.require, checks.digest, checks.save


def read(path):
    return json.loads(path.read_bytes())


def packages(folder, pins, sdk, trust):
    """Portable proof inputs are copies of the three original three-file packages."""
    files = {}
    key_pin = sha256(b64decode(trust, validate=True)).hexdigest()
    require(set(pins) in (set("ABC"), set("ABCX")), "missing candidate pins")
    for version in ("A", "B", "C", "X"):
        if version not in pins:
            continue
        base = folder / version
        files[version] = table = inventory(base)
        require(set(table) == {MANIFEST, SIGNATURE, MODULE} and table[MANIFEST] == pins[version],
                f"{version}: unpinned business package")
        raw = (base / MANIFEST).read_bytes()
        signature.verify_signature(key_pin, trust, raw, (base / SIGNATURE).read_bytes())
        manifest = json.loads(raw)
        baseline = manifest["baseline"]
        require(manifest["schema"] == "nova.business.v1" and manifest["entry"] == "Project.Game"
                and manifest["version"] == ("B" if version == "X" else version)
                and manifest["moduleSha256"] == table[MODULE] and baseline["sdk"] == sdk
                and baseline["profile"] == "preview" and baseline["trust"] == trust
                and baseline["application"] in {"starfall", "starport"}, f"{version}: package identity")
        if version == "A":
            original = manifest
        elif version == "X":
            require(baseline["application"] != original["baseline"]["application"], "same-game mix-up")
        else:
            require(baseline == original["baseline"] and manifest["baselineSha256"] == original["baselineSha256"],
                    "host, profile or content changed")
    require(len({files[v][MODULE] for v in "ABC"}) == 3, "requires distinct A, B and C modules")
    return original, files


def active(files, version):
    return (version, files[version][MODULE], files[version][MANIFEST])


def identifier(value):
    uid = UUID(value)
    require(uid.int != 0 and str(uid) == value, "invalid slot or attempt ID")
    return uid


def snapshot(root):
    """Only read between completed operations, never while the writer is inside a transaction."""
    business = root.parent
    path = root / "selection.json"
    journal = path.read_bytes()
    value = dict(
        journal=journal.decode("utf-8"),
        permit=(root / "writer.lock").read_bytes().hex(),
        pending={p.name: p.read_text(encoding="utf-8") for p in root.glob("*.next")},
        slots={p.name: inventory(p) for p in root.iterdir() if p.is_dir()},
        health={p.name: digest(p) for p in business.glob("health-*.json")})
    require(path.read_bytes() == journal, "selection changed during inspection")
    return value


class Journal:
    """Verify slot identities, generation, quarantine order, attempted bytes and write authority."""

    def __init__(self, files):
        self.files = files
        self.pins = {v: table[MANIFEST] for v, table in files.items()}
        self.slots = {}
        self.attempts = {}
        self.pending = {}
        self.last = None

    def check(self, item, generation, *, current=None, ready=None, trying=False, denied="",
              lost="", revoked=False, pending=(), unchanged=False):
        state = json.loads(item["journal"])
        require(set(state) == {"Generation", "Current", "Previous", "Ready", "Attempt", "Quarantined"}
                and type(state["Generation"]) is int and state["Generation"] == generation
                and state["Previous"] is None and state["Quarantined"] == [self.pins[v] for v in denied],
                "wrong generation, previous or quarantine")
        if unchanged:
            require(item["journal"] == self.last, "journal changed during aborted write")
        self.last = item["journal"]
        for key, version in (("Current", current), ("Ready", ready)):
            slot = state[key]
            if version is None:
                require(slot is None, f"{key} should be empty")
                continue
            require(slot and slot["Manifest"] == self.pins[version] and set(slot) == {"Id", "Manifest"},
                    f"unexpected {key} binding")
            uid = identifier(slot["Id"])
            require(self.slots.setdefault(version, uid) == uid, "slot was replaced")
        require(len(set(self.slots.values())) == len(self.slots)
                and set(item["slots"]) == {uid.hex for uid in self.slots.values()}, "extra or reused slot")
        for version, uid in self.slots.items():
            expected = dict(self.files[version])
            if version in lost:
                del expected[MODULE]
            require(item["slots"].get(uid.hex) == expected, f"{version}: incorrect persisted files")
        if trying:
            attempt = identifier(state["Attempt"])
            require(ready and attempt not in self.slots.values()
                    and self.attempts.setdefault(ready, attempt) == attempt
                    and len(set(self.attempts.values())) == len(self.attempts),
                    "stale or replaced attempt")
        else:
            require(state["Attempt"] is None, "unexpected pending attempt")
        permit = ZERO
        if not revoked:
            writer = self.slots[ready] if ready and not trying else self.attempts.get(ready or current)
            require(writer is not None, "missing writer")
            permit = writer.bytes_le.hex()
        require(item["permit"] == permit, "writer permit mismatch")
        require(all(item["pending"].get(name) == data for name, data in self.pending.items()),
                "aborted write changed")
        new = {name: data for name, data in item["pending"].items() if name not in self.pending}
        require(sorted(name.split("-")[0] for name in new) == sorted(pending), "unexpected failed writes")
        for name, raw in new.items():
            proposal = json.loads(raw)
            step = name.split("-")[0]
            if step == "attempt":
                identifier(proposal["Attempt"])
                wanted = dict(state, Attempt=proposal["Attempt"])
            elif step == "confirm":
                wanted = dict(state, Current=state["Ready"], Ready=None, Attempt=None, Previous=state["Current"])
            elif step == "quarantine":
                wanted = dict(state, Ready=None, Attempt=None,
                              Quarantined=state["Quarantined"] + [state["Ready"]["Manifest"]])
            else:
                raise ValueError("unexpected failed step")
            require(proposal == dict(wanted, Generation=generation + 1), f"{step} residue not from prior selection")
        self.pending.update(new)
        return state


def review_capture(folder, original, expected, recovery, generation, attempt, *, refusal=None):
    """No successful launch is inferred from a journal or a version message alone."""
    capture = read(folder / "capture.json")
    start = capture["start"]
    version, module, manifest = expected
    baseline = original["baseline"]
    for filename, pin in capture["logs"].items():
        require(Path(filename).name == filename and digest(folder / filename) == pin, "capture log changed")
    replies = [json.loads(raw) for raw in (folder / "replies.jsonl").read_bytes().splitlines()]
    require(replies[0]["ok"] is True and replies[0]["pid"] == start["pid"]
            and all(start[k] == value for k, value in replies[0].items())
            and start["pid"] == capture["pid"] and start["profile"] == "preview"
            and start["application"] == baseline["application"]
            and start["identity"]["runtimeId"] == start["pid"] and start["identity"]["buildId"] == manifest
            and start["identity"]["session"] == start["session"] and start["session"]
            and start["version"] == version and start["recovery"] == recovery
            and start["host"]["sha256"] == baseline["files"]["Nova.Desktop.dll"]
            and start["host"]["baselineSha256"] == original["baselineSha256"]
            and start["host"]["manifestSha256"] == manifest and start["host"]["moduleSha256"] == module,
            "startup identity or selection reason mismatch")
    require(not capture.get("error") and not capture.get("closeError") and not capture.get("forcedStop"),
            "unexpected driver failure")
    if refusal:
        command, = (folder / "commands.txt").read_bytes().splitlines()
        denied = replies[-1]
        require(len(replies) == 2 and denied == capture["refused"]
                and denied["ok"] is False and denied["stage"] == "run"
                and not capture["frames"] and capture["returncode"] == 2
                and "health" not in capture and not (folder / "health.json").exists()
                and json.loads(command) == dict(op="step", number=1, elapsed=0, sample=False,
                                              dropReadback=False, disconnect=False), "not a first-frame refusal")
        if refusal == "stale":
            require(denied["reason"] == "stale_health" and denied["type"] == "InvalidDataException",
                    "late confirmation not refused")
        else:
            # Windows can report access denied or a sharing violation for a blocked
            # File.Move. The caller separately verifies the exact uncommitted confirm file.
            require(refusal == "locked" and denied["type"] in ("IOException", "UnauthorizedAccessException")
                    and denied["reason"] and denied["reason"] != "stale_health", "wrong confirmation fault")
        return capture
    frames = capture["frames"]
    receipt = read(folder / "health.json")
    require(capture["closed"] and capture["returncode"] == 0 and capture["exit"] == replies[-1]
            and capture["exit"]["frames"] == len(frames) and frames
            and receipt == capture["health"] and digest(folder / "health.json") == capture["healthPin"]
            and receipt["entry"] == "Project.Game" and receipt["schema"] == "nova.business.health.v1"
            and receipt["pid"] == start["pid"] and receipt["moduleSha256"] == module
            and receipt["manifestSha256"] == manifest and receipt["baselineSha256"] == original["baselineSha256"]
            and receipt["application"] == baseline["application"] and receipt["profile"] == "preview"
            and receipt["version"] == version and receipt["recovery"] == recovery
            and receipt["generation"] == generation and receipt["attempt"] == attempt
            and receipt["submission"] == frames[0]["receipt"]["completion"] > 0
            and frames[0]["receipt"]["presented"] == 1, "missing first-present or wrong confirmation")
    for probe in (capture["probe"], capture["probeEnd"]):
        require(probe["pid"] == start["pid"] and probe["profile"] == "preview"
                and probe["ports"] == dict(tcp4=0, tcp6=0, udp4=0, udp6=0), "unexpected process or endpoint")
    return capture
