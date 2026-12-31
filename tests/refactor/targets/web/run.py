"""Run one real desktop Chrome against the frozen localhost WebAssembly client."""
import argparse
from contextlib import contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import math
from pathlib import Path
from queue import Empty, Queue
import re
import secrets
import shutil
import subprocess
from threading import Event, Thread
import time
from urllib.parse import urlsplit

from build import Client, ROOT, WEB, boot, digest, identity, require, snapshot
from verify import verify


# The pipe exists only between this child and its new Chrome process. No
# debugging port, browser discovery, JS evaluation, or system input is used.
DRIVER = r"""
const {spawn} = require("node:child_process");
const {createInterface} = require("node:readline");
const [exe, ...args] = process.argv.slice(2);
const url = args.at(-1);
const chrome = spawn(exe, args, {stdio:["ignore","ignore","inherit","pipe","pipe"]});
const pending = new Map();
let serial = 0, buffer = "", main, child, opener, createdMs, matchedMs, closedMs;
function send(data) { console.log(JSON.stringify(data)); }
function fail(error) {
    console.error(error.message);
    chrome.kill();
    process.exit(1);
}
chrome.on("error", fail);
chrome.stdio[3].on("error", fail);
chrome.stdio[4].setEncoding("utf8").on("data", part => {
    const messages = (buffer + part).split("\0");
    buffer = messages.pop();
    for (const message of messages) {
        const {id, result, error, method, params} = JSON.parse(message);
        if (id && pending.has(id)) {
            if (error) return fail(new Error("Chrome command rejected"));
            pending.get(id)(result);
            pending.delete(id);
        }
        const target = params?.targetInfo;
        if (main && target?.type === "page" && target.openerId === main) {
            if (child && target.targetId !== child) return fail(new Error("extra rival"));
            child = target.targetId;
            opener = target.openerId;
            createdMs ??= Date.now();
            if (target.url === url + ".rival") matchedMs ??= Date.now();
        }
        if (child && method === "Target.targetDestroyed" && params.targetId === child) closedMs = Date.now();
    }
});
function command(method, params={}, sessionId) {
    return new Promise(resolve => {
        pending.set(++serial, resolve);
        chrome.stdio[3].write(JSON.stringify({id:serial, method, params, sessionId}) + "\0");
    });
}
async function run() {
    const {arguments: flags} = await command("Browser.getBrowserCommandLine");
    const actual = flags.slice(1).filter(f => !["--flag-switches-begin","--flag-switches-end"].includes(f));
    if (JSON.stringify(actual.sort()) !== JSON.stringify([...args].sort()))
        throw new Error("unexpected Chrome arguments: " + actual.map(s => s.startsWith("--") ? s.split("=")[0] : "argument"));
    await command("Target.setDiscoverTargets", {discover:true, filter:[{type:"page"}]});
    send({pid:chrome.pid, node:process.version, checked:true});
    for await (const op of createInterface({input:process.stdin})) {
        if (op === "stop") break;
        if (op === "closed" && main) {
            for (let n = 0; !closedMs && n < 200; n++) await new Promise(r => setTimeout(r, 25));
            if (!closedMs || !matchedMs) throw new Error("rival lifecycle missing");
            send({main, child, opener, createdMs, matchedMs, closedMs});
            continue;
        }
        if (op !== "click" || main) throw new Error("bad input sequence");
        const {targetInfos} = await command("Target.getTargets", {filter:[{type:"page"}]});
        if (targetInfos.length !== 1 || targetInfos[0].url !== url) throw new Error("unexpected page");
        main = targetInfos[0].targetId;
        const {sessionId} = await command("Target.attachToTarget", {targetId:main, flatten:true});
        const {root} = await command("DOM.getDocument", {}, sessionId);
        const {nodeId} = await command("DOM.querySelector", {nodeId:root.nodeId,
            selector:"button#open-rival:enabled"}, sessionId);
        if (!nodeId) throw new Error("button missing");
        const {model} = await command("DOM.getBoxModel", {nodeId}, sessionId);
        const [x0,y0,,,x1,y1] = model.border;
        const point = {x:(x0+x1)/2, y:(y0+y1)/2, button:"left", clickCount:1};
        const inputMs = Date.now();
        for (const type of ["mousePressed","mouseReleased"])
            await command("Input.dispatchMouseEvent", {...point, type}, sessionId);
        send({main, inputMs, point});
    }
    await command("Browser.close");
}
chrome.on("exit", code => process.exit(code === 0 ? 0 : 1));
run().catch(fail);
"""

