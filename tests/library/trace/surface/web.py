"""Run the V07 surface case in one isolated, windowed desktop Chrome."""

from http.server import ThreadingHTTPServer
from itertools import groupby
import json
from pathlib import Path
import re
import sys
import threading
import time
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import browser as trace
from updates import deployment
from run_isolated import ROOT, digest, inventory, read, require, write


JS, WASM = "nova_surface.js", "nova_surface.wasm"
SIZES = [(64, 32), (96, 64), (64, 32)]

# Observe only the backend's own context through the trace page.
OBSERVE = """
receipt.files = plan.files;
receipt.sameContext = true;
const observe = canvas.getContext;
let original;
canvas.getContext = function(...args) {
    const gl = observe.apply(this, args);
    if (gl instanceof WebGL2RenderingContext) {
        original ??= gl;
        receipt.sameContext &&= gl === original && gl.canvas === canvas &&
            this === canvas && document.querySelector('#canvas') === canvas &&
            !gl.isContextLost() && canvas.width === gl.drawingBufferWidth &&
            canvas.height === gl.drawingBufferHeight;
    }
    return gl;
};

// Resizing is not the last use of the surface. Observe the host's pending
// frames too. Compare against the last backend sample, never a new canvas.
receipt.surfaceFrames = 0;
let runner;
function checkSurface(final) {
    try {
        const last = receipt.contexts.at(-1);
        const client = options.novaSurfaceClient;
        receipt.sameContext &&= !!original && !!last && canvas.isConnected &&
            document.querySelector('#canvas') === canvas && options.canvas === canvas &&
            client?.canvas === canvas && (client.gl === original || (!final && client.gl === null)) &&
            original.canvas === canvas && !original.isContextLost() &&
            original.drawingBufferWidth === last.width && original.drawingBufferHeight === last.height &&
            canvas.width === last.width && canvas.height === last.height &&
            (final ? canvas.width === 64 && canvas.height === 32 :
                     getContext.call(canvas, 'webgl2') === original);
    } catch {
        receipt.sameContext = false;
    }
}

// Only intercept scheduling while this module synchronously enters main
// or reschedules its own runner. Leave unrelated RAF callbacks unwrapped.
function enterSurface(invoke) {
    const raf = window.requestAnimationFrame;
    if (typeof raf !== 'function') return invoke();
    function schedule(callback) {
        runner ??= callback;
        if (callback !== runner) return raf.call(window, callback);
        let used = false;
        return raf.call(window, time => {
            if (exiting) return;
            if (used) {
                receipt.sameContext = false;
                return;
            }
            used = true;
            ++receipt.surfaceFrames;
            checkSurface(false);
            enterSurface(() => callback(time));
        });
    }
    window.requestAnimationFrame = schedule;
    try {
        return invoke();
    } finally {
        if (window.requestAnimationFrame === schedule) window.requestAnimationFrame = raf;
    }
}
const finishSurface = options.onExit;
options.onExit = code => {
    // No getContext after backend teardown. Always deliver the exit.
    checkSurface(true);
    return finishSurface(code);
};
"""


def stage(build, data, site, run_id):
    require(re.fullmatch("[a-f0-9]{16}", run_id) and int(run_id, 16), "invalid run")
    artifacts = {name: digest(build / name) for name in (JS, WASM)}
    for name, pin in artifacts.items():
        trace.copy_file(build, site, name, pin)
    with (site / WASM).open("rb") as stream:
        require(stream.read(8) == b"\0asm\1\0\0\0", "invalid WebAssembly")

    summary = read(data / "summary.json")
    require(digest(data / "argv.json") == summary["argv"], "changed fixture arguments")
    groups = read(data / "argv.json")
    argv, files = ["--trace", run_id], {}
    for key in ("d/web/A", "d/web/M"):
        group = groups[key]
        names = {"delivery.json", "catalog.json", "sources.json", "startup.pack", "onDemand.pack"}
        require({p.name for p in (data / "out" / key).iterdir()} == names, f"bad fixture {key}")
        for name in sorted(names):
            path = key + "/" + name
            files[path] = summary["files"][path]
            trace.copy_file(data / "out", site, path, files[path])
        item = read(site / key / "delivery.json")
        deployment.match(item, target="web", profile="development", abi=1)
        require(group == [key, "web", "development", "1", item["compatibility"],
                          files[key + "/delivery.json"]], f"wrong arguments {key}")
        parts = [item["catalog"], item["sourceMap"], *item["packs"].values()]
        require({p["file"] for p in parts} == names - {"delivery.json"} and
                all(files[key + "/" + p["file"]] == p["sha256"] for p in parts), f"wrong contents {key}")
        argv.extend(group)
    plan = dict(argv=argv, artifacts=artifacts, files=files)
    write(site / "plan.json", plan)
    page = trace.PAGE.replace(trace.JS, JS).replace(trace.WASM, WASM).replace("NovaTraceApp", "NovaSurface")
    main = "app.callMain(plan.argv.slice())"
    require(page.count(main) == 1, "unexpected trace page entry")
    page = page.replace(main, f"enterSurface(() => {main})")
    (site / "index.html").write_text(page.replace("/*CONTROL*/", OBSERVE), encoding="utf-8")
    return plan


