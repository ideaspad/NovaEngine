"""PLRISK-02: issue once, then exercise the Web host on one Chrome origin."""
import argparse
from contextlib import contextmanager
from hashlib import sha256
import json
from pathlib import Path
from queue import Empty, Queue
import secrets
import shutil
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from evidence import ACTIONS, FLAGS, check_frame, run, script, script_pins, verify

PAGE = (b'<!doctype html><meta charset=utf-8><base href="/"><link rel=icon href="data:,">'
        b'<pre id="status"></pre><script type="module">' + script("challenge.js") + b"</script>")


@contextmanager
def private_profile(out):
    folder = tempfile.TemporaryDirectory(dir=out, prefix="profile-")
    try:
        yield folder.name
    finally:
        # Chrome's utility processes can still own cache files on Windows
        # for a short time after the parent process has exited.
        deadline = time.monotonic() + 15
        while True:
            try:
                folder.cleanup()
                break
            except OSError as exc:
                if getattr(exc, "winerror", None) not in (5, 32, 145) or time.monotonic() >= deadline:
                    raise
                time.sleep(0.25)


def exercise(client, issuer, chrome, port, headless):
    token, events = secrets.token_hex(16), Queue()
    trace = script_pins()
    expected = iter(ACTIONS)
    mode = None

    class Host(run.handler(client, token, events)):
        def do_GET(self):
            if self.headers.get_all("Host") != [f"127.0.0.1:{self.server.server_port}"]:
                return self.reply(400)
            if self.path == "/control/challenge":
                return self.reply(200, PAGE, "text/html; charset=utf-8")
            if self.path == "/scores.json" and mode:
                status, data = {
                    "missing": (503, b""),
                    "wrong": (200, b"[0,0,0,0]"),
                    "repair": (200, (client.site / "scores.json").read_bytes())
                }[mode]
                client.record("response", mode=mode, status=status, sha=sha256(data).hexdigest())
                return self.reply(status, data, "application/json")
            super().do_GET()

    def collect(last):
        nonlocal mode
        while True:
            try:
                data, done = events.get(timeout=120)
            except Empty as exc:
                raise RuntimeError(f"No {last} in 120 s. See browser.log and events.jsonl.") from exc
            try:
                client.record("browser", report=data)
                name = data["event"]
                print(name, data.get("name", ""), data.get("label", ""), flush=True)
                if name == "failure":
                    raise RuntimeError(data["message"])
                step = next(expected, None)
                run.require(name == step, f"Expected {step}, received {name}: {data.get('error', '')}")
                if name == "first":
                    run.require(data["receipt"]["site"] == client.pin, "first site")
                    check_frame(data["receipt"]["result"], client.manifests["A"], 1)
                    client.updates(issuer)
                    # A fresh signed identity for a separate failed revocation.
                    extra = client.packages / "B5"
                    shutil.copytree(client.packages / "B", extra)
                    client.sign(issuer, extra, client.manifests["B"] | dict(version="B5"))
                    client.record("extended", files=run.snapshot(client.packages))
                if name == "source":
                    mode = data["label"]
                if name == "cached":
                    mode = None
                if name == last:
                    break
            finally:
                done.set()

    flags = FLAGS + (["--headless=new"] if headless else [])
    process = None
    with private_profile(client.out) as profile, \
            (client.out / "browser.log").open("xb") as log:
        try:
            with run.serving(port, Host):
                url = f"http://127.0.0.1:{port}/control/challenge#{token}.{client.pin}"
                process = subprocess.Popen([chrome, *flags, f"--user-data-dir={profile}", url],
                                           cwd=client.out, env=client.env, stdout=log, stderr=log)
                client.record("launched", browser=str(chrome), browserDigest=run.digest(chrome),
                              pid=process.pid, port=port, flags=flags, scripts=trace, headless=headless)
                collect("disconnect")
            client.record("closed", port=port)
            time.sleep(20)
            client.record("reopen", port=port)
            with run.serving(port, Host):
                collect("offline")
        finally:
            if process is not None and process.poll() is None:
                process.terminate()
                process.wait(timeout=20)
    run.require(not Path(profile).exists(), "profile cleanup")
    run.require(script_pins() == trace, "driver changed")
    run.require(all(run.digest(run.ROOT / k) == v for k, v in client.inputs.items()), "source changed")
    client.record("end")


def capture(kit, chrome, port, out, headless):
    run.require(1024 <= port <= 65535 and chrome.is_file(), "Chrome executable and booked port required")
    run.require(not any(out.is_relative_to(p) for p in (run.ROOT, kit, chrome.parent)), "external output only")
    out.mkdir(exist_ok=False)
    with (out / "build.log").open("x", encoding="utf-8") as log, \
            (out / "stderr.log").open("x", encoding="utf-8") as errors:
        client = run.Client(out, log, errors, kit)
        client.env["NuGetAudit"] = "false"
        with run.boot.pipe([client.prepare()], out, client.env, errors, 1800) as issuer:
            client.client(issuer)
            exercise(client, issuer, chrome, port, headless)
    pin = run.digest(out / "events.jsonl")
    print("events", pin, flush=True)
    print(json.dumps(verify(out, pin, headless), indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("kit", "chrome", "out"):
        parser.add_argument("--" + arg, required=True, type=lambda value: Path(value).resolve())
    parser.add_argument("--port", required=True, type=int)
    parser.add_argument("--headless", action="store_true", help="Diagnostic run only")
    capture(**vars(parser.parse_args()))
