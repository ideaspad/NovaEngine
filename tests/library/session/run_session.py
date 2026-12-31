"""TEST-010-11, LBDEV-01. Exercise the local application and CLI on Windows x64.

python -B tests/library/session/run_session.py --sdk <r01> --out <new external directory>
The SDK root contains runtime/, dev/, ship/ and their checksums in files.json.
Requires the same VS 2022, CMake and Ninja environment as run_isolated.py.
"""

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import threading

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/library/embed"))
from run_isolated import Run, digest, inventory, normalized, require, write_json

CLI = "tools/qa_cli/nova_session.py"
PROJECT = "tests/library/session"
SOURCES = (CLI, "shells/headless/library_host.cpp", "engine/bridges/dev_session/session.cpp",
           "engine/bridges/dev_session/session.hpp", "tests/library/embed/run_isolated.py",
           PROJECT + "/CMakeLists.txt", PROJECT + "/run_session.py")
DEPLOYED = {"description": ("halo.json", "digest"),
            "developmentDescription": ("halo_dev.json", "developmentDigest"),
            "example": ("example.cpp", "exampleDigest")}
CONTRACT = ("protocol", "BuildId", "version", "signature", "digest", "developmentDigest")


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def snapshot(work, sdk):
    inputs = {}
    for name in SOURCES:
        target = work / "source" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / name, target)
        inputs[name] = digest(target)
    index = read(sdk / "files.json")
    for name in ("runtime", "dev", "ship"):
        dest = work / "sdk" / name
        shutil.copytree(sdk / name, dest)
        require(inventory(dest) == index[name], f"{name} SDK inventory mismatch")
    shutil.copyfile(sdk / "files.json", work / "sdk/files.json")
    inputs["sdk/files.json"] = digest(work / "sdk/files.json")
    write_json(work / "inputs.json", inputs)
    return inputs


def configure(run, folder, profile, package, error=None):
    sdk = run.work / "sdk"
    run(folder + "-configure", "cmake", "-S", run.work / "source" / PROJECT,
        "-B", run.work / folder, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_PREFIX_PATH={sdk / 'runtime'};{sdk / package}",
        "-DNOVA_SESSION_DEVELOPMENT=" + ("ON" if profile == "dev" else "OFF"),
        expected_error=error)


def build(run, profile):
    dev = profile == "dev"
    root = run.work / profile
    sdk = run.work / "sdk"
    configure(run, profile, profile, profile)
    run(profile + "-build", "cmake", "--build", root, "--parallel", "2", "--verbose")
    output = run(profile + "-ctest", "ctest", "--test-dir", root, "-V", "--no-tests=error")
    require("field=2 rejected=1.5 accepted=0.25" in output, "installed example did not run V03")
    cmds = normalized(run(profile + "-commands", "ninja", "-C", root, "-t", "commands"))
    for path in (sdk / profile / "share/NovaHalo/example.cpp", sdk / profile / "lib/nova_halo.lib",
                 sdk / "runtime/lib/nova_runtime.lib"):
        require(normalized(str(path)) in cmds, f"missing installed input {path}")
    require(("dev_session/session.cpp" in cmds) == dev, "incorrect bridge membership")

    exe = root / "nova_session_host.exe"
    link = (root / "nova_session_host.map").read_text(encoding="utf-8", errors="replace")
    require("CreateRuntime@nova" in link and "Bind@halo@nova" in link, "missing public APIs")
    # Use the development executable as a positive control for each shipping exclusion.
    for marker in ("RunLocal@dev_session@nova", "Inspect@halo@nova", "Write@halo@nova"):
        require((marker in link) == dev, f"{profile} map: {marker}")
    for marker in (b"--local-session", b"--allow-write", b"developmentDigest"):
        require((marker in exe.read_bytes()) == dev, f"{profile} binary: {marker}")
    imports = run(profile + "-imports", "dumpbin", "/imports", exe)
    exports = run(profile + "-exports", "dumpbin", "/exports", exe)
    require(not re.search(r"ws2_32\.dll|winhttp\.dll|wininet\.dll", imports, re.I), "network import")
    require("dev_session" not in exports and "Write@halo" not in exports, "exported private API")
    if not dev:
        for name in ("manifest.json", "halo_dev.json", "nova_session.py", "example.cpp"):
            require(not list(root.rglob(name)), "development artifact in shipping build: " + name)
    return {p.name: digest(p) for p in (*root.glob("*.exe"), *root.glob("*.map"))}


