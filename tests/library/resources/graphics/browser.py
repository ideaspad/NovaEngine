"""Deploy build_web.py --apps output offline, then run the real WebGL2 suite.

stage --build <build root> --data <deliveries> --atlas <atlas root> --out <site>
run --window --site <site> --chrome <chrome.exe> --port <reserved port> --out <evidence>

Use --headless=new for diagnostics. Both modes require the real hardware renderer.
"""

import argparse
from collections import Counter
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import threading
import time
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from run_isolated import ROOT, copy_delivery, digest, inventory, read, require, write


PROFILES = ("dev", "ship", "fault")
CASES = ("switch", "hidden", "retire", "direct", "invalid", "control", "load", "atlas")
JS = "nova_graphics_suite.js"
WASM = "nova_graphics_suite.wasm"


def fresh(out, *inputs):
    path = out.resolve()
    require(out.is_absolute() and not any(path.is_relative_to(p) for p in (ROOT, *inputs)),
            "use a new absolute output directory outside the checkout and inputs")
    path.mkdir(parents=True)
    return path


def case_names(profile):
    return CASES + (("loss",) if profile == "fault" else ())


def deploy(site, root, profile, case, files):
    names = {"load": ("65", "65B"), "atlas": ("atlasA", "atlasB")}.get(case, ("v05", "v05B", "v05zero"))
    prefix, variant, abi = ("s", "shipping", "3") if profile == "ship" else ("d", "development", "1")
    groups = read(root / "argv.json")
    argv, inputs = [case], {}
    for name in names:
        key = f"{prefix}/web/{name}"
        group = groups[key]
        require(len(group) == 6 and group[0] == key, f"invalid delivery: {key}")
        copy_delivery(root / "out", site / "inputs", group, ("web", variant, abi))
        argv.extend(group)
        for file, pin in inventory(site / "inputs" / key).items():
            inputs[key + "/" + file] = pin
    return {"profile": profile, "case": case, "args": argv, "files": inputs,
            "wasm": files[WASM], "js": files[JS]}


def stage(args):
    build, data, atlas = [p.resolve(strict=True) for p in (args.build, args.data, args.atlas)]
    site = fresh(args.out, build, data, atlas)
    result = read(build / "results.json")
    require(result["mode"] == "WebGL2" and set(result["applications"]) == set(PROFILES),
            "build_web.py --apps output with three profiles required")
    for key, filename in (("sdk", "sdk.json"), ("inputs", "inputs.json"), ("tools", "tools.json")):
        require(digest(build / filename) == result[key], f"changed build manifest: {filename}")
    plan = {"build": digest(build / "results.json"), "sdk": result["sdk"], "source": result["inputs"],
            "data": digest(data / "argv.json"), "atlas": digest(atlas / "argv.json"), "cases": []}
    for profile in PROFILES:
        files = result["applications"][profile]
        require(set(files) == {JS, WASM}, f"wrong artifacts: {profile}")
        (site / profile).mkdir()
        for name, pin in files.items():
            src = build / ("build-" + profile) / name
            dest = site / profile / name
            require(src.resolve(strict=True) == src and digest(src) == pin, f"changed build output: {src}")
            shutil.copyfile(src, dest)
            require(digest(dest) == pin, f"copy mismatch: {dest}")
        with (site / profile / WASM).open("rb") as f:
            require(f.read(8) == b"\0asm\1\0\0\0", "invalid WASM")
        for case in case_names(profile):
            plan["cases"].append(deploy(site, atlas if case == "atlas" else data, profile, case, files))
    write(site / "plan.json", plan)
    (site / "index.html").write_text(INDEX, encoding="utf-8")
    (site / "case.html").write_text(PAGE, encoding="utf-8")
    write(site / "site.json", inventory(site))
    print("staged", len(plan["cases"]), "cases", digest(site / "site.json"))