def logs(out, raw, run_id):
    # raw.json preserves the original POST including all Module.print chunks.
    # Keep the exact JSON text, including long, potentially split RGBA rows.
    rows, pending = [], ""
    with (out / "stdout.log").open("xb") as stdout, (out / "diagnostics.log").open("xb") as diag:
        (out / "stderr.log").write_bytes(b"".join(s.encode("utf-8") + b"\n" for s in raw["stderr"]))
        for chunk in raw["stdout"]:
            for part in chunk.splitlines():
                if not pending and not part.lstrip().startswith("{"):
                    diag.write(part.encode("utf-8") + b"\n")
                    continue
                pending += part
                require(len(pending) <= 65536, "oversized surface JSON")
                if pending.rstrip().endswith("}"):
                    line = pending.encode("utf-8")
                    try:
                        rows.append(trace.decode(line))
                    except json.JSONDecodeError:
                        # A print fragment can end at a nested object's brace.
                        continue
                    stdout.write(line + b"\n")
                    pending = ""
    require(not pending and len(rows) == 3, "expected three complete surface objects")
    for stage_id, row in enumerate(rows):
        deployment.match(row, run=run_id, stage=stage_id)
        width, height = SIZES[stage_id]
        require(len(row["rgba"]) == width * height * 8 and re.fullmatch(r"[a-fA-F0-9]+", row["rgba"]),
                "invalid image encoding")


def verify(out, host, plan, files, traffic):
    body = (out / "raw.json").read_bytes()
    row = trace.decode(body)
    host.update(exit=row.get("code"), printChunks=len(row["stdout"]))
    logs(out, row, host["run"])
    deployment.match(row, **plan, code=0, sameContext=True, events=[], replies=0, stderr=[])
    require(type(row["surfaceFrames"]) is int and row["surfaceFrames"] >= len(SIZES),
            "missing surface frame observations")
    host["surfaceFrames"] = row["surfaceFrames"]
    require("error" not in row, row.get("error"))
    agent = row["agent"]
    require("Windows NT" in agent and re.search(r"\bChrome/\d+", agent) and
            not re.search("Headless|Edg/|OPR/", agent), "expected windowed Chrome on Windows")
    contexts = row["contexts"]
    sizes = [(c["width"], c["height"]) for c in contexts]
    require(all(type(n) is int for pair in sizes for n in pair)
            and [size for size, _ in groupby(sizes)] == SIZES, "wrong WebGL2 resize sequence")
    first = contexts[0]
    require(trace.hardware(first) and first["renderer"].startswith("ANGLE (") and "D3D11" in first["renderer"]
            and all(c["renderer"] == first["renderer"] and c["version"] == first["version"] for c in contexts),
            "expected a consistent hardware WebGL2 renderer")
    process = read(out / "lifecycle.json")
    host.update(pid=process["pid"], start=row["start"], end=row["end"], replies=0)
    deployment.lifecycle(host, read(out / "command.json"), process, row)
    deployment.match(host, browserExit=0)
    require(inventory(out / "site") == files and read(out / "site.json") == files, "site drift")
    contents = {name: (out / "site" / name).read_bytes() for name in files}
    deployment.traffic(host, traffic, contents, [], body)
    host.update(renderer=first["renderer"], hardware=True, agent=agent, sizes=[list(size) for size in sizes])


def run(build, data, out, chrome, port, run_id):
    """Run one browser in a caller-created empty directory. Port zero selects a free loopback port."""
    build, data, out, chrome = (Path(p).resolve(strict=True) for p in (build, data, out, chrome))
    require(not any(out.is_relative_to(p) for p in (ROOT, build, data)) and not any(out.iterdir()),
            "expected a new empty directory outside the repository and inputs")
    require(type(port) is int and 0 <= port <= 65535, "invalid port")
    site = out / "site"
    plan = stage(build, data, site, run_id)
    files = inventory(site)
    write(out / "site.json", files)
    channel = trace.Channel(out / "exchanges.jsonl", False, capture=True)
    traffic = []
    handler = trace.handler(site, files, traffic, channel, out / "raw.json")
    host = dict(run=run_id, target="web", mode="window", profile="dev", renderer="", hardware=False,
                exit=None, browserExit=None, ok=False, chromePath=str(chrome), chrome=digest(chrome),
                userDataDir=str(out / "profile"), runner=digest(Path(__file__)), trace=digest(Path(trace.__file__)),
                launcher=digest(Path(trace.desktop.__file__)), verifier=digest(Path(deployment.__file__)),
                fixtures=digest(data / "summary.json"),
                started=time.time(), **plan)
    try:
        with ThreadingHTTPServer(("127.0.0.1", port), handler) as server:
            host["port"] = server.server_port
            options = SimpleNamespace(window=True, port=server.server_port, timeout=180)
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                host["browserExit"] = trace.desktop.launch(chrome, out, options, channel.done)
            finally:
                server.shutdown()
                worker.join()
        host["durationMs"] = round((time.time() - host["started"]) * 1000)
        verify(out, host, plan, files, traffic)
        require(digest(chrome) == host["chrome"] and digest(data / "summary.json") == host["fixtures"]
                and all(digest(build / name) == pin for name, pin in plan["artifacts"].items())
                and all(digest(data / "out" / name) == pin for name, pin in plan["files"].items()),
                "inputs changed during run")
        host["ok"] = True
        return host
    except Exception as error:
        host["error"] = str(error)
        raise
    finally:
        write(out / "requests.json", traffic)
        for name in ("site.json", "requests.json", "raw.json", "command.json", "lifecycle.json",
                     "stdout.log", "stderr.log", "diagnostics.log"):
            if (out / name).is_file():
                host[Path(name).stem] = digest(out / name)
        write(out / "host.json", host)