def deployment(work):
    build_dir = work / "dev"
    manifest = read(build_dir / "manifest.json")
    for key, (name, checksum) in DEPLOYED.items():
        installed = work / "sdk/dev/share/NovaHalo" / name
        require(manifest[key] == name and manifest[checksum] == digest(installed)
                == digest(build_dir / name), "manifest does not identify installed " + name)
    public, dev = read(build_dir / "halo.json"), read(build_dir / "halo_dev.json")
    require(manifest["protocol"] == 1 and re.fullmatch("[a-f0-9]{64}", manifest["BuildId"])
            and manifest["signature"] == public["signature"] and manifest["version"] == public["version"]
            and manifest["digest"] == dev["digest"], "inconsistent deployment identity")
    item, = dev["types"]
    require(item["guid"] == public["types"][0]["guid"] == "a001002003004005", "wrong type")
    methods = public["types"][0]["methods"]
    operations = methods + dev["operations"]
    require(methods == item["methods"] and len(methods) == 7
            and [(op["name"], op["permission"]) for op in dev["operations"]]
            == [("Inspect", "inspect"), ("Write", "write")], "incomplete descriptions")
    for operation in operations:
        require(all(operation[k] for k in ("parameters", "result", "phase", "effect", "failure", "noexcept")),
                "incomplete signature or failure contract")
    texture, opacity, count = item["fields"]
    require(texture["required"] and opacity["range"] == [0, 1] and opacity["finite"]
            and opacity["default"] == 1 and count["permissions"] == ["inspect"]
            and count["unit"] == "commits", "field contract drift")
    return manifest, {"type": item, "operations": operations, "example": {
        "path": manifest["example"], "digest": manifest["exampleDigest"],
        # The CLI returns the exact decoded bytes covered by exampleDigest, including CRLF.
        "source": (build_dir / "example.cpp").read_bytes().decode("utf-8")}}


def invoke(run, name, args, data=b"", code=0):
    """Preserve stdout and stderr separately, including failed launches of the command interface."""
    command = list(map(str, args))
    process = subprocess.run(command, input=data, cwd=run.work, env=run.env, capture_output=True, timeout=180)
    for suffix, content in (("stdin", data), ("stdout", process.stdout), ("stderr", process.stderr)):
        (run.logs / f"{name}.{suffix}").write_bytes(content)
    with (run.work / "commands.jsonl").open("a", encoding="utf-8") as out:
        print(json.dumps({"argv": command, "exit": process.returncode, "expected": code,
                          "log": name + ".{stdin,stdout,stderr}"}), file=out)
    require(process.returncode == code, f"{name} returned {process.returncode}, see {run.logs}")
    return process


def direct(run, manifest):
    hello = "HELLO 1 A observer " + " ".join(str(manifest[k]) for k in CONTRACT[1:]) + "\n"
    for profile in ("dev", "ship"):
        host = run.work / profile / "nova_session_host.exe"
        rejected = [["--allow-write"], ["--local-session", "--allow-write", "--allow-write"]]
        if profile == "ship":
            rejected += [["--local-session"], ["--local-session", "--allow-write"]]
        for i, args in enumerate(rejected):
            result = invoke(run, f"{profile}-disabled-{i}", [host, *args], hello.encode(), 2)
            require(not result.stdout, "disabled endpoint answered")
        normal = invoke(run, profile + "-normal", [host], hello.encode())
        require(re.fullmatch(rb"Headless A=\d+:\d+ frame=1 B=\d+:\d+ frame=1", normal.stdout.strip()),
                "ordinary game failed to run both instances")
    bad = [b"HELLO", b"HELLO 01 A observer", b"Q \xff", b"x" * 1025]
    payload = b"\n".join([*bad, hello.encode()])
    raw = invoke(run, "framing", [run.work / "dev/nova_session_host.exe", "--local-session"], payload)
    replies = [json.loads(line) for line in raw.stdout.splitlines()]
    require(len(replies) == len(bad) + 1 and all(r["result"] == "invalid" and "value" not in r
            for r in replies[:-1]) and replies[-1]["result"] == "ok", "pipe did not recover")