# The parent reports completion after the server has acknowledged each page.
INDEX = r"""<!doctype html><meta charset="utf-8"><title>Nova WebGL2</title>
<body><script>
'use strict';
const statusReport = {agent:navigator.userAgent, start:Date.now(), pages:0};
// The optional headless diagnostic holds its DOM dump until the same completion event.
if (navigator.userAgent.includes('HeadlessChrome/')) {
    const gate = document.createElement('img');
    gate.hidden = true;
    gate.src = '/pending.svg';
    document.body.appendChild(gate);
}
async function run() {
    const plan = await (await fetch('plan.json')).json();
    for (const index of plan.cases.keys()) {
        const started = performance.now();
        const frame = document.createElement('iframe');
        frame.src = 'case.html?' + index;
        document.body.appendChild(frame);
        const deadline = performance.now() + 60000;
        while (!frame.contentWindow.done && performance.now() < deadline) {
            await new Promise(resolve => setTimeout(resolve, 20));
        }
        const receipt = frame.contentWindow.receipt || {};
        receipt.durationMs = performance.now() - started;
        if (!frame.contentWindow.done) receipt.error = 'case deadline exceeded';
        const reply = await fetch('/report/' + index, {method:'POST', body:JSON.stringify(receipt)});
        frame.remove();
        if (!reply.ok) throw Error('receipt failed ' + index);
        ++statusReport.pages;
    }
}
run().catch(error => statusReport.error = String(error)).finally(() => {
    statusReport.end = Date.now();
    fetch('/complete', {method:'POST', body:JSON.stringify(statusReport)});
});
</script></body>"""


PAGE = r"""<!doctype html><meta charset="utf-8"><title>Nova case</title>
<canvas id="canvas" width="64" height="32"></canvas><script>
'use strict';
const canvas = document.getElementById('canvas');
const r = window.receipt = {
    agent:navigator.userAgent, start:Date.now(), code:null, stdout:[], stderr:[], events:[], contexts:[]
};
function fail(reason) {
    r.error = String(reason);
    r.end = Date.now();
    window.done = true;
}
window.addEventListener('error', e => fail(e.message));
window.addEventListener('unhandledrejection', e => fail(e.reason));
for (const name of ['webglcontextlost','webglcontextrestored']) {
    canvas.addEventListener(name, e => r.events.push({
        type:e.type, trusted:e.isTrusted && e.target === canvas, time:performance.now(),
        line:r.stdout.length
    }));
}
// Record the real backend's own context, without creating an observer context.
const getContext = canvas.getContext;
canvas.getContext = function(...args) {
    const gl = getContext.apply(this, args);
    if (gl instanceof WebGL2RenderingContext && !gl.isContextLost()) {
        const debug = gl.getExtension('WEBGL_debug_renderer_info');
        r.contexts.push({
            version:gl.getParameter(gl.VERSION),
            renderer:debug ? gl.getParameter(debug.UNMASKED_RENDERER_WEBGL) : '',
            vendor:debug ? gl.getParameter(debug.UNMASKED_VENDOR_WEBGL) : '',
            width:gl.drawingBufferWidth, height:gl.drawingBufferHeight
        });
    }
    return gl;
};

async function load(path, sha) {
    const response = await fetch(path, {cache:'no-store'});
    if (!response.ok) throw Error('HTTP ' + response.status + ' ' + path);
    const bytes = new Uint8Array(await response.arrayBuffer());
    const hash = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
    if (Array.from(hash, x => x.toString(16).padStart(2, '0')).join('') !== sha)
        throw Error('digest mismatch ' + path);
    return bytes;
}

async function start() {
    const plan = await (await fetch('plan.json')).json();
    const test = plan.cases[Number(location.search.slice(1))];
    Object.assign(r, {profile:test.profile, case:test.case, argv:test.args, wasm:test.wasm, js:test.js});
    const stem = test.profile + '/nova_graphics_suite';
    const binary = await load(stem + '.wasm', test.wasm);
    const script = document.createElement('script');
    script.src = stem + '.js';
    script.integrity = 'sha256-' + btoa(String.fromCharCode(...test.js.match(/../g).map(s => parseInt(s,16))));
    await new Promise((ok, bad) => {
        script.onload = ok;
        script.onerror = () => bad(Error('script load failed'));
        document.head.appendChild(script);
    });
    const app = await NovaGraphicsSuite({
        canvas, wasmBinary:binary, noInitialRun:true, noExitRuntime:false,
        print:s => r.stdout.push(s), printErr:s => r.stderr.push(s),
        onAbort:fail, onExit:code => { r.code = code; r.end = Date.now(); window.done = true; }
    });
    for (const [path, pin] of Object.entries(test.files)) {
        app.FS.mkdirTree('/' + path.slice(0, path.lastIndexOf('/')));
        app.FS.writeFile('/' + path, await load('inputs/' + path, pin));
    }
    app.callMain(test.args.slice());
}
start().catch(fail);
</script>"""


