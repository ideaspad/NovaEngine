"""PLRISK-04. Freeze and run A first. Compile only the subsequent independent sources."""
from __future__ import annotations

import argparse
import base64
import json
import os
from pathlib import Path
import secrets
import shutil
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tests/refactor/targets/android"))
import phone
from build import AndroidBuild, digest, pipe, require, seal, snapshot
from device import check_build, document

SEAL = "nova.play.android.apk.v1"
SESSION = "nova.play.android.session.v1"
LATE = ("B.cs", "Score.cs")


def sources():
    return phone.sources() | {"capture.py": digest(Path(__file__))}


def signal(path, seconds):
    limit = time.monotonic() + seconds
    while not path.is_file():
        require(time.monotonic() < limit, "timed out waiting for " + path.name)
        time.sleep(.15)
    return document(path)


def pin_file(root, name, value):
    pin = phone.save(root / name, value)
    print(json.dumps({"file": name, "pin": pin}), flush=True)
    return pin


def check_a(root, frozen):
    require(digest(root / "client.apk") == frozen["apk"] and snapshot(root / "install") == frozen["fixed"],
            "changed signed client")
    require(frozen["audit"]["signatureV3"] is True and frozen["audit"]["internetPermission"] is False
            and frozen["audit"]["zipalign16K"] is True, "signature, alignment or permission")
    require(frozen["runtime"] == "10.0.16" and frozen["target"] == "android-arm64", "runtime identity")
    require(not any(p.endswith(("/Score.cs", "/B.cs")) for p in frozen["inputs"]),
            "candidate present in frozen build")
    require(all(digest(ROOT / path) == pin for path, pin in frozen["inputs"].items()), "source change")


class Builder(AndroidBuild):
    """Keep the existing SDK, Android host, signed client and issuer. Replace no A sources."""

    def project(self, name, *files, parent=""):
        if parent not in ("B", "Missing"):
            return super().project(name, *files, parent=parent)
        require((name, files) in (("Eligibility", ("Score.cs",)), ("Rule", ("B.cs",))),
                "unexpected updated project")
        dest = super().project(name, parent=parent)
        source = self.out / "late" / files[0]
        require(digest(source) == self.late[files[0]], "changed late source")
        shutil.copyfile(source, dest / source.name)
        require(digest(dest / source.name) == self.late[files[0]], "changed source copy")
        return dest

    def initial(self):
        return dict(schema=SEAL, apk=self.apk_hash, package=self.package, fixed=self.frozen,
                    target=self.target, runtime=self.runtime, audit=self.audit, inputs=self.inputs.copy(),
                    sources=sources(), events=digest(self.out / "events.jsonl"))

    def late_candidates(self, issuer, pins):
        self.late = pins
        self.offers = self.out / "offers"
        self.fields = self.issue(issuer, "B", self.offers / "B")
        missing = self.offers / "Missing"
        missing.mkdir()
        self.project("Eligibility", "Score.cs", parent="Missing")
        project = self.project("Rule", "B.cs", parent="Missing")
        source = project / "B.cs"
        text = source.read_text(encoding="utf-8")
        require(text.count("class Reward ") == 1, "expected a single Reward entry")
        source.write_text(text.replace("class Reward ", "class Removed "), encoding="utf-8")
        compiled = self.compile(project, "-p:Installed=" + str(self.install))
        shutil.copyfile(compiled / "Rule.dll", missing / "Rule.dll")
        # Keep the exact dependency submitted with B, even if the build paths differ.
        shutil.copyfile(self.offers / "B/Eligibility.dll", missing / "Eligibility.dll")
        module = digest(missing / "Rule.dll")
        dependency = digest(missing / "Eligibility.dll")
        require(module != self.fields["module"] and dependency == self.fields["eligibility"],
                "expected missing entry with unchanged dependency")
        seal(issuer, missing, self.fields | {"version": "Missing", "module": module})

    def retry(self, issuer):
        retry = self.offers / "B2"
        shutil.copytree(self.offers / "B", retry)
        seal(issuer, retry, self.fields | {"version": "B2"})
        self.record("offers", digests=snapshot(self.offers))
        record = dict(task="RFPORT-02-PREP", status="PASSED_OFFLINE_ONLY", deviceExecution="not_run",
                      package=self.package, apk=self.apk_hash, bytes=self.apk.stat().st_size,
                      fixed=self.frozen, offers=snapshot(self.offers), audit=self.audit, inputs=self.inputs,
                      runtime=self.runtime, target=self.target, trim="partial", events=digest(self.out / "events.jsonl"),
                      late=self.late)
        # This is a build receipt. Device evidence is kept in session.json.
        pin = pin_file(self.out, "build.json", record)
        check_build(self.out, pin)
        return pin