def expect(actual, fields, label):
    for key, value in fields.items():
        require(key in actual and actual[key] == value
                and isinstance(actual[key], bool) == isinstance(value, bool),
                f"{label} {key}: expected {value!r}, got {actual.get(key)!r}")


class Batch:
    """Each batch is one live process. Request numbers belong to individual sessions."""

    def __init__(self, name, *, write=True, fixture=None):
        self.name = name
        self.write = write
        self.fixture = fixture
        self.requests = []
        self.expected = []
        self.sequence = {}

    def add(self, data, error="", **extra):
        self.requests.append(data)
        result, reason = error.split("/") if error else ("ok", "none")
        self.expected.append(dict(result=result, reason=reason, **extra))

    def hello(self, alias, target="A", role="observer", error="", **override):
        self.add(dict(op="hello", target=target, role=role, **{"as": alias}, **override), error)
        self.sequence[alias] = 0

    def query(self, alias, op, error="", *, number=None, check=None, **params):
        if number is None:
            self.sequence[alias] += 1
            number = self.sequence[alias]
        self.add(dict(op=op, session=alias, request=number, **params), error, **(check or {}))

    def read(self, alias, value, count=0, *, field="2", dirty=False):
        self.query(alias, "read", field=field, check=dict(value=value, dirty=dirty, submittedCount=count))

    def save(self, work):
        path = work / (self.name + ".jsonl")
        path.write_text("".join(json.dumps(r) + "\n" for r in self.requests), encoding="utf-8")
        write_json(work / (self.name + "-expected.json"), self.expected)
        return path


def capability(reply, hello, manifest, schema, fixture, label):
    target, role = hello["target"], hello["role"]
    mode = fixture if target == "A" else None
    ready = mode not in ("unregistered", "starting")
    expect(reply, {k: manifest[k] for k in (*CONTRACT, "exampleDigest")}, label)
    expect(reply, dict(target=target, role=role, typeGuid=schema["type"]["guid"], declared=True,
                       registered=mode != "unregistered", ready=ready, presented=None,
                       inspect=["1", "2", "3"] if ready else [],
                       write=["2"] if ready and role == "controller" else []), label)
    obj = reply["object"]
    if ready:
        expect(obj, dict(slot=1, generation=2 if mode == "reused" else 1), label)
        require(re.fullmatch("[1-9][0-9]*", obj["owner"]), label + " missing object owner")
    else:
        require(obj is None, label + " object reported before ready")


