"""One isolated desktop Chrome --window instance per Web context.

with Web(build, fixtures, 'dev', run, chrome, port, out) as game:
    response = game.exchange('HELLO 2 ' + run + ' control')
    # Drive protocol v2 until the game stops before leaving the context.
Shipping runs --play to completion, without a control channel.
For updates use branch="AB" or "PQ", optionally with read_only=True.
The matching shipping launch takes branch="A". Empty branch keeps the original sample.
"""

from collections import Counter
import hashlib
from http.server import ThreadingHTTPServer
import json
import math
from pathlib import Path
import re
import shutil
import sys
import threading
import time
from types import SimpleNamespace

# Reuse desktop launch, PID-scoped cleanup and pinned GETs.
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "resources"))
from graphics import browser as desktop
from run_isolated import digest, inventory, read, require, write


JS, WASM = "nova_trace_app.js", "nova_trace_app.wasm"
REQUEST_LIMIT, RESPONSE_LIMIT = 2048, 65536

CONTROL = r"""
let queued = null, busy = false, outstanding = null, eof = false;
function readOnlyDetach(line, text) {
    if (plan.argv[0] !== '--update-read') return false;
    const fields = line.split(' ');
    if (fields.length !== 10 || fields[0] !== 'Q' || fields[9] !== 'detach') return false;
    const reply = JSON.parse(text);
    return reply.protocol === 2 && reply.result === 'ok' && reply.role === 'read' &&
           reply.session === fields[1] && reply.seq === fields[2] &&
           reply.run === plan.argv[1] && reply.run === fields[3] &&
           String(reply.id) === fields[4] && String(reply.generation) === fields[5];
}
// An async failure belongs to the host. Its next RAF must stop and drain
// before onExit publishes anything, even when the last reply is still in flight.
function transportError(error) {
    receipt.error ??= String(error);
}
options.novaReceive = () => {
    if (receipt.error) throw Error(receipt.error);
    if (eof) return false;
    if (queued) {
        outstanding = queued;
        queued = null;
        return outstanding.line;
    }
    if (!busy && !outstanding && !exiting) {
        busy = true;
        pending = post('/receive', '', true).then(command => {
            if (command !== null && (!Number.isSafeInteger(command.id) || command.id <= 0 ||
                                     typeof command.line !== 'string')) throw Error('invalid command envelope');
            queued = command;
            busy = false;
        }).catch(transportError);
    }
    return null;
};
options.novaReply = text => {
    if (busy || !outstanding || typeof text !== 'string') {
        transportError('orphan host reply');
        throw Error(receipt.error);
    }
    busy = true;
    const {id, line} = outstanding;
    outstanding = null;
    pending = post('/reply/' + id, text).then(() => {
        ++receipt.replies;
        // Only the read-only update host accepts EOF. Wait for the server's
        // acknowledgement before closing the stream on the next RAF.
        eof = readOnlyDetach(line, text);
        busy = false;
    }).catch(transportError);
};
"""