FLAGS = ["--no-first-run", "--no-default-browser-check", "--disable-background-networking",
         "--disable-gpu", "--enable-automation", "--remote-debugging-pipe",
         "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1"]
AUTOMATIC = ["--no-first-run", "--no-default-browser-check", "--disable-extensions",
             "--disable-background-networking", "--disable-background-timer-throttling",
             "--disable-backgrounding-occluded-windows", "--disable-popup-blocking",
             "--disable-gpu", "--window-size=780,560"]
OLD_BOOT = "b2e48410010a29bcc2ede30e1d89e2cf09eacbe674ca8bf3000a429f5f560764"


class Click:
    def __init__(self, client, chrome, args, log):
        self.path = client.out / "activation.jsonl"
        self.script = client.out / "driver.cjs"
        self.script.write_bytes(DRIVER.encode())
        node = shutil.which("node")
        require(node, "Node.js required for the private Chrome input pipe")
        self.queue = Queue()
        env = {k: v for k, v in client.env.items() if not k.startswith(("NODE_", "CHROME_"))}
        self.proc = subprocess.Popen([node, self.script, chrome, *args], cwd=client.out, env=env,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, text=True)
        Thread(target=self.read, daemon=True).start()

    def read(self):
        for line in self.proc.stdout:
            self.queue.put(line)
        self.queue.put(None)

    def command(self, operation=None):
        if operation:
            print(operation, file=self.proc.stdin, flush=True)
        try:
            line = self.queue.get(timeout=15)
        except Empty:
            raise RuntimeError("Chrome input timed out") from None
        require(line, "Chrome input stopped, see browser.log")
        return json.loads(line)

    def record(self, action, data):
        with self.path.open("a", encoding="utf-8") as f:
            print(json.dumps(dict(action=action, timeNs=time.time_ns(), data=data)), file=f, flush=True)

    def close(self):
        try:
            if self.proc.poll() is None:
                print("stop", file=self.proc.stdin, flush=True)
            require(self.proc.wait(timeout=15) == 0, "Chrome pipe failed")
        finally:
            if self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait(timeout=10)
            self.proc.stdin.close()
            self.proc.stdout.close()



def handler(client, token, events):
    # No directory traversal or general file server. Serve only the sealed site
    # and the exact files emitted by the local issuer during this run.
    names = {"/" + name for name in snapshot(client.site)}
    packages = {"/" + name for name in snapshot(client.packages)}
    control = "/control/" + token
    types = {".html": "text/html; charset=utf-8", ".js": "text/javascript", ".mjs": "text/javascript",
             ".wasm": "application/wasm", ".json": "application/json"}

    class Host(BaseHTTPRequestHandler):
        # Chrome can open speculative parallel connections. Make sure even an
        # idle preconnected socket is drained before the offline navigation.
        timeout = 1

        def log_message(self, fmt, *args):
            pass

        def reply(self, status, content=b"", mime="text/plain"):
            self.send_response(status)
            self.send_header("Content-Type", mime)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(content)))
            self.end_headers()
            self.wfile.write(content)

        def do_GET(self):
            if self.headers.get_all("Host") != [f"127.0.0.1:{self.server.server_port}"]:
                return self.reply(400)
            path = urlsplit(self.path).path
            if path == control:
                client.record("ping")
                return self.reply(204)
            if path in names:
                file = client.site / path[1:]
            elif path.startswith("/packages/") and path[9:] in packages:
                file = client.packages / path[10:]
            else:
                return self.reply(404)
            content = file.read_bytes()
            self.reply(200, content, types.get(file.suffix, "application/octet-stream"))

        def do_POST(self):
            size = int(self.headers.get("Content-Length", 0))
            address = f"127.0.0.1:{self.server.server_port}"
            if (self.path != control or not 0 < size <= 65536 or self.headers.get_all("Host") != [address]
                    or self.headers.get_all("Origin") != ["http://" + address]):
                return self.reply(400)
            data = json.loads(self.rfile.read(size))
            done = Event()
            events.put((data, done))
            deadline = time.monotonic() + 900
            while not done.wait(0.1):
                if self.server.stopping.is_set() or time.monotonic() > deadline:
                    return self.reply(503)
            if data["event"] == "first":
                packages.update("/" + name for name in snapshot(client.packages))
            self.reply(204)

    return Host


