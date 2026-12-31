"""Replay a pinned desktop site in an empty profile, or check an existing capture offline."""
import argparse
from collections import Counter
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import secrets
import subprocess
import threading
import time

import run


SCRIPT = Path(__file__).with_suffix(".js")
SCORE, INDEX = "/scores.json", "/files.json"
ORIGINAL = "67687383f7da72a8d5f4c7fb2285de0f4dfd9ebfb76e878d7eaf3f631609d54c"
FLAGS = ["--no-first-run", "--no-default-browser-check", "--disable-extensions",
         "--disable-background-networking", "--disable-gpu", "--no-proxy-server",
         "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1"]


def sha(data):
    return sha256(data).hexdigest()


def plan(baseline):
    # Identical first three reads. The worker, not the test page, decides whether to fetch.
    for edit in ("keep", "delete", "keep"):
        yield dict(file=SCORE, edit=edit, mode="online", read=SCORE)
    if not baseline:
        for file in (SCORE, INDEX):
            for edit in ("delete", "corrupt"):
                # Reading a dependent file must also revalidate the cached index.
                yield dict(file=file, edit=edit, mode="wrong", read=SCORE)
                for mode in ("503", "online", "503"):
                    yield dict(file=file, edit="keep", mode=mode, read=file)


def response(files, path, mode):
    if mode == "503":
        return 503, b""
    if mode == "wrong":
        wrong = b"[0,0,0,0]"
        if path == INDEX:
            catalog = json.loads(files[INDEX])
            catalog["scores.json"] = sha(wrong)
            wrong = json.dumps(catalog, sort_keys=True, separators=(",", ":")).encode()
        return 200, wrong
    return 200, files[path]


def site(source, pin, baseline):
    original = run.verify_run(source, pin)
    root = source / "install/site"
    files = {"/" + name: (root / name).read_bytes() for name in run.snapshot(root)}
    run.require(sha(files[INDEX]) == original["site"] and json.loads(files[INDEX]) ==
                {p[1:]: sha(b) for p, b in files.items() if p != INDEX}, "different installation")
    run.require((sha(files["/worker.js"]) == ORIGINAL) == baseline, "wrong worker for expected outcome")
    return files


def header(files, pin, baseline):
    return dict(pin=pin, site=sha(files[INDEX]), worker=sha(files["/worker.js"]), baseline=baseline,
                js=run.digest(SCRIPT), py=run.digest(Path(__file__)))


def capture(files, initial, out, chrome):
    profile = out / "profile"
    profile.mkdir()
    control = "/control/" + secrets.token_hex(16)
    page = (b'<!doctype html><meta charset=utf-8><link rel=icon href="data:,"><script>' +
            SCRIPT.read_bytes() + b"</script>")
    done, lock = threading.Event(), threading.Lock()
    steps = plan(initial["baseline"])
    current = None

    def record(action, **fields):
        with lock, (out / "events.jsonl").open("a", encoding="utf-8") as f:
            print(json.dumps(dict(action=action, ns=time.monotonic_ns(), **fields)), file=f)

    class Host(BaseHTTPRequestHandler):
        timeout = 2

        def log_message(self, fmt, *args):
            pass

        def reply(self, code, body=b"", mime="application/json"):
            self.send_response(code)
            self.send_header("Content-Type", mime)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.headers.get_all("Host") != [address]:
                return self.reply(400)
            if self.path == control:
                return self.reply(200, page, "text/html")
            path = "/worker.js" if self.path == "/worker.js?pin=" + initial["site"] else self.path
            if path not in files:
                record("unexpected")
                return self.reply(404)
            mode = current["mode"] if current and current["file"] == path else "online"
            status, body = response(files, path, mode)
            record("get", path=self.path, status=status, sha=sha(body))
            self.reply(status, body, "text/javascript" if path.endswith(".js") else "application/octet-stream")

        def do_POST(self):
            nonlocal current
            size = int(self.headers.get("Content-Length", 0))
            if (self.path != control or self.headers.get_all("Host") != [address] or
                    self.headers.get_all("Origin") != ["http://" + address] or not 0 < size <= 65536):
                return self.reply(400)
            item = json.loads(self.rfile.read(size))
            record("report", data=item)
            current = None if item["event"] == "error" else next(steps, None)
            self.reply(200, json.dumps(current).encode())
            if current is None:
                done.set()

    record("start", **initial)
    with ThreadingHTTPServer(("127.0.0.1", 0), Host) as server:
        address = f"127.0.0.1:{server.server_port}"
        args = [chrome, *FLAGS, f"--user-data-dir={profile}",
                f"--app=http://{address}{control}#{initial['site']}"]
        with (out / "browser.log").open("xb") as log, subprocess.Popen(args, stdout=log, stderr=log) as proc:
            thread = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
            try:
                record("launch", address=address, pid=proc.pid, chrome=run.digest(chrome), flags=args[1:-2])
                thread.start()
                run.require(done.wait(40), "no final receipt")
            finally:
                if proc.poll() is None:
                    proc.terminate()
                proc.wait(timeout=10)
                if thread.is_alive():
                    server.shutdown()
                    thread.join()
    record("end")