PAGE = r"""<!doctype html><meta charset="utf-8"><title>Nova trace</title>
<canvas id="canvas" width="64" height="32"></canvas><script>
'use strict';
const canvas = document.getElementById('canvas');
const receipt = {agent:navigator.userAgent, start:Date.now(), contexts:[], events:[],
                 stdout:[], stderr:[], replies:0};
let exiting = false, pending = Promise.resolve();
async function post(path, body, json = false) {
    const controller = new AbortController();
    let timer;
    const deadline = new Promise((_, reject) => {
        timer = setTimeout(() => {
            reject(Error(path + ' timeout'));
            controller.abort();
        }, 6000);
    });
    try {
        const exchange = fetch(path, {method:'POST', body, mode:'same-origin', cache:'no-store',
                                      signal:controller.signal}).then(response => {
            if (!response.ok) throw Error(path + ' HTTP ' + response.status);
            if (json) return response.json();
        });
        return await Promise.race([exchange, deadline]);
    } finally {
        clearTimeout(timer);
    }
}
async function finish(code) {
    if (exiting) return;
    exiting = true;
    await pending;
    receipt.code = code;
    receipt.end = Date.now();
    await post('/complete', JSON.stringify(receipt));
}
function fail(error) {
    receipt.error = String(error);
    finish(null);
}
window.addEventListener('error', event => fail(event.message));
window.addEventListener('unhandledrejection', event => fail(event.reason));
for (const name of ['webglcontextlost','webglcontextrestored']) {
    canvas.addEventListener(name, event => receipt.events.push({
        type:event.type, trusted:event.isTrusted && event.target === canvas,
        line:receipt.stdout.length, time:performance.now()
    }));
}
const getContext = canvas.getContext;
canvas.getContext = function(...args) {
    const gl = getContext.apply(this, args);
    if (gl instanceof WebGL2RenderingContext && !gl.isContextLost()) {
        const debug = gl.getExtension('WEBGL_debug_renderer_info');
        receipt.contexts.push({
            version:gl.getParameter(gl.VERSION),
            renderer:debug ? gl.getParameter(debug.UNMASKED_RENDERER_WEBGL) : '',
            width:gl.drawingBufferWidth, height:gl.drawingBufferHeight
        });
    }
    return gl;
};
async function load(path, pin) {
    const response = await fetch(path, {cache:'no-store'});
    if (!response.ok) throw Error('load ' + path + ' HTTP ' + response.status);
    const bytes = new Uint8Array(await response.arrayBuffer());
    const hash = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
    if (Array.from(hash, x => x.toString(16).padStart(2, '0')).join('') !== pin)
        throw Error('digest mismatch ' + path);
    return bytes;
}
async function start() {
    const plan = await (await fetch('plan.json')).json();
    Object.assign(receipt, {argv:plan.argv, artifacts:plan.artifacts});
    const script = document.createElement('script');
    script.src = 'nova_trace_app.js';
    const hex = plan.artifacts['nova_trace_app.js'];
    script.integrity = 'sha256-' + btoa(String.fromCharCode(...hex.match(/../g).map(x => parseInt(x,16))));
    await new Promise((ok, bad) => {
        script.onload = ok;
        script.onerror = () => bad(Error('script load failed'));
        document.head.appendChild(script);
    });
    const options = {
        canvas, noInitialRun:true, noExitRuntime:false,
        wasmBinary:await load('nova_trace_app.wasm', plan.artifacts['nova_trace_app.wasm']),
        print:s => receipt.stdout.push(s), printErr:s => receipt.stderr.push(s),
        onAbort:fail, onExit:finish
    };
    /*CONTROL*/
    const app = await NovaTraceApp(options);
    for (const [path, pin] of Object.entries(plan.files)) {
        app.FS.mkdirTree('/' + path.slice(0, path.lastIndexOf('/')));
        app.FS.writeFile('/' + path, await load(path, pin));
    }
    app.callMain(plan.argv.slice());
}
start().catch(fail);
</script>"""


def copy_file(root, site, name, pin):
    source = root / name
    require(source.resolve(strict=True) == source and digest(source) == pin, f"changed input {source}")
    target = site / name
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)
    require(digest(target) == pin, f"copy mismatch {name}")