def hardware(context):
    renderer = context["renderer"].lower()
    software = ("swiftshader", "llvmpipe", "software", "warp", "basic render", "softpipe")
    return (context["version"].startswith("WebGL 2.0") and (context["width"], context["height"]) == (64, 32)
            and all(token in renderer for token in ("angle", "nvidia", "rtx"))
            and not any(token in renderer for token in software))


def validate(row, test):
    name = test["case"]
    require(not row.get("error") and type(row["code"]) is int and row["code"] == 0 and not row["stderr"],
            "failed or incomplete application")
    require(row["argv"] == test["args"] and row["end"] >= row["start"], "wrong argv or timestamps")
    require(all(row[k] == test[k] for k in ("profile", "case", "wasm", "js")), "wrong case or binaries")
    require(row["hardware"], "expected hardware WebGL2 on ANGLE NVIDIA RTX")
    require(re.search(r"\b(?:Headless)?Chrome/\d+", row["agent"]), "not a Chrome host")
    lines = row["stdout"]
    require(lines.count(f"graphics=ok case={name}") == 1, "missing suite success")
    endings = [s for s in lines if re.fullmatch(r"browser=exit status=0 raf=[1-9]\d*", s)]
    require(len(endings) == 1, "missing host termination")
    expected = ["webglcontextlost", "webglcontextrestored"] if name == "loss" else []
    require([e["type"] for e in row["events"]] == expected, "unexpected context event order")
    if expected:
        lost, restored = row["events"]
        require(all(e["trusted"] is True for e in row["events"]) and lost["time"] < restored["time"],
                "missing trusted loss/restoration")
        start, end = lines.index("browser=lost trusted=1"), lines.index("browser=restored trusted=1")
        require(lost["line"] <= start < restored["line"] <= end, "event/host disagreement")
        require(any(s.startswith("pixels=") for s in lines[end + 1:]), "no restored image")
    for index, line in enumerate(lines):
        if line.startswith("pixels="):
            require(re.fullmatch(r"pixels=[0-9a-f]{16384}", line), "invalid RGBA8 readback")
            rgba = bytes.fromhex(line.removeprefix("pixels="))
            row["readbacks"].append({"line": index, "sha256": hashlib.sha256(rgba).hexdigest()})
    require(row["readbacks"], "no RGBA8 readback")


def evidence(folder, test):
    row = read(folder / "raw.json")
    contexts = row.get("contexts", [])
    row.update(target="web", readbacks=[], hardware=bool(contexts) and all(map(hardware, contexts)),
               renderer=contexts[0]["renderer"] if contexts else "",
               artifacts={JS: test["js"], WASM: test["wasm"]})
    try:
        validate(row, test)
    finally:
        write(folder / "result.json", row)
    return row


# Serve only the frozen inventory. Retain each result before starting the next page.
def handler(site, files, folders, traffic, completed, controller):
    types = {".html": "text/html; charset=utf-8", ".js": "text/javascript",
             ".json": "application/json", ".wasm": "application/wasm"}

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):
            pass

        def reply(self, status, body=b"", mime="application/octet-stream"):
            traffic.append({"method": self.command, "url": self.path, "status": status, "bytes": len(body),
                            "at": time.time(), "sha256": hashlib.sha256(body).hexdigest()})
            self.send_response(status)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Content-Type", mime)
            self.end_headers()
            if body:
                self.wfile.write(body)

        def do_GET(self):
            name = urlsplit(self.path).path.removeprefix("/")
            if name == "pending.svg":
                completed.wait(600)
                self.reply(200, b'<svg xmlns="http://www.w3.org/2000/svg" width="1" height="1"/>', "image/svg+xml")
            elif name == "favicon.ico":
                self.reply(204)
            elif name in files:
                file = site / name
                body = file.read_bytes()
                if hashlib.sha256(body).hexdigest() != files[name]:
                    self.reply(409)
                else:
                    self.reply(200, body, types.get(file.suffix, "application/octet-stream"))
            else:
                self.reply(404)

        def do_POST(self):
            match = re.fullmatch(r"/report/(\d+)", self.path)
            header = self.headers.get("Content-Length", "")
            size = int(header) if re.fullmatch("[0-9]{1,8}", header) else 0
            is_final = self.path == "/complete"
            if ((not is_final and (not match or int(match[1]) >= len(folders))) or not 0 < size <= 32 * 1024**2
                    or self.headers.get("Origin") != f"http://127.0.0.1:{self.server.server_port}"):
                self.reply(400)
                return
            self.connection.settimeout(15)
            body = self.rfile.read(size)
            dest = controller if is_final else folders[int(match[1])] / "raw.json"
            if len(body) != size or dest.exists():
                self.reply(409)
                return
            with dest.open("xb") as f:
                f.write(body)
            self.reply(204)
            if is_final:
                completed.set()

    return Handler