def check_batch(batch, host, cli, manifest, schema):
    sessions = {}
    targets = {}
    for i, (req, wanted, raw, row) in enumerate(zip(batch.requests, batch.expected, host, cli, strict=True)):
        label = f"{batch.name}:{i+1}"
        op = req["op"]
        expected = dict(raw)
        if op == "describe" and wanted["result"] == "ok":
            expected["schema"] = schema
        require(row == expected, label + " CLI changed host reply or returned a different schema")
        expect(row, wanted, label)
        require(row["stage"], label + " no execution stage")
        if wanted["result"] != "ok":
            require("value" not in row, label + " exposed value after failed read/write")
        expect(row, dict(op=op, request=req.get("request", 0), BuildId=manifest["BuildId"],
                         ContentRevision=None, MountGeneration=None, presented=None,
                         presentationState="no_graphics_target"), label)
        if op == "hello":
            if wanted["result"] != "ok":
                expect(row, dict(session="", FrameId=None, submitted=None), label)
                continue
            token = row["session"]
            require(re.fullmatch("[0-9a-f]{32}", token) and token not in sessions.values(),
                    label + " bad or reused session token")
            sessions[req["as"]] = token
            target = req["target"]
            identity = (row["RuntimeId"], row["generation"], row["object"])
            require(min(identity[:2]) > 0 and targets.setdefault(target, identity) == identity,
                    label + " target changed")
            capability(row, req, manifest, schema, batch.fixture, label)
        else:
            if wanted["reason"] == "session":
                expect(row, dict(session="", RuntimeId=0, generation=0, FrameId=None, submitted=None), label)
                continue
            expect(row, dict(session=sessions[req["session"]]), label)
            hello = next(h for h in batch.requests if h.get("as") == req["session"])
            target = hello["target"]
            runtime, generation, obj = targets[target]
            expect(row, dict(RuntimeId=runtime, generation=generation), label)
            if op in ("describe", "status") and wanted["reason"] != "undeclared_type":
                capability(row, hello, manifest, schema, batch.fixture, label)
                expect(row, {"object": obj}, label)
        no_frame = target == "A" and batch.fixture in ("starting", "unregistered")
        expect(row, dict(FrameId=None if no_frame else 1, submitted=None if no_frame else False), label)
        if op in ("read", "write") and wanted["result"] == "ok":
            expect(row, dict(state="value"), label)
        if op in ("read", "write") and wanted["reason"] in {
                "none", "out_of_range", "nonfinite", "retired_field", "undeclared_field", "field_read_only"}:
            expect(row, {"field": req["field"]}, label)
    if len(targets) == 2:
        a, b = targets["A"], targets["B"]
        require(a[:2] != b[:2] and (not a[2] or a[2]["owner"] != b[2]["owner"]),
                batch.name + " duplicate runtime or object owner")
    return targets


def cli_args(work, requests, out, manifest):
    return [sys.executable, "-B", "-X", "utf8", work / "source" / CLI, "--host",
            work / "dev/nova_session_host.exe", "--manifest", manifest, "--requests", requests, "--out", out,
            "--timeout", "45"]


def exercise(run, batch, manifest, schema):
    out = run.work / batch.name
    args = cli_args(run.work, batch.save(run.work), out, run.work / "dev/manifest.json")
    if batch.write:
        args += ["--allow-write"]
    if batch.fixture:
        args += ["--fixture", batch.fixture]
    process = invoke(run, batch.name, args)
    summary = read(out / "summary.json")
    expect(summary, dict(ok=True, responses=len(batch.requests), exitCode=0), batch.name)
    require(summary["pid"] > 0 and not (out / "host.stderr.log").read_bytes(), "host process failed")
    responses = (out / "responses.jsonl").read_bytes().splitlines()
    wire = (out / "wire.txt").read_bytes().splitlines()
    require(responses == process.stdout.splitlines() and len(wire) == len(batch.requests),
            batch.name + " missing requests or CLI output")
    host = list(map(json.loads, (out / "host.jsonl").read_bytes().splitlines()))
    targets = check_batch(batch, host, list(map(json.loads, responses)), manifest, schema)
    return dict(pid=summary["pid"], targets=targets, replies=len(host),
                rejected=sum(r["result"] != "ok" for r in host), evidence=inventory(out))


