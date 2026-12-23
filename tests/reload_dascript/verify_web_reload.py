"""Check the public Web reload API against an exported interpreter game.

Supply its original Runtime2DWorldCtx script and an existing writable i64
field ID. The game must be runnable without input for two fixed steps.
All candidate scripts are generated in memory. No exported files are edited.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
from threading import Event, Thread
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit


PROBE = r"""<!doctype html><meta charset="utf-8">
<iframe id="game" width="960" height="540" src="/index.html"></iframe>
<script>
const report = {events: [], userAgent: navigator.userAgent, passed: false};
const check = (cond, reason) => { if (!cond) throw Error(reason); };
const stable = ['sessionId', 'simTick', 'kernelTick', 'levelId', 'activeActorCount',
                'score', 'levelProgress', 'sceneName', 'activeLocale'];
const state = [...stable, 'scriptVersion', 'worldStateHash'];
function record(name, snapshot) {
  const row = {name};
  for (const key of [...state, 'manualPaused', 'hasFatalError']) {
    check(snapshot[key] !== undefined, 'missing ' + key);
    row[key] = snapshot[key];
  }
  report.events.push(row);
  check(/^[a-f0-9]{16}$/.test(row.worldStateHash) && row.worldStateHash !== '0000000000000000',
        'missing or quarantined world');
  return row;
}
function equal(a, b, fields) {
  for (const key of fields) check(a[key] === b[key], b.name + ' changed ' + key);
}
async function run() {
  const game = document.getElementById('game').contentWindow;
  const ready = await game.__novaRuntime2DReady;
  check(ready && ready.ok, 'boot failed ' + JSON.stringify(ready));
  const app = game.__novaRuntime2D;
  app.stopLoop();
  report.scriptProfile = app.config.webScriptProfile;
  check(report.scriptProfile === 'interpreter' && app.config.dynamicScriptAllowed,
        'the exported host does not accept dynamic scripts');
  const canvas = game.document.getElementById('nova-canvas');
  const gl = canvas.getContext('webgl2');
  const info = gl.getExtension('WEBGL_debug_renderer_info');
  report.renderer = info && gl.getParameter(info.UNMASKED_RENDERER_WEBGL);
  check(/SwiftShader/i.test(report.renderer), 'expected software WebGL2');
  const source = await (await fetch('/__source')).text();
  const entry = /def\s+on_step\s*\(\s*var\s+(\w+)\s*:\s*Runtime2DWorldCtx\s*\)\s*\{/;
  check(entry.test(source), 'requires a Runtime2DWorldCtx on_step entry');
  const field = '__FIELD__ul';
  function candidate(version) {
    return source.replace(entry, (head, ctx) => {
      const key = ctx + ', script_type_guid(' + ctx + '), ' + field;
      const guard = '\n if (world_script_version(' + ctx + ') != ' + version +
                    'u) {\n panic("wrong_step_version")\n }\n';
      let body = '';
      if (version === 3) {
        body = ' if (world_script_version(' + ctx + ') == 3u) {\n write_field_i64(' +
               key + ', -987654321l)\n panic("rollback_candidate")\n }\n';
      }
      if (version === 4) {
        body = ' if (read_field_i64(' + key + ', 0l) == -987654321l) {\n panic("leaked_write")\n }\n';
      }
      return head + guard + body;
    });
  }
  function publish(version) {
    const before = record('pause-v' + (version - 1), app.setPaused(true));
    check(before.manualPaused && before.scriptVersion === version - 1, 'pause failed');
    if (version === 2) {
      const bad = app.tryReload('bad.das', 'options gen2\ndef !!!');
      report.compileError = bad.lastError;
      check(!bad.ok && bad.lastError, 'invalid candidate accepted or missing diagnostic');
      equal(before, record('compile-rejected', bad.snapshot), state);
      equal(before, app.snapshot(), state);
    }
    const result = app.tryReload('replacement.das', candidate(version));
    check(result.ok && !result.lastError, 'publish failed ' + result.lastError);
    const paused = record('published-v' + version, result.snapshot);
    equal(before, paused, stable);
    check(paused.manualPaused && paused.scriptVersion === version, 'late script publication');
    check(paused.worldStateHash !== before.worldStateHash, 'stale world hash');
    equal(paused, app.snapshot(), state);
    const resumed = app.setPaused(false);
    check(!resumed.manualPaused, 'resume failed');
    equal(paused, resumed, state);
    return paused;
  }
  function advance(before) {
    const after = record('step-v' + before.scriptVersion, app.step(1));
    check(!after.hasFatalError && after.scriptVersion === before.scriptVersion &&
          after.simTick === before.simTick + 1 && after.kernelTick === before.kernelTick + 1 &&
          after.worldStateHash !== before.worldStateHash, 'expected one committed step');
  }
  advance(publish(2));
  const fault = publish(3);
  try { app.step(1); } catch (e) { report.stepError = String(e); }
  // Shipping FrameResult reports InvalidState (8), fixed-step stage (0), daScript exception (41).
  // Other subsystems can share these numbers. Require the script's own panic in the same snapshot.
  check(report.stepError === 'Error: step_failed:frame (code=8, stage=0, position=41)',
        'missing script failure ' + report.stepError);
  const failed = app.snapshot();
  report.faultDiagnostic = failed.fatalError;
  check(failed.hasFatalError === true && typeof failed.fatalError === "string" &&
        failed.fatalError.trim() === "rollback_candidate",
        'unexpected fault ' + failed.fatalError);
  equal(fault, record('step-rolled-back', failed), state);
  advance(publish(4));
  app.shutdown();
  report.passed = true;
}
window.addEventListener('load', async () => {
  try { await run(); }
  catch (e) { report.error = String(e); report.stack = e.stack; }
  await fetch('/__result', {method:'POST', body:JSON.stringify(report)});
});
</script>"""


def verify(package, source, field_id, chrome, output, timeout):
    package = package.resolve(strict=True)
    headers = json.loads((package / "headers.json").read_text(encoding="utf-8"))
    if headers["profile"] != "release-2d-web-source" or not 0 < field_id < 2**64:
        raise ValueError("expected release-2d-web-source and a nonzero uint64 field ID")
    output = output.resolve()
    if output.is_relative_to(package) or output.is_relative_to(Path(__file__).resolve().parents[2]):
        raise ValueError("use a separate out-of-tree output directory")
    output.mkdir(parents=True, exist_ok=True)
    script = source.read_bytes()
    probe = PROBE.replace("__FIELD__", str(field_id)).encode("utf-8")
    result = {}
    done = Event()

    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(package), **kwargs)

        def end_headers(self):
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
            super().end_headers()

        def do_GET(self):
            path = urlsplit(self.path).path
            if path not in ("/__test", "/__source"):
                return super().do_GET()
            body = probe if path == "/__test" else script
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8" if path == "/__test"
                             else "text/plain; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            if self.path != "/__result" or not 0 < length <= 65536:
                return self.send_error(400)
            result.update(json.loads(self.rfile.read(length)))
            self.send_response(204)
            self.end_headers()
            done.set()

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        Thread(target=server.serve_forever, daemon=True).start()
        with tempfile.TemporaryDirectory(dir=output, ignore_cleanup_errors=True) as profile, \
                (output / "chrome.log").open("wb") as log:
            process = subprocess.Popen([
                str(chrome), "--headless=new", "--no-first-run", "--no-default-browser-check",
                "--use-angle=swiftshader", "--enable-unsafe-swiftshader", "--window-size=1080,720",
                "--user-data-dir=" + profile, f"http://127.0.0.1:{server.server_port}/__test"
            ], stdout=log, stderr=log)
            try:
                if not done.wait(timeout):
                    result.update(passed=False, error="Chrome test timeout")
            finally:
                server.shutdown()
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    result.update(buildId=headers["buildId"], profile=headers["profile"], fieldId=field_id,
                  sourceSha256=hashlib.sha256(script).hexdigest(),
                  hostSha256=hashlib.sha256((package / "nova_web_host.js").read_bytes()).hexdigest(),
                  testSha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                  wasm={str(p.relative_to(package)): hashlib.sha256(p.read_bytes()).hexdigest()
                        for p in package.rglob("*.wasm")})
    (output / "reload.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(json.dumps(result))
    return 0 if result.get("passed") is True else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", required=True, type=Path)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--field-id", required=True, type=int)
    parser.add_argument("--chrome", default=os.getenv("NOVA_CHROME", "chrome"))
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=120)
    raise SystemExit(verify(**vars(parser.parse_args())))
