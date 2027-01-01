"""PLROUND-02. Stage a signed update in isolated saves and preserve the journal chain."""
from __future__ import annotations

import base64
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import re
from runpy import run_path
import shutil
import subprocess
from time import perf_counter_ns
from uuid import UUID


ROOT = Path(__file__).resolve().parents[4]
verify_signature = run_path(str(ROOT / "tools/cli/verify/seal/signature.py"))["verify_signature"]
FILES = {"modulePin": "Game.Business.dll", "manifestPin": "manifest.json", "signaturePin": "manifest.sig"}


def _require(condition, message):
    if not condition:
        raise ValueError(message)


def _parse(data):
    def unique(items):
        fields = dict(items)
        _require(len(fields) == len(items), "duplicate key")
        return fields
    return json.loads(data, object_pairs_hook=unique)


def _sha(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def _new(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("xb") as stream:
        stream.write(data)


def _pin(value):
    return type(value) is str and re.fullmatch(r"[a-f0-9]{64}", value)


def _id(value):
    return type(value) is str and value != "00000000-0000-0000-0000-000000000000" and str(UUID(value)) == value


def verify_inputs(inputs):
    """Validate the scope from an independently pinned report, not a live installation."""
    _require(inputs["profile"] in ("pack", "preview") and
             re.fullmatch(r"[a-z][a-z0-9_-]*", inputs["application"]), "project or profile")
    _require(all(_pin(inputs[key]) for key in ("sdkPin", "trustPin", "baselinePin", "exePin", "hostPin")),
             "missing baseline pin")
    for version in ("A", "B"):
        item = inputs[version]
        _require(item["version"] == version and all(_pin(item[key]) for key in FILES),
                 "invalid business pins")
    _require(all(inputs["A"][key] != inputs["B"][key] for key in FILES), "no independent B")


def expected(inputs, version):
    verify_inputs(inputs)
    _require(version in ("A", "B"), "expected A or B")
    return version, inputs[version]["modulePin"], inputs[version]["manifestPin"]


def _package(folder, trust_pin):
    _require(folder.resolve(strict=True) == folder and {p.name for p in folder.iterdir()} == set(FILES.values())
             and all(p.is_file() and p.resolve() == p for p in folder.iterdir()), "incomplete business directory")
    data = (folder / "manifest.json").read_bytes()
    manifest = _parse(data)
    signature = (folder / "manifest.sig").read_bytes()
    verify_signature(trust_pin, manifest["baseline"]["trust"], data, signature)
    module_pin = _sha(folder / FILES["modulePin"])
    _require(manifest["schema"] == "nova.business.v1" and manifest["entry"] == "Project.Game"
             and manifest["moduleSha256"] == module_pin, "wrong business module")
    return manifest, dict(version=manifest["version"], modulePin=module_pin, manifestPin=sha256(data).hexdigest(),
                          signaturePin=sha256(signature).hexdigest())


def _candidate(folder, inputs):
    data, pins = _package(folder, inputs["trustPin"])
    baseline = data["baseline"]
    _require(pins == inputs["B"] and data["baselineSha256"] == inputs["baselinePin"]
             and baseline["sdk"] == inputs["sdkPin"] and baseline["application"] == inputs["application"]
             and baseline["profile"] == inputs["profile"] and baseline["files"]["Nova.Desktop.dll"] == inputs["hostPin"],
             "changed candidate")


class Live:
    """Use only the public issuer commands. No private signing material is needed by the driver."""

    def __init__(self, app, candidate, dotnet, issuer, trust, sdk_pin):
        self.app = Path(app).resolve(strict=True)
        self.candidate = Path(candidate).resolve(strict=True)
        self.dotnet = Path(dotnet).resolve(strict=True)
        self.issuer = Path(issuer).resolve(strict=True)
        self.trust = trust
        self.sdk_pin = sdk_pin
        _require(_pin(sdk_pin) and not self.app.is_relative_to(ROOT)
                 and not self.candidate.is_relative_to(self.app), "expected an external app and update")
        self.trust_pin = sha256(base64.b64decode(trust, validate=True)).hexdigest()
        self._tools = _sha(self.dotnet), _sha(self.issuer)
        self.inputs = self._inputs()
        receipt = self.call("verify")
        _require(receipt["version"] == "A" and receipt["manifestSha256"] == self.inputs["A"]["manifestPin"]
                 and receipt["baselineSha256"] == self.inputs["baselinePin"]
                 and receipt["moduleSha256"] == self.inputs["A"]["modulePin"]
                 and receipt["trust"] == self.trust, "different installed app")

    def _inputs(self):
        original, a = _package(self.app / "business", self.trust_pin)
        candidate, b = _package(self.candidate, self.trust_pin)
        baseline = original["baseline"]
        _require(original["baselineSha256"] == candidate["baselineSha256"]
                 and baseline == candidate["baseline"] and baseline["sdk"] == self.sdk_pin
                 and baseline["trust"] == self.trust, "incompatible application or baseline")
        files = dict(baseline["files"])
        exe, = self.app.glob("*.exe")
        _require(exe.stem.lower() == baseline["application"], "wrong apphost")
        files.update({"business/" + name: a[key] for key, name in FILES.items()})
        observed = {}
        for file in self.app.rglob("*"):
            _require(file.resolve(strict=True) == file, "redirected installation")
            if file.is_file():
                observed[file.relative_to(self.app).as_posix()] = _sha(file)
        _require(files == observed, "installation changed")
        inputs = dict(application=baseline["application"], profile=baseline["profile"], sdkPin=self.sdk_pin,
                      baselinePin=original["baselineSha256"], trustPin=self.trust_pin,
                      exePin=files[exe.name], hostPin=files["Nova.Desktop.dll"], A=a, B=b)
        verify_inputs(inputs)
        return inputs

    def check(self):
        _require(self._tools == (_sha(self.dotnet), _sha(self.issuer)) and self.inputs == self._inputs(),
                 "update inputs changed")

    def call(self, mode, *args):
        _require(mode in ("verify", "stage"), "unexpected issuer operation")
        command = [self.dotnet, self.issuer, mode, "--app", self.app, "--sdk", self.sdk_pin,
                   "--trust", self.trust, *args]
        process = subprocess.run(command, capture_output=True, timeout=60,
                                 creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        _require(process.returncode == 0, f"{mode} failed: {process.stderr[:500]!r}")
        result = _parse(process.stdout)
        _require(result["ok"] is True, f"no {mode} receipt")
        return result


def _store(inputs, save_root):
    save = Path(save_root).resolve()
    _require(save.parts[-3:] == ("Nova", inputs["application"], inputs["profile"])
             and not save.is_relative_to(ROOT) and not save.is_relative_to(Path(os.environ["LOCALAPPDATA"]).resolve()),
             "expected a private save for this app and profile")
    store = save / "business" / inputs["baselinePin"]
    _require(store.resolve() == store, "redirected selection directory")
    return store


def _validate_journal(inputs, journal):
    _require(set(journal) == {"Generation", "Current", "Previous", "Ready", "Attempt", "Quarantined"}
             and type(journal["Generation"]) is int and journal["Generation"] in (1, 2, 3)
             and journal["Previous"] is None and journal["Quarantined"] == [], "unexpected update history")
    generation = journal["Generation"]
    slot = journal["Ready" if generation < 3 else "Current"]
    _require(journal["Current" if generation < 3 else "Ready"] is None and type(slot) is dict
             and set(slot) == {"Id", "Manifest"} and _id(slot["Id"])
             and slot["Manifest"] == inputs["B"]["manifestPin"], "different candidate slot")
    _require(_id(journal["Attempt"]) if generation == 2 else journal["Attempt"] is None,
             "wrong attempt state")
    return slot


def snapshot(inputs, save_root, folder, label, live=None):
    """Check the three selected files and preserve the original journal bytes."""
    verify_inputs(inputs)
    _require(label in ("ready", "before", "after"), "unknown checkpoint")
    record = Path(folder) / ("selection-" + label + ".json")
    if live is not None:
        _require(live.inputs == inputs, "mixed update inputs")
        store = _store(inputs, save_root)
        _require(not any(record.resolve().is_relative_to(path)
                         for path in (ROOT, live.app, live.candidate, store)), "separate journal evidence required")
        path = store / "selection.json"
        raw = path.read_bytes()
        slot = _validate_journal(inputs, _parse(raw))
        _candidate(store / UUID(slot["Id"]).hex, inputs)
        _require(path.read_bytes() == raw, "selection changed during observation")
        _new(record, raw)
    raw = record.read_bytes()
    state = _parse(raw)
    _validate_journal(inputs, state)
    return dict(generation=state["Generation"], journal=state, pin=sha256(raw).hexdigest())


def publish(inputs, save_root, folder, live=None):
    """Stage from a disposable path. Preserve the exact transfer, outside the original location."""
    verify_inputs(inputs)
    folder = Path(folder).resolve()
    source, retained = folder / "delivery", folder / "delivery-retained"
    record = folder / "stage.json"
    if live is not None:
        _require(live.inputs == inputs and not retained.exists() and not record.exists(), "mixed or repeated stage")
        store = _store(inputs, save_root)
        _require(not (store / "selection.json").exists(), "fresh A required before publishing B")
        _require(not folder.is_relative_to(ROOT) and not folder.is_relative_to(live.app)
                 and not folder.is_relative_to(live.candidate), "separate stage evidence required")
        live.check()
        shutil.copytree(live.candidate, source)
        _candidate(source, inputs)
        begin = perf_counter_ns()
        result = live.call("stage", "--save", Path(save_root).resolve(), "--candidate", source)
        source.rename(retained)
        result.update(beginNs=begin, endNs=perf_counter_ns())
        _new(record, json.dumps(result, sort_keys=True).encode())
    result = _parse(record.read_bytes())
    _require(set(result) == {"ok", "ready", "beginNs", "endNs"}
             and not source.exists() and result["ok"] is True and result["ready"] == inputs["B"]["manifestPin"]
             and type(result["beginNs"]) is type(result["endNs"]) is int
             and 0 < result["beginNs"] < result["endNs"], "invalid stage receipt")
    _candidate(retained, inputs)
    ready = snapshot(inputs, save_root, folder, "ready", live)
    _require(ready["generation"] == 1, "expected just-staged B")
    return dict(ready, **result)


def verify_chain(inputs, ready, before, after, first=True):
    verify_inputs(inputs)
    _require(type(first) is bool and ready["generation"] == 1 and after["generation"] == 3
             and before["generation"] in ((1, 2) if first else (3,)), "incorrect update sequence")
    slot = _validate_journal(inputs, ready["journal"])
    for row in (ready, before, after):
        _require(row["generation"] == row["journal"]["Generation"]
                 and _validate_journal(inputs, row["journal"]) == slot, "different update history")
    if before["generation"] != 2:
        _require(before["pin"] == (ready if first else after)["pin"], "journal not preserved")


def health(inputs, folder, version, first=True):
    """Check the successful path. Fault cases require their own recovery and generation checks."""
    wanted = expected(inputs, version)
    item = _parse((Path(folder) / "health.json").read_bytes())
    _require(item["schema"] == "nova.business.health.v1" and item["entry"] == "Project.Game"
             and item["application"] == inputs["application"] and item["profile"] == inputs["profile"]
             and item["baselineSha256"] == inputs["baselinePin"] and item["recovery"] is None
             and type(item["pid"]) is int and item["pid"] > 0
             and type(item["submission"]) is int and item["submission"] > 0
             and (item["version"], item["moduleSha256"], item["manifestSha256"]) == wanted,
             "wrong business health")
    generation = 0 if version == "A" else (2 if first else 3)
    _require(type(first) is bool and type(item["generation"]) is int and item["generation"] == generation
             and (_id(item["attempt"]) if generation == 2 else item["attempt"] is None), "wrong health attempt")
    return item