def scenarios():
    texture = dict(guid="17", localId="7", localIdState="value")
    b = Batch("read-only", write=False)
    b.hello("denied", role="controller", error="denied/write_disabled")
    b.hello("a")
    b.query("a", "describe")
    b.query("a", "write", "denied/read_only", field="2", value=0.25)
    b.read("a", 1)
    yield b

    b = Batch("v03")
    b.hello("a", role="controller")
    b.hello("watch")
    b.hello("b", "B")
    b.hello("other", "B", "controller", "conflict/controller")
    b.query("a", "describe")
    b.query("watch", "write", "denied/read_only", field="2", value=0.25)
    b.read("a", texture, field="1")
    b.read("a", 1)
    b.read("a", 0, field="3")
    b.query("a", "write", "invalid/out_of_range", field="2", value=1.5)
    b.read("a", 1)
    b.read("a", 0, field="3")
    b.query("a", "write", field="2", value=0.25,
            check=dict(value=0.25, dirty=False, stagedDirty=True, submittedCount=1))
    for value in (0.25, 0.75):
        b.query("a", "write", "stale/expired", number=b.sequence["a"], field="2", value=value)
    b.read("a", 0.25, 1)
    b.read("watch", 0.25, 1)
    b.read("a", 1, 1, field="3")
    b.read("a", texture, 1, field="1")
    b.read("b", 1)
    b.query("a", "disconnect")
    b.query("a", "write", "stale/session", field="2", value=0.75)
    b.hello("new", "B", "controller")
    b.query("new", "write", field="2", value=0, check=dict(value=0, stagedDirty=True, submittedCount=1))
    b.read("b", 0, 1)
    b.read("watch", 0.25, 1)
    b.query("watch", "status")
    yield b

    b = Batch("invalid")
    for key, value, reason in (("protocol", 2, "protocol"), ("version", 2, "version"),
                               ("signature", "f" * 16, "signature"), ("BuildId", "f" * 64, "build"),
                               ("digest", "f" * 64, "digest"),
                               ("developmentDigest", "f" * 64, "development_digest")):
        b.hello("bad" + key, error="incompatible/" + reason, **{key: value})
    b.hello("a", role="controller")
    b.query("a", "describe", "unsupported/undeclared_type", typeGuid="f" * 16)
    b.query("a", "describe")
    for error, override in (
        ("stale/runtime", dict(RuntimeId=999)),
        ("stale/runtime", dict(generation=999)),
        ("stale/build", dict(BuildId="f" * 64)),
        ("stale/catalog", dict(ContentRevision=1, MountGeneration=1)),
        ("stale/object", dict(object={"owner": "18446744073709551615"})),
        ("stale/object", dict(object={"slot": 99})),
        ("stale/object", dict(object={"generation": 99})),
        ("unsupported/undeclared_type", dict(typeGuid="f" * 16)),
    ):
        b.query("a", "write", error, field="2", value=0.25, **override)
    for field, error in (("1", "denied/field_read_only"), ("3", "denied/field_read_only"),
                         ("4", "invalid/retired_field"), ("99", "invalid/undeclared_field")):
        b.query("a", "write", error, field=field, value=0.25)
    for bits in ("7f800000", "ff800000", "7fc00000"):
        b.query("a", "write", "invalid/nonfinite", field="2", valueHex=bits)
    b.query("a", "write", "invalid/out_of_range", field="2", value=-0.25)
    b.read("a", 1)
    b.read("a", texture, field="1")
    b.query("a", "write", field="2", value=0.25)
    b.read("a", 0.25, 1)
    yield b

    for mode, error in (("unregistered", "unsupported/not_registered"), ("starting", "unavailable/not_ready")):
        b = Batch(mode, fixture=mode)
        b.hello("a", role="controller")
        b.query("a", "describe", error)
        b.query("a", "status")
        for op, data in (("read", {}), ("write", {"value": 0.25})):
            b.query("a", op, error, field="2", object=dict(owner="1", slot=1, generation=1), **data)
        b.hello("b", "B")
        b.query("b", "describe")
        b.read("b", 1)
        yield b

    b = Batch("missing", fixture="missing")
    b.hello("a")
    b.read("a", dict(guid="17", localId=None, localIdState="missing"), field="1")
    b.hello("b", "B")
    b.read("b", texture, field="1")
    yield b

    b = Batch("dirty", fixture="dirty")
    b.hello("a", role="controller")
    b.read("a", 1, dirty=True)
    b.query("a", "write", "conflict/dirty", field="2", value=0.25)
    b.read("a", 1, dirty=True)
    b.read("a", 0, field="3", dirty=True)
    yield b

    b = Batch("reused", fixture="reused")
    b.hello("a", role="controller")
    b.query("a", "read", "stale/object", field="2", object={"generation": 1})
    b.query("a", "write", "stale/object", field="2", object={"generation": 1}, value=0.75)
    b.read("a", 1)
    b.query("a", "write", field="2", value=0.25)
    b.read("a", 0.25, 1)
    yield b

    b = Batch("capacity")
    for i in range(8):
        b.hello(f"s{i}")
    b.hello("overflow", error="capacity/sessions")
    b.query("s0", "disconnect")
    b.hello("replacement", role="controller")
    b.query("s0", "status", "stale/session")
    b.read("replacement", 1)
    yield b