class Trial(phone.Phone):
    """Pause the original nine-launch collector at two points, keeping its lease and cleanup rules."""

    def __init__(self, calls, root, frozen, header, token, builder, issuer):
        super().__init__(calls, root, frozen | {"offers": {}}, header["marker"], header["markerWire"], token)
        self.builder = builder
        self.issuer = issuer
        self.pins = {}

    def checkpoint(self, name):
        self.calls.log.flush()
        data = dict(apk=self.build["apk"], timeNs=time.time_ns(), calls=digest(self.run / "calls.jsonl"),
                    count=self.calls.count, events=self.events, installed=self.owned)
        self.pins[name] = pin_file(self.run, name + ".json", data)

    def offer(self, version, missing):
        if len(self.events) == 1:
            self.stage = "after-A"
            for name in ("late", "offers", "build/B", "build/Missing", "accept.json"):
                require(not os.path.lexists(self.run / name), "premature update input")
            self.checkpoint("installed")
            request = signal(self.run / "accept.json", 180)
            validate_late(self.run, request, self.pins["installed"])
            check_a(self.run, self.build)
            self.builder.late_candidates(self.issuer, request["sources"])
            self.build["offers"] = snapshot(self.builder.offers)
            self.stage = "launch-1"
        elif version == "B2":
            require(len(self.events) == 15 and self.events[13]["error"] == "quarantined",
                    "must recover and reject interrupted B before issuing B2")
            self.checkpoint("recovered")
            self.pins["build"] = self.builder.retry(self.issuer)
            self.build["offers"] = snapshot(self.builder.offers)
        super().offer(version, missing)


def validate_late(root, request, installed_pin):
    late = root / "late"
    require(request["installed"] == installed_pin and set(request["sources"]) == set(LATE),
            "wrong installation or source names")
    require(not late.is_symlink() and late.resolve() == late and snapshot(late) == request["sources"],
            "wrong source directory")
    for name in LATE:
        path = late / name
        require(path.is_file() and path.resolve() == path and 0 < path.stat().st_size <= 8192, "source file")
    return request


def capture(root, frozen, pin, owner, serial, builder, issuer):
    # The caller must obtain the exact new digest and confirm it after independent review.
    # Never write raw device identifiers to argv, the build invocation or the output.
    key = phone.serial_key(serial)
    grant = signal(root / "permit.json", 1200)
    require(grant == dict(seal=pin, apk=frozen["apk"], owner=owner, serialSha256=key), "wrong permit")
    check_a(root, frozen)
    require(document(root / "sealed.json", pin) == frozen and frozen["sources"] == sources(),
            "changed build or recorder")
    phone.check_lease(serial, owner)
    token = secrets.token_bytes(32)
    header = dict(seal=pin, apk=frozen["apk"], sources=sources(), serialSha256=key,
                  nonces=[secrets.token_hex(12) for _ in phone.OFFERS], marker=phone.sha(token),
                  markerWire=phone.sha(base64.b64encode(token)), startUtcNs=time.time_ns())
    start = phone.save(root / "start.json", header)
    errors, sdk = [], None
    with (root / "calls.jsonl").open("xb") as log:
        calls = phone.Calls(key, run=root, serial=serial, owner=owner, log=log)
        device = Trial(calls, root, frozen, header, token, builder, issuer)
        try:
            sdk = device.execute(header["nonces"])
            check_a(root, frozen)
        except (Exception, KeyboardInterrupt) as error:
            errors = phone.reasons(error)
    trace = phone.save(root / "trace.json", device.trace() | {"buildPin": device.pins.get("build")})
    cleanup = phone.save(root / "cleanup.json", phone.installation(device))
    ok = not errors and device.stage == "collected" and device.cleanup_state == "verified"
    record = dict(schema=SESSION, status="PASSED" if ok else "FAILED", start=start, seal=pin,
                  calls=digest(root / "calls.jsonl"), commandCount=calls.count, trace=trace, cleanup=cleanup,
                  errors=errors, sdk=sdk, endUtcNs=time.time_ns(), physicalDisconnect="not_tested", **device.pins)
    pin_file(root, "session.json", record)
    print(json.dumps(dict(status=record["status"], stage=device.stage, cleanup=device.cleanup_state,
                          errors=errors)), flush=True)
    return 0 if ok else 1


def main():
    p = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for arg in ("out", "dotnet", "sdk", "java", "ndk", "feed"):
        p.add_argument("--" + arg, type=Path, required=True)
    p.add_argument("--slot-owner", help="With NOVA_TEST_SERIAL and explicit permit, run on the reserved xaga.")
    args = p.parse_args()
    serial = os.environ.pop("NOVA_TEST_SERIAL", None)
    if args.slot_owner:
        phone.serial_key(serial or "")
    out = args.out.resolve()
    require(os.name == "nt" and not out.is_relative_to(ROOT) and not os.path.lexists(out),
            "fresh external Windows directory required")
    args.dotnet = args.dotnet.resolve(strict=True)
    require(args.dotnet.name == "dotnet.exe" and args.feed.is_dir(), "offline build tools missing")
    os.environ["PATH"] = os.pathsep.join([str(args.dotnet.parent), str(args.java / "bin"), os.environ["PATH"]])
    out.mkdir(parents=True)
    with (out / "build.log").open("x", encoding="utf-8") as log, (out / "stderr.log").open("x") as err:
        builder = Builder(out, log, err)
        builder.configure(args)
        publisher = builder.prepare()
        with pipe([publisher], out, builder.env, err, 1800) as issuer:
            builder.client(issuer)
            frozen = builder.initial()
            check_a(out, frozen)
            pin = pin_file(out, "sealed.json", frozen)
            if args.slot_owner:
                return capture(out, frozen, pin, args.slot_owner, serial, builder, issuer)
    return 0


if __name__ == "__main__":
    sys.exit(main())