def validate(rows, files, initial):
    def same(a, b, message):
        run.require(run.identity(a) == run.identity(b), message)

    times = [r["ns"] for r in rows]
    run.require(all(type(t) is int and t > 0 for t in times) and times == sorted(times), "event clocks")
    events = [{k: v for k, v in r.items() if k != "ns"} for r in rows]
    same(events[0], dict(action="start", **initial), "source or probe drift")
    launch = events[1]
    run.require(launch["action"] == "launch" and launch["flags"] == FLAGS and
                re.fullmatch(r"127\.0\.0\.1:[1-9]\d{0,4}", launch["address"]) and
                int(launch["address"].split(":")[1]) <= 65535 and type(launch["pid"]) is int and
                launch["pid"] > 0 and re.fullmatch("[0-9a-f]{64}", launch["chrome"]), "desktop launch")
    worker = "/worker.js?pin=" + initial["site"]
    hashes = {k: sha(v) for k, v in files.items()}
    preload = [dict(action="get", path=p, status=200, sha=h)
               for p, h in {**hashes, worker: initial["worker"]}.items()]
    index = 2 + len(preload)
    run.require(Counter(map(run.identity, events[2:index])) == Counter(map(run.identity, preload)), "preload")
    ready = events[index]["data"]
    ua = ready["ua"]
    run.require("Windows" in ua and "Chrome/" in ua and "Headless" not in ua, "desktop Chrome required")
    same(events[index], dict(action="report", data=dict(event="ready", ua=ua, worker=worker, keys=sorted(files))),
         "worker or cache keys")
    state = hashes.copy()
    expected = []
    reads = fetches = refusals = 0
    for step in plan(initial["baseline"]):
        reads += 1
        path, mode = step["file"], step["mode"]
        before = state[path]
        prior = {"keep": before, "delete": None, "corrupt": sha(b"damaged")}[step["edit"]]
        miss = prior != hashes[path]
        if miss and not initial["baseline"]:
            status, body = response(files, path, mode)
            expected.append(dict(action="get", path=path, status=status, sha=sha(body)))
            fetches += 1
        if miss and (initial["baseline"] or mode != "online"):
            result = dict(error="TypeError")
            state[path] = prior
            refusals += 1
        else:
            result = dict(status=200, sha=hashes[step["read"]])
            state[path] = hashes[path]
        expected.append(dict(action="report", data=dict(event="read", **step, before=before, prior=prior,
                                                       result=result, after=state[path])))
    same(events[index + 1:], [*expected, dict(action="end")], "unexpected response, cache state or origin request")
    return dict(**initial, browser=ua, files=len(files), reads=reads, fetches=fetches, refusals=refusals,
                restored=state == hashes)


def verify(source, pin, baseline, out, replay):
    files = site(source, pin, baseline)
    log = out / "events.jsonl"
    run.require(run.digest(log) == replay, "event pin")
    result = validate(run.read_rows(log), files, header(files, pin, baseline))
    run.require(run.digest(log) == replay, "changed log")
    return dict(events=replay, **result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--pin", required=True, help="independent SHA-256 of source events.jsonl")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--expect", choices=("baseline", "repair"), required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--chrome", type=Path)
    mode.add_argument("--replay", help="independent SHA-256 of probe events.jsonl")
    args = parser.parse_args()
    source, out = args.source.resolve(strict=True), args.out.resolve()
    baseline = args.expect == "baseline"
    if args.chrome:
        chrome = args.chrome.resolve(strict=True)
        run.require(all(not out.is_relative_to(p) for p in (run.ROOT, source, chrome.parent)), "external output only")
        files = site(source, args.pin, baseline)
        out.mkdir(parents=True)
        capture(files, header(files, args.pin, baseline), out, chrome)
        args.replay = run.digest(out / "events.jsonl")
    result = verify(source, args.pin, baseline, out, args.replay)
    if args.chrome:
        with (out / "result.json").open("x", encoding="utf-8") as f:
            print(json.dumps(result, indent=2), file=f)
    else:
        run.require(run.identity(result) == run.identity(json.loads((out / "result.json").read_bytes())),
                    "different result")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