def cross_target(run):
    """Use the exact identities returned by one live process, independent of the CLI decoder."""
    wire = (run.work / "v03/wire.txt").read_bytes().splitlines()
    replies = list(map(json.loads, (run.work / "v03/host.jsonl").read_bytes().splitlines()))
    old = next(line for line, r in zip(wire, replies, strict=True)
               if r["op"] == "write" and r.get("value") == 0.25)
    args = [str(run.work / "dev/nova_session_host.exe"), "--local-session", "--allow-write"]
    with ((run.logs / "cross.stdin").open("wb") as sent,
          (run.logs / "cross.stdout").open("wb") as received,
          (run.logs / "cross.stderr").open("wb") as err,
          subprocess.Popen(args, cwd=run.work, env=run.env, stdin=subprocess.PIPE,
                           stdout=subprocess.PIPE, stderr=err) as host):
        def send(line, result="ok", reason="none", **fields):
            sent.write(line + b"\n")
            host.stdin.write(line + b"\n")
            host.stdin.flush()
            data = host.stdout.readline()
            received.write(data)
            reply = json.loads(data)
            expect(reply, dict(result=result, reason=reason, **fields), "cross")
            require(result == "ok" or "value" not in reply, "rejected cross-target access returned data")
            return reply

        def query(client, request, op, target, obj):
            return (f"Q {client['session']} {request} {target['RuntimeId']} {target['generation']} "
                    f"{client['BuildId']} - - {op} {client['typeGuid']} {obj['owner']} {obj['slot']} "
                    f"{obj['generation']} 2" + (" 3e800000" if op == "write" else "")).encode()

        timer = threading.Timer(90, host.kill)
        timer.start()
        try:
            a = send(wire[0], target="A", role="controller")
            b = send(wire[2], target="B", role="observer")
            send(old, "stale", "session", session="", FrameId=None)
            send(query(a, 1, "write", b, b["object"]), "stale", "runtime")
            send(query(a, 2, "write", a, b["object"]), "stale", "object")
            send(query(a, 3, "read", a, a["object"]), value=1, dirty=False, submittedCount=0)
            send(query(a, 4, "write", a, a["object"]), value=0.25, dirty=False, submittedCount=1)
            send(query(b, 1, "read", b, b["object"]), value=1, dirty=False, submittedCount=0)
            host.stdin.close()
            require(host.wait() == 0 and not host.stdout.read(), "cross-target cleanup failed")
        finally:
            timer.cancel()
            if host.poll() is None:
                host.kill()
    with (run.work / "commands.jsonl").open("a", encoding="utf-8") as out:
        print(json.dumps(dict(argv=args, pid=host.pid, exit=host.returncode, log="cross.{stdin,stdout,stderr}")),
              file=out)
    return host.pid