def close_window(process):
    """Close the Chrome client of this Popen only. Never send input to the foreground window."""
    import ctypes
    from ctypes import wintypes

    user = ctypes.WinDLL("user32", use_last_error=True)
    callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user.EnumWindows.argtypes = (callback, wintypes.LPARAM)
    user.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
    user.GetClassNameW.argtypes = (wintypes.HWND, wintypes.LPWSTR, ctypes.c_int)
    user.PostMessageW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
    sent = []

    @callback
    def visit(hwnd, _):
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == process.pid and process.poll() is None:
            name = ctypes.create_unicode_buffer(128)
            user.GetClassNameW(hwnd, name, len(name))
            if name.value == "Chrome_WidgetWin_1" and user.PostMessageW(hwnd, 0x0010, 0, 0):  # WM_CLOSE
                sent.append(hwnd)
        return True

    user.EnumWindows(visit, 0)
    require(sent or process.poll() is not None, "no window owned by this Chrome process")
    return sent


def launch(chrome, out, args, completed):
    url = f"http://127.0.0.1:{args.port}/index.html"
    argv = [str(chrome), "--enable-gpu", "--use-angle=d3d11", "--disable-software-rasterizer",
            "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
            "--disable-extensions", "--disable-background-timer-throttling", "--disable-backgrounding-occluded-windows",
            "--window-size=640,480", "--user-data-dir=" + str(out / "profile")]
    startup = None
    if args.window:
        require(os.name == "nt", "--window needs Windows desktop Chrome")
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = 4  # SW_SHOWNOACTIVATE
        argv.extend(["--disable-features=CalculateNativeWinOcclusion", "--app=" + url])
    else:
        argv.extend(["--headless=new", "--dump-dom", url])
    write(out / "command.json", {"argv": argv, "chrome": digest(chrome), "timeoutSeconds": args.timeout,
                                 "showWindow": startup.wShowWindow if startup else None})
    started = time.monotonic()
    with (out / "chrome.stdout").open("wb") as stdout, (out / "chrome.log").open("wb") as stderr:
        process = subprocess.Popen(argv, stdout=stdout, stderr=stderr, startupinfo=startup)
        lifecycle = {"pid": process.pid, "forced": False}
        try:
            while not completed.wait(0.2):
                require(process.poll() is None, "Chrome exited before the controller POST")
                require(time.monotonic() - started < args.timeout, "controller deadline exceeded")
            lifecycle["reportedMs"] = (time.monotonic() - started) * 1000
            if args.window:
                lifecycle["closedWindows"] = close_window(process)
            return process.wait(timeout=15)
        finally:
            try:
                if process.poll() is None:
                    lifecycle["forced"] = True
                    try:
                        if os.name == "nt":
                            subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"],
                                           timeout=10, stdout=stderr, stderr=stderr)
                    finally:
                        if process.poll() is None:
                            process.kill()
                        process.wait(timeout=10)
            finally:
                lifecycle.update(exit=process.poll(), elapsedMs=(time.monotonic() - started) * 1000)
                write(out / "lifecycle.json", lifecycle)


def check_site(site):
    files = read(site / "site.json")
    actual = inventory(site)
    actual.pop("site.json")
    require(files == actual, "site changed after deployment")
    plan = read(site / "plan.json")
    cases = plan["cases"]
    require([(c["profile"], c["case"]) for c in cases] ==
            [(profile, case) for profile in PROFILES for case in case_names(profile)], "incomplete case matrix")
    expected = Counter({"/index.html": 1, "/plan.json": len(cases) + 1})
    for i, test in enumerate(cases):
        expected[f"/case.html?{i}"] += 1
        for name, pin in ((JS, test["js"]), (WASM, test["wasm"])):
            key = test["profile"] + "/" + name
            require(files[key] == pin, key)
            expected["/" + key] += 1
        for filename, pin in test["files"].items():
            require(files["inputs/" + filename] == pin, filename)
            expected["/inputs/" + filename] += 1
    return files, plan, expected