@contextmanager
def serving(port, host):
    with ThreadingHTTPServer(("127.0.0.1", port), host) as server:
        server.stopping = Event()
        server.daemon_threads = False
        thread = Thread(target=server.serve_forever, args=(0.05,), daemon=True)
        thread.start()
        try:
            yield server.server_port
        finally:
            server.stopping.set()
            server.shutdown()
            thread.join()


def browser(client, issuer, chrome, gesture):
    reports = []
    token = secrets.token_hex(16)
    events = Queue()
    host = handler(client, token, events)

    def collect(until):
        while True:
            try:
                data, done = events.get(timeout=180)
            except Empty as exc:
                raise RuntimeError(f"no browser receipt before {until}, see browser.log") from exc
            try:
                if data["event"] == "ready":
                    require(driver and reports[-1]["event"] == "lost" and data["phase"] == "late"
                            and data["receipt"]["version"] == "B3", "premature gesture")
                    driver.record("ready", data)
                    done.set()
                    driver.record("click", driver.command("click"))
                    continue
                if driver and data["event"] == "late":
                    driver.record("closed", driver.command("closed"))
                    client.record("browser", report=data, activation=digest(driver.path))
                else:
                    client.record("browser", report=data)
                reports.append(data)
                print("Browser", data["phase"], data["event"], flush=True)
                if data["event"] == "error":
                    raise RuntimeError(data["error"])
                if data["event"] == "first":
                    result = data["receipt"]["result"]
                    require(result["allowed"] == boot.EXPECTED["A"] and
                            result["module"] == client.manifests["A"]["module"], "A must execute before B")
                    client.updates(issuer)
                if data["event"] == until:
                    break
            finally:
                done.set()

    process = driver = None
    try:
        with serving(0, host) as port:
            query = "?gesture" if gesture else ""
            url = f"http://127.0.0.1:{port}/index.html{query}#{token}.{client.pin}"
            profile = client.out / "profile"
            profile.mkdir()
            flags = FLAGS if gesture else AUTOMATIC
            args = [*flags, f"--user-data-dir={profile}", url if gesture else "--app=" + url]
            with (client.out / "browser.log").open("wb") as log:
                if gesture:
                    driver = Click(client, chrome, args, log)
                    launched = dict(driver=digest(driver.script), mode="browser-automation", **driver.command())
                else:
                    process = subprocess.Popen([chrome, *args], stdout=log, stderr=subprocess.STDOUT, env=client.env)
                    launched = dict(pid=process.pid, mode="automatic")
            client.record("launched", browser=str(chrome), browserDigest=digest(chrome),
                          port=port, profile="profile", flags=flags, **launched)
            collect("disconnect")
        # No listener of any kind is kept up during this navigation. The page
        # checks loss of connectivity both before and after executing its frame.
        client.record("closed", port=port)
        time.sleep(20)
        client.record("reopen", port=port)
        with serving(port, host):
            collect("complete")
    finally:
        if driver:
            driver.close()
        if process and process.poll() is None:
            process.terminate()
            process.wait(timeout=30)
    return reports


def read_rows(path):
    def unique(pairs):
        record = dict(pairs)
        require(len(record) == len(pairs), "duplicate key")
        return record

    return [json.loads(line, object_pairs_hook=unique) for line in path.read_bytes().splitlines()]