def preflight(run):
    """Invalid input must not launch a host or execute the earlier part of the batch."""
    dev = run.work / "dev"
    cases = {}

    def reject(name, manifest, requests, stage, reason):
        out = run.work / name
        result = invoke(run, name, cli_args(run.work, requests, out, manifest), code=2)
        summary = read(out / "summary.json")
        expect(summary, dict(ok=False, pid=None, exitCode=None, responses=0), name)
        expect(summary["error"], dict(stage=stage, reason=reason), name)
        require(not result.stdout and json.loads(result.stderr) == summary["error"], "wrong error: " + name)
        cases[name] = summary["error"]

    sample = Batch("sample")
    sample.hello("a")
    requests = sample.save(run.work)
    for key, (name, _) in DEPLOYED.items():
        dest = run.work / ("tampered-" + key)
        dest.mkdir()
        for filename in ("manifest.json", *(v[0] for v in DEPLOYED.values())):
            shutil.copyfile(dev / filename, dest / filename)
        with (dest / name).open("ab") as stream:
            stream.write(b" ")
        reject("reject-" + key, dest / "manifest.json", requests, "manifest", "digest_mismatch")
    # Even if the changed description has a matching file digest, its public binding must agree.
    dest = run.work / "mismatched"
    shutil.copytree(run.work / "tampered-developmentDescription", dest)
    data = read(dest / "halo_dev.json")
    data["digest"] = "f" * 64
    write_json(dest / "halo_dev.json", data)
    manifest = read(dest / "manifest.json")
    manifest["developmentDigest"] = digest(dest / "halo_dev.json")
    write_json(dest / "manifest.json", manifest)
    reject("reject-schema", dest / "manifest.json", requests, "manifest", "schema_mismatch")
    for reason, request in (
        ("unknown_operation", dict(op="unsupported_bad_op")),
        ("invalid_identity", dict(op="read", session="a", request=2**53, field="2")),
        ("unknown_attribute", dict(op="write", session="a", request=1, field="2", value=0.25, authorized=True)),
    ):
        bad = run.work / (reason + ".jsonl")
        bad.write_bytes(requests.read_bytes() + json.dumps(request).encode() + b"\n")
        reject("reject-" + reason, dev / "manifest.json", bad, "request", reason)
    return cases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--vs-root", type=Path, help="Absolute path to an unregistered VS 2022 v143 installation")
    args = parser.parse_args()
    sdk, work = args.sdk.resolve(strict=True), args.out.resolve()
    require(args.out.is_absolute() and not work.is_relative_to(ROOT) and not work.is_relative_to(sdk),
            "choose a fresh absolute directory outside the source and SDK trees")
    work.mkdir(parents=True)
    inputs = snapshot(work, sdk)
    run = Run(work, vs_root=args.vs_root)
    configure(run, "mix-dev", "dev", "ship", "Local inspection requires the development NovaHalo SDK")
    configure(run, "mix-ship", "ship", "dev", "The shipping host requires the shipping NovaHalo SDK")
    artifacts = {p: build(run, p) for p in ("ship", "dev")}
    manifest, schema = deployment(work)
    direct(run, manifest)
    rejected = preflight(run)
    batches = {}
    for batch in scenarios():
        batches[batch.name] = exercise(run, batch, manifest, schema)
        print(batch.name, batches[batch.name]["replies"], flush=True)
    cross_pid = cross_target(run)
    require(all(digest(ROOT / p) == inputs[p] == digest(work / "source" / p) for p in SOURCES),
            "source changed during run")
    require(digest(sdk / "files.json") == inputs["sdk/files.json"], "SDK index changed during run")
    for name in ("runtime", "dev", "ship"):
        require(inventory(sdk / name) == inventory(work / "sdk" / name) == read(sdk / "files.json")[name],
                f"{name} changed during run")
    require((manifest, schema) == deployment(work), "live inspection altered deployment files")
    summary = dict(task="LBDEV-01", platform="Windows x64 MSVC Release headless", run=work.name,
                   inputs=inputs, artifacts=artifacts, manifest=manifest, preflight=rejected, batches=batches,
                   crossTargetPID=cross_pid,
                   replies=sum(x["replies"] for x in batches.values()),
                   rejected=sum(x["rejected"] for x in batches.values()),
                   commands=digest(work / "commands.jsonl"), logs=inventory(run.logs))
    write_json(work / "summary.json", summary)
    print("PASS", work, summary["replies"], "CLI replies,", summary["rejected"], "refusals")


if __name__ == "__main__":
    main()