def stage(build, fixtures, profile, run, site, loss=False, *, branch="", read_only=False):
    ship = profile == "ship"
    require(profile in ("dev", "fault", "ship") and branch in (("", "A") if ship else ("", "AB", "PQ")),
            "invalid profile or update branch")
    require(isinstance(read_only, bool) and (not read_only or branch in ("AB", "PQ")),
            "read-only launch requires a development or fault update branch")
    require(not loss or (profile == "fault" and not branch), "loss requires the original fault sample")
    result = read(build / "results.json")
    require(result["mode"] == "WebGL2" and result["executed"] is False, "expected Web SDK build")
    for key in ("inputs", "tools", "sdk"):
        require(digest(build / (key + ".json")) == result[key], f"changed {key} manifest")
    artifacts = result["applications"][profile]
    require(set(artifacts) == {JS, WASM}, "missing application")
    for name, pin in artifacts.items():
        copy_file(build / ("build-" + profile), site, name, pin)
    with (site / WASM).open("rb") as file:
        require(file.read(8) == b"\0asm\1\0\0\0", "wrong WebAssembly header")

    summary = read(fixtures / "summary.json")
    require(summary["argv"] == digest(fixtures / "argv.json"), "changed arguments")
    groups = read(fixtures / "argv.json")
    if ship:
        argv = ["--play"]
    elif branch:
        argv = ["--update-read" if read_only else "--update", run]
    else:
        argv = ["--trace-loss" if loss else "--trace", run]
    files = {}
    root = fixtures / "out"
    for name in branch or ("A" if ship else "AM"):
        key = ("s" if ship else "d") + "/web/" + name
        group = groups[key]
        expected = [key, "web", "shipping" if ship else "development", "3" if ship else "1"]
        require(len(group) == 6 and group[:4] == expected, f"wrong arguments {key}")
        items = {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"}
        if not ship:
            items.add("sources.json")
        require({f.name for f in (root / key).iterdir()} == items, f"unexpected files {key}")
        for item in sorted(items):
            path = key + "/" + item
            files[path] = summary["files"][path]
            copy_file(root, site, path, files[path])
        delivery = read(site / key / "delivery.json")
        require([key, delivery["target"], delivery["profile"], str(delivery["abi"]),
                 delivery["compatibility"], files[key + "/delivery.json"]] == group, f"wrong delivery {key}")
        require(("sourceMap" in delivery) != ship, "source map profile mismatch")
        entries = [delivery["catalog"], *delivery["packs"].values()]
        if not ship:
            entries.append(delivery["sourceMap"])
        require({d["file"] for d in entries} == items - {"delivery.json"} and
                all(files[key + "/" + d["file"]] == d["sha256"] for d in entries), f"bad contents {key}")
        argv.extend(group)
    plan = dict(argv=argv, files=files, artifacts=artifacts)
    write(site / "plan.json", plan)
    (site / "index.html").write_text(PAGE.replace("/*CONTROL*/", "" if ship else CONTROL), encoding="utf-8")
    return plan


def decode(body):
    def unique(items):
        value = dict(items)
        require(len(value) == len(items), "duplicate JSON key")
        return value

    def number(token):
        value = float(token)
        require(math.isfinite(value), "nonfinite number")
        return value

    require(body and b"\n" not in body and b"\r" not in body, "expected one JSON line")
    obj = json.loads(body.decode("utf-8"), object_pairs_hook=unique, parse_float=number, parse_constant=number)
    require(isinstance(obj, dict), "expected JSON object")
    return obj


class Channel:
    """One request in flight. A timeout invalidates the stream, never retry implicitly."""

    def __init__(self, path, enabled, *, capture=False):
        self.enabled = enabled
        self.capture = capture
        self.path = path
        path.touch(exist_ok=False)
        self.changed = threading.Condition()
        self.done = threading.Event()
        self.cancelled = False
        self.ready = False
        self.issued = self.replies = 0
        self.pending = self.sent = self.answer = None

    def cancel(self):
        # Reject pending and future commands, but leave /complete available.
        # Only actual completion or bounded cleanup may close the window.
        with self.changed:
            self.cancelled = True
            self.changed.notify_all()

    def close(self):
        with self.changed:
            self.done.set()
            self.changed.notify_all()

    def receive(self):
        with self.changed:
            require(self.enabled and self.sent is None, "control unavailable")
            self.ready = True
            self.changed.notify_all()
            self.changed.wait_for(lambda: self.pending or self.cancelled or self.done.is_set(), 2)
            require(not self.cancelled, "channel cancelled")
            if self.done.is_set() or not self.pending:
                return None
            self.sent, self.pending = self.pending, None
            return self.sent

    def reply(self, serial, body):
        with self.changed:
            require(self.enabled and not self.cancelled and not self.done.is_set()
                    and self.sent and self.sent["id"] == serial,
                    "unmatched response")
            require(len(body) <= RESPONSE_LIMIT, "overlong response")
            answer = decode(body)
            record = dict(id=serial, request=self.sent["line"], response=answer,
                          elapsedMs=(time.monotonic() - self.started) * 1000)
            if self.capture:
                record["responseRaw"] = body.decode("utf-8")
            with self.path.open("a", encoding="utf-8") as file:
                file.write(json.dumps(record, allow_nan=False) + "\n")
            self.answer, self.sent = answer, None
            self.replies += 1
            self.changed.notify_all()

    def exchange(self, line, timeout):
        require(isinstance(line, str) and 0 < len(line) <= REQUEST_LIMIT and line.isascii()
                and line.isprintable(), "invalid command line")
        with self.changed:
            require(self.enabled and self.ready and not self.cancelled and not self.done.is_set(), "control unavailable")
            require(self.pending is None and self.sent is None and self.answer is None, "another exchange pending")
            self.issued += 1
            self.started = time.monotonic()
            self.pending = dict(id=self.issued, line=line)
            self.changed.notify_all()
            if not self.changed.wait_for(lambda: self.answer is not None or self.cancelled or self.done.is_set(), timeout):
                self.cancel()
                raise TimeoutError(f"no response for transport {self.issued}")
            require(self.answer is not None, "application stopped before responding")
            answer, self.answer = self.answer, None
            return answer


def handler(site, files, traffic, channel, raw):
    # The shared handler samples the clock before hashing the response. A
    # concurrent favicon GET can finish first. Timestamp publication itself
    # while holding the common lock, after both digests and before sending.
    publication = threading.Lock()

    class Requests(threading.local):
        def append(self, row):
            if channel.capture and row["method"] == "POST":
                row.update(bodyBytes=len(self.body), bodySha256=hashlib.sha256(self.body).hexdigest())
                self.body = b""
            with publication:
                row["at"] = time.time()
                traffic.append(row)

    requests = Requests()
    base = desktop.handler(site, files, [], requests, channel.done, raw)

    class Handler(base):
        def local(self):
            host = f"127.0.0.1:{self.server.server_port}"
            return (self.headers.get("Host") == host and
                    (self.command == "GET" or self.headers.get("Origin") == "http://" + host))

        def do_GET(self):
            if self.local() and self.path in ("/favicon.ico", *("/" + name for name in files)):
                super().do_GET()
            else:
                self.reply(404)

        def do_POST(self):
            header = self.headers.get("Content-Length", "")
            limit = 1024 * 1024 if self.path == "/complete" else RESPONSE_LIMIT
            if not (self.local() and re.fullmatch("[0-9]{1,7}", header) and int(header) <= limit):
                self.send_error(400)
                return
            self.connection.settimeout(10)
            body = self.rfile.read(int(header))
            if channel.capture:
                requests.body = body
            match = re.fullmatch(r"/reply/([1-9][0-9]{0,8})", self.path)
            try:
                require(len(body) == int(header) and not channel.done.is_set(), "incomplete or late POST")
                if self.path == "/complete":
                    with raw.open("xb") as file:
                        file.write(body)
                    self.reply(204)
                    channel.close()
                elif channel.enabled and self.path == "/receive" and not body:
                    self.reply(200, json.dumps(channel.receive()).encode(), "application/json")
                elif channel.enabled and match:
                    channel.reply(int(match[1]), body)
                    self.reply(204)
                else:
                    self.reply(404)
            except (RuntimeError, ValueError, FileExistsError, RecursionError):
                self.reply(409)

    return Handler


def hardware(context):
    renderer = context["renderer"].strip().lower()
    software = ("swiftshader", "llvmpipe", "lavapipe", "software", "warp", "basic render", "softpipe", "swrast")
    return (context["version"].startswith("WebGL 2.0") and (context["width"], context["height"]) == (64, 32)
            and renderer not in ("", "unknown", "webkit webgl", "angle", "default")
            and not any(token in renderer for token in software))


def validate(row, plan, expect_loss, replies):
    require(not row.get("error"), row.get("error"))
    require(type(row["code"]) is int and row["code"] == 0 and not row["stderr"], "failed host")
    require(row["argv"] == plan["argv"] and row["artifacts"] == plan["artifacts"], "wrong game or argv")
    require(row["end"] >= row["start"] and row["replies"] == replies, "incomplete report")
    require(re.search(r"\bChrome/\d+", row["agent"]), "expected desktop Chrome")
    contexts = row["contexts"]
    require(contexts and all(map(hardware, contexts)) and len({c["renderer"] for c in contexts}) == 1,
            "expected a consistent hardware WebGL2 renderer")
    lines = row["stdout"]
    require(lines.count("browser=start raf=1") == 1 and
            re.fullmatch(r"browser=exit status=0 raf=[1-9]\d*", lines[-1]), "missing host startup or exit")
    expected = ["webglcontextlost", "webglcontextrestored"] if expect_loss else []
    require([e["type"] for e in row["events"]] == expected, "unexpected context events")
    if expect_loss:
        lost, restored = row["events"]
        require(lost["trusted"] is True and restored["trusted"] is True and lost["time"] < restored["time"],
                "missing trusted loss and restoration")
        start, end = lines.index("browser=lost trusted=1"), lines.index("browser=restored trusted=1")
        require(lost["line"] <= start < restored["line"] <= end, "host and context events disagree")


class Web:
    def __init__(self, build, fixtures, profile, run, chrome, port, out, expect_loss=False,
                 *, timeout=300, exchange_timeout=15, branch="", read_only=False):
        require(profile in ("dev", "ship", "fault") and (not expect_loss or profile == "fault"), "wrong profile")
        require(re.fullmatch("[a-f0-9]{16}", run) and int(run, 16), "expected a fresh nonzero 16-hex run")
        require(1 <= port <= 65535 and 1 <= timeout <= 540 and 0 < exchange_timeout <= timeout, "bad port or timeout")
        self.opts = SimpleNamespace(port=port, timeout=timeout, window=True)
        self.chrome = Path(chrome).resolve(strict=True)
        self.exchange_timeout = exchange_timeout
        self.expect_loss = expect_loss
        build, fixtures = Path(build).resolve(strict=True), Path(fixtures).resolve(strict=True)
        self.out = desktop.fresh(Path(out), build, fixtures)
        self.site = self.out / "site"
        self.raw = self.out / "raw.json"
        self.plan = stage(build, fixtures, profile, run, self.site, expect_loss, branch=branch, read_only=read_only)
        self.files = inventory(self.site)
        write(self.out / "site.json", self.files)
        self.channel = Channel(self.out / "exchanges.jsonl", profile != "ship", capture=bool(branch))
        self.traffic = []
        self.summary = dict(target="web", profile=profile, run=run, mode="window", expectLoss=expect_loss,
                            browserExit=None, build=digest(build / "results.json"), site=digest(self.out / "site.json"),
                            fixtures=digest(fixtures / "summary.json"), hardware=False, errors=[],
                            runner=digest(Path(__file__)), launcher=digest(Path(desktop.__file__)))
        if branch:
            self.summary.update(branch=branch, readOnly=read_only, chromePath=str(self.chrome),
                                port=port, userDataDir=str(self.out / "profile"))

    def exchange(self, line: str) -> dict:
        return self.channel.exchange(line, self.exchange_timeout)

    def _launch(self):
        try:
            self.summary["browserExit"] = desktop.launch(self.chrome, self.out, self.opts, self.channel.done)
        except Exception as error:
            self.summary["errors"].append(str(error))
        finally:
            self.channel.close()

    def __enter__(self):
        if self.channel.capture:
            self.summary["chrome"] = digest(self.chrome)
        self.summary["started"] = time.time()
        endpoint = handler(self.site, self.files, self.traffic, self.channel, self.raw)
        self.server = ThreadingHTTPServer(("127.0.0.1", self.opts.port), endpoint)
        self.http = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.browser = threading.Thread(target=self._launch, daemon=True)
        self.http.start()
        try:
            self.browser.start()
            with self.channel.changed:
                if not self.channel.changed.wait_for(lambda: self.channel.ready or self.channel.done.is_set(), 45):
                    raise TimeoutError("no first browser poll or exit")
                require(not self.channel.enabled or self.channel.ready, "game exited before first poll")
            return self
        except BaseException as error:
            self._finish(error)
            raise

    def __exit__(self, kind, error, traceback):
        self._finish(error)

    def _finish(self, error):
        errors = self.summary["errors"]
        if error is not None:
            errors.append(repr(error))
        if error is None and not self.channel.cancelled and not self.channel.done.wait(30):
            errors.append("game did not stop before the deadline")
        if not self.channel.done.is_set():
            self.channel.cancel()
            if not self.channel.done.wait(10):
                errors.append("no host exit after transport cancellation")
        self.channel.close()
        if self.browser.ident is not None:
            self.browser.join(timeout=40)
        self.server.shutdown()
        self.server.server_close()
        self.http.join(timeout=5)
        write(self.out / "requests.json", self.traffic)
        try:
            row = decode(self.raw.read_bytes())
            for key in ("code", "agent", "argv", "artifacts", "contexts", "events", "stdout",
                        "stderr", "replies", "start", "end"):
                self.summary[key] = row.get(key)
            validate(row, self.plan, self.expect_loss, self.channel.replies)
            require(not self.channel.cancelled and self.channel.replies == self.channel.issued and
                    bool(self.channel.replies) == self.channel.enabled, "missing or unexpected exchange")
            self.summary.update(hardware=True, renderer=row["contexts"][0]["renderer"])
        except (RuntimeError, ValueError, TypeError, KeyError, OSError, IndexError) as failure:
            errors.append(str(failure))
        if self.browser.is_alive() or self.summary["browserExit"] != 0:
            errors.append("abnormal browser exit")
        if self.channel.capture:
            try:
                self.summary["pid"] = read(self.out / "lifecycle.json")["pid"]
                require(self.summary["chrome"] == read(self.out / "command.json")["chrome"],
                        "Chrome changed before launch")
            except (KeyError, OSError, RuntimeError, ValueError, TypeError) as failure:
                errors.append(str(failure))
        gets = Counter(r["url"] for r in self.traffic if r["method"] == "GET" and r["status"] == 200)
        if gets != Counter("/" + name for name in self.files) or any(r["status"] >= 400 for r in self.traffic):
            errors.append("HTTP transfers disagree with deployment")
        if inventory(self.site) != self.files:
            errors.append("site changed during run")
        for key, name in (("command", "command.json"), ("lifecycle", "lifecycle.json"), ("raw", "raw.json"),
                          ("requests", "requests.json"), ("exchanges", "exchanges.jsonl")):
            if (self.out / name).is_file():
                self.summary[key] = digest(self.out / name)
        self.summary.update(ok=not errors, durationMs=round((time.time() - self.summary["started"]) * 1000))
        write(self.out / "results.json", self.summary)
        if error is None:
            require(not errors, "\n".join(errors))