def check_activation(events, journal):
    launched = events[3]
    late = events[19]["report"]
    active, b3, rival = late["activation"], late["receipt"], late["rival"]
    require(launched["mode"] == "browser-automation" and launched["flags"] == FLAGS and
            launched["profile"] == "profile" and launched["checked"] is True and
            re.fullmatch(r"v\d+\.\d+\.\d+", launched["node"]), "default popup policy or driver")
    require([row["action"] for row in journal] == ["ready", "click", "closed"], "input sequence")
    ready, mouse, windows = [row["data"] for row in journal]
    require(ready["event"] == "ready" and ready["phase"] == "late" and
            identity(ready["receipt"]) == identity(b3) and ready["readyMs"] == active["readyMs"] and
            b3["version"] == "B3" and b3["generation"] == 8 and b3["result"]["frame"] == 1,
            "B3 must execute before input")
    require(active["mode"] == "gesture" and active["origin"] == f"http://127.0.0.1:{launched['port']}" and
            all(active[k] is True for k in ("trusted", "active", "visible", "accepted", "matched")),
            "trusted visible activation and matching opener required")
    point = mouse["point"]
    require(point["button"] == "left" and type(point["clickCount"]) is int and point["clickCount"] == 1 and
            all(type(point[k]) in (float, int) and math.isfinite(point[k]) and point[k] > 0 for k in ("x", "y")),
            "one left click")
    require(mouse["main"] == windows["main"] == windows["opener"] != windows["child"] and
            all(re.fullmatch("[A-Fa-f0-9]{32}", windows[k]) for k in ("main", "child")), "rival targets")
    recovered = events[20]["report"]["receipt"]
    last = events[21]["report"]["receipt"]
    require(rival["reason"] == "unconfirmed" and rival["version"] == "A" and
            late["rejection"] == "stale_health" and recovered["version"] == "A" and last["version"] == "B4",
            "stale health or recovery")
    # Date.now() is integer milliseconds. A navigation's fractional timeOrigin
    # and a host clock reading can differ by one rounding interval.
    flow = [events[18]["timeNs"] / 1e6, b3["navigationMs"], b3["wallMs"], active["readyMs"],
            journal[0]["timeNs"] / 1e6, mouse["inputMs"], active["clickMs"], active["openMs"],
            rival["navigationMs"], rival["wallMs"], active["receivedMs"], active["rejectedMs"],
            events[19]["timeNs"] / 1e6, recovered["navigationMs"], recovered["wallMs"],
            last["navigationMs"], last["wallMs"]]
    lifecycle = [journal[0]["timeNs"] / 1e6, journal[1]["timeNs"] / 1e6, journal[2]["timeNs"] / 1e6,
                 events[19]["timeNs"] / 1e6]
    targets = [active["openMs"], windows["createdMs"], windows["matchedMs"], windows["closedMs"], lifecycle[2]]
    for stamps in (flow, lifecycle, targets):
        require(all(type(t) in (int, float) and math.isfinite(t) for t in stamps) and
                all(a <= b + 1 for a, b in zip(stamps, stamps[1:])), "activation timing")
    require(b3["wallMs"] <= active["readyMs"] <= active["clickMs"] <= active["openMs"] and
            active["receivedMs"] <= active["rejectedMs"] and active["receivedMs"] <= windows["closedMs"] + 1,
            "activation timing")
    return dict(mode="browser-automation", human=False, windows=2, clicks=1, popup="default",
                inputMs=mouse["inputMs"], openedMs=active["openMs"], closedMs=windows["closedMs"])


def verify_run(out, pin):
    """Recheck the unmodified desktop protocol first, then the input evidence."""
    out = Path(out)
    result = verify(out, pin)
    events = read_rows(out / "events.jsonl")
    launched, late = events[3], events[19]
    source = "probes/refactor/targets/web/boot.js"
    script = digest(out / "install/site/boot.js")
    require(events[2]["inputs"][source] == script, "boot identity")
    if script == OLD_BOOT:
        require("mode" not in launched and "activation" not in late["report"], "legacy record")
        return result
    if launched["mode"] == "automatic":
        require(launched["flags"] == AUTOMATIC and late["report"]["activation"]["mode"] == "automatic" and
                "activation" not in late and not (out / "activation.jsonl").exists(), "automatic route")
        result["activation"] = dict(mode="automatic", popup="relaxed", human=False)
    else:
        require(digest(out / "driver.cjs") == launched["driver"] == sha256(DRIVER.encode()).hexdigest(),
                "input driver")
        require(digest(out / "activation.jsonl") == late["activation"], "input journal")
        result["activation"] = check_activation(events, read_rows(out / "activation.jsonl"))
        result["task"] = "RFPORT-04-GESTURE"
    if "replayOf" in events[0]:
        parent = out / "source.jsonl"
        require(digest(parent) == events[0]["replayOf"], "source run")
        original = read_rows(parent)
        for n in (1, 2, 5, 6, 7, 8, 9, 10):
            require(events[n] == original[n], "different signed delivery")
        require(not instances(original) & instances(events), "reused execution")
        result["replayOf"] = events[0]["replayOf"]
    return result