def run(args):
    site = args.site.resolve(strict=True)
    out = fresh(args.out, site)
    files, plan, expected = check_site(site)
    manifest = digest(site / "site.json")
    folders = [out / case["profile"] / case["case"] for case in plan["cases"]]
    for folder in folders:
        folder.mkdir(parents=True)
    traffic = []
    done = threading.Event()
    controller = out / "controller.json"
    server_type = handler(site, files, folders, traffic, done, controller)
    summary = {"target": "web", "site": manifest, "build": plan["build"], "cases": {}, "readbacks": 0,
               "mode": "window" if args.window else "headless", "start": time.time(), "errors": [], "browserExit": None}
    with ThreadingHTTPServer(("127.0.0.1", args.port), server_type) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            summary["browserExit"] = launch(args.chrome.resolve(strict=True), out, args, done)
            receipt = read(controller)
            summary["controller"] = digest(controller)
            require(not receipt.get("error") and receipt["pages"] == len(folders),
                    receipt.get("error") or "incomplete controller report")
            require(not args.window or "HeadlessChrome/" not in receipt["agent"], "expected desktop Chrome")
        except (OSError, subprocess.TimeoutExpired, RuntimeError, ValueError, TypeError, KeyError) as error:
            summary["errors"].append(str(error))
        finally:
            done.set()
            server.shutdown()
            thread.join(timeout=5)
            write(out / "requests.json", traffic)
    if summary["browserExit"] != 0:
        summary["errors"].append("Chrome exited abnormally")
    received = Counter(row["url"] for row in traffic if row["method"] == "GET" and row["status"] == 200
                       and row["url"] != "/pending.svg")
    if received != expected or any(row["status"] >= 400 for row in traffic):
        summary["errors"].append("HTTP transfer mismatch")
    if manifest != digest(site / "site.json") or inventory(site) != {**files, "site.json": manifest}:
        summary["errors"].append("site changed during execution")
    renderers = set()
    agents = set()
    for test, folder in zip(plan["cases"], folders, strict=True):
        key = folder.relative_to(out).as_posix()
        try:
            row = evidence(folder, test)
            renderers.add(row["renderer"])
            agents.add(row["agent"])
            summary["readbacks"] += len(row["readbacks"])
            summary["cases"][key] = digest(folder / "result.json")
        except (ValueError, RuntimeError, KeyError, OSError, TypeError) as error:
            summary["errors"].append(f"{key}: {error}")
    if len(renderers) != 1 or len(agents) != 1:
        summary["errors"].append("inconsistent renderer or host")
    summary.update(ok=not summary["errors"], hardware=len(summary["cases"]) == len(folders), end=time.time(),
                   renderer=", ".join(sorted(renderers)), agent=", ".join(sorted(agents)),
                   requests=digest(out / "requests.json"), runner=digest(Path(__file__)))
    summary["durationMs"] = round(1000 * (summary["end"] - summary["start"]))
    for name in ("command", "lifecycle"):
        file = out / (name + ".json")
        if file.is_file():
            summary[name] = digest(file)
    write(out / "results.json", summary)
    require(summary["ok"], "\n".join(summary["errors"]))
    print("WebGL2 hardware cases", len(folders), summary["renderer"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    stage_cmd = commands.add_parser("stage")
    run_cmd = commands.add_parser("run")
    for cmd, paths in ((stage_cmd, ("build", "data", "atlas", "out")), (run_cmd, ("site", "chrome", "out"))):
        for name in paths:
            cmd.add_argument("--" + name, required=True, type=Path)
    run_cmd.add_argument("--port", type=int, required=True)
    mode = run_cmd.add_mutually_exclusive_group()
    mode.add_argument("--window", action="store_true", help="real Windows application window, shown without activation")
    mode.add_argument("--headless", choices=("new",), help="headless diagnostic (default)")
    run_cmd.add_argument("--timeout", type=int, default=300)
    args = parser.parse_args()
    if args.action == "stage":
        stage(args)
    else:
        require(1 <= args.port <= 65535 and 1 <= args.timeout <= 540, "invalid port or timeout")
        run(args)


if __name__ == "__main__":
    main()