def instances(rows):
    return {row["report"][key]["result"]["instance"] for row in rows if row["action"] == "browser"
            for key in ("receipt", "rival") if key in row["report"]}


class Frozen(boot.Run):
    """Keep original signed descriptors and issue times, never sign or compile."""

    def __init__(self, out, log, errors, source, pin):
        super().__init__(out, log, errors)
        result = verify_run(source, pin)
        require(result.get("activation") and "replayOf" not in result, "use an original activation-capable build")
        self.source = source
        self.pin = result["site"]
        self.site, self.packages = self.install / "site", out / "packages"
        shutil.copyfile(source / "events.jsonl", out / "source.jsonl")
        require(digest(out / "source.jsonl") == pin, "changed source events")
        self.parent = read_rows(out / "source.jsonl")
        self.manifests = {"A": self.parent[1]["manifest"]}
        self.frozen = self.parent[2]["files"]
        shutil.copytree(source / "install", self.install)
        require(snapshot(self.install) == self.frozen, "changed sealed installation")
        self.record("environment", replayOf=pin)
        self.copy_records(1, 3)

    def copy_records(self, first, end):
        with (self.out / "events.jsonl").open("a", encoding="utf-8") as stream:
            for row in self.parent[first:end]:
                print(json.dumps(row), file=stream)

    def updates(self, issuer):
        shutil.copytree(self.source / "packages", self.packages)
        require(snapshot(self.packages) == self.parent[10]["files"], "changed packages")
        self.copy_records(5, 11)


def run(out, kit, chrome, gesture=False, from_run=None, pin=None):
    out, chrome = out.resolve(), chrome.resolve(strict=True)
    require(not any(out.is_relative_to(path.resolve()) for path in (ROOT, kit, from_run) if path),
            "new output outside the repository, SDK and source run required")
    out.mkdir(parents=True, exist_ok=False)
    with (out / "build.log").open("w", encoding="utf-8") as log, \
            (out / "stderr.log").open("w", encoding="utf-8") as errors:
        if from_run is not None:
            client = Frozen(out, log, errors, from_run.resolve(strict=True), pin)
            browser(client, None, chrome, gesture)
        else:
            client = Client(out, log, errors, kit)
            signer = client.prepare()
            with boot.pipe([signer], out, client.env, errors, 1800) as issuer:
                client.client(issuer)
                browser(client, issuer, chrome, gesture)
        require(snapshot(client.install) == client.frozen, "frozen client changed")
        for path, expected in client.inputs.items():
            require(digest(ROOT / path) == expected, f"changed input {path}")
        pin = digest(out / "events.jsonl")
        result = verify_run(out, pin)
        (out / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(result["task"], out, pin)
        return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--kit", type=Path, help="isolated directory with .NET 10 dotnet/ and feed/")
    parser.add_argument("--chrome", type=Path)
    parser.add_argument("--gesture", action="store_true", help="test one browser-automation input")
    parser.add_argument("--from-run", type=Path, help="consume an existing sealed build without an SDK")
    parser.add_argument("--pin", help="SHA-256 of the original events.jsonl")
    parser.add_argument("--replay", choices=("activation",), help="offline verification only")
    args = parser.parse_args()
    if args.replay:
        if not args.pin or args.chrome or args.kit or args.gesture or args.from_run:
            parser.error("use --replay activation --out DIR --pin SHA256")
        result = verify_run(args.out, args.pin)
        require(result["task"] == "RFPORT-04-GESTURE", "not an activation run")
        print(json.dumps(result, indent=2))
    else:
        if not args.chrome or bool(args.from_run) == bool(args.kit) or bool(args.pin) != bool(args.from_run):
            parser.error("supply --chrome and either --kit or --from-run with --pin")
        del args.replay
        run(**vars(args))
