"""Exercise the default Web host against actual project_builder exports."""
import argparse
import hashlib
import json
import re
import secrets
import shutil
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
STATIC = "release-2d-web-static"
SOURCE = "release-2d-web-source"
RUNTIME_EXPORTS = {
    "nova_r2d_init",
    "nova_r2d_step_fixed",
    "nova_r2d_snapshot_json",
    "nova_r2d_shutdown",
    "nova_r2d_feed_key",
    "nova_r2d_feed_pointer_move",
    "nova_r2d_feed_pointer_button",
    "nova_r2d_feed_pointer_cancel",
    "nova_r2d_set_suspend_reason",
    "nova_r2d_update_surface",
}
RETIRED_EXPORTS = {"nova_r2d_click_button"}
RETIRED_HOST_TOKENS = ("clickButton", "nova_r2d_click_button", "hudTarget", "stillTap")


def host_inputs(folder):
    # Reuse the builder's synthetic script, HUD and locales in the temporary export tree.
    sys.path.insert(0, str(ROOT / "tools/project_builder"))
    try:
        from test_runtime2d_builder import _make_runtime2d_project
    finally:
        sys.path.pop(0)
    return _make_runtime2d_project(folder, overrides={
        "projectName": "WebHostProbe", "gameId": "web_host_probe", "simulationMode": "script-driven",
    })


def require_delivery_fields(manifest, profile, compiled, result=None):
    """Check effective runtime separately from the profile's permitted modules."""
    entry = "webhostprobe.wasm"
    delivery = manifest.get("delivery")
    smoke = manifest.get("smokeResult")
    if (manifest.get("target") != "web" or manifest.get("profile") != profile
            or manifest.get("projectName") != "WebHostProbe" or manifest.get("gameId") != "web_host_probe"
            or manifest.get("runtimeMode") != "runtime-2d" or (compiled and profile != STATIC)
            or manifest.get("webScriptProfile") != ("nano-aot" if profile == STATIC else "interpreter")
            or manifest.get("capabilityTableScope") != "profile_policy"
            or manifest.get("capabilityTable", {}).get("gpuBackend") != "WebGL2"):
        raise RuntimeError("Unexpected Web host probe or platform policy")
    expected = {
        "kind": "web_wasm" if compiled else "template",
        "compiled": compiled,
        "entryPoint": entry if compiled else None,
        "templatePayload": None if compiled else "wasm_metadata",
        "gameplay": "runtime_2d_generic" if compiled else None,
        "runtimeMode": "runtime-2d",
        "simulationMode": "script-driven",
        "webScriptProfile": manifest["webScriptProfile"],
        "scriptBackend": "dascript_nano_aot" if profile == STATIC else "dascript",
        "renderBackend": "WebGL2" if compiled else None,
        "dynamicScriptSupported": False,
        "execution": "node_wasm" if compiled else "not_run",
        "browserExecuted": False,
        "physicalDeviceExecuted": False,
    }
    if not isinstance(delivery, dict):
        raise RuntimeError("Missing Web delivery")
    for key, value in expected.items():
        if key not in delivery or type(delivery[key]) is not type(value) or delivery[key] != value:
            raise RuntimeError(f"Unexpected Web delivery.{key}: {delivery.get(key)!r}")
    if (not isinstance(smoke, dict) or smoke.get("physicalDeviceExecuted") is not False
            or smoke.get("status") != ("passed_node_wasm" if compiled else "not_run")
            or (compiled and smoke.get("detail") != "NOVA_WEB_RUNTIME2D_OK ticks=4 game_id=web_host_probe")):
        raise RuntimeError(f"Unexpected Web smoke result: {smoke}")
    if result is not None:
        # JSON comparison also distinguishes false from 0.
        for key in ("delivery", "smokeResult", "buildId"):
            if key not in result or json.dumps(result[key], sort_keys=True) != json.dumps(manifest[key], sort_keys=True):
                raise RuntimeError(f"CLI and Web manifest disagree on {key}")
        if result.get("ok") is not True or result.get("stagesCompleted") != 9:
            raise RuntimeError("Web export was unsuccessful")


def require_payload(folder, manifest, compiled):
    """Inspect the actual WASM without executing the supplied package."""
    name = "webhostprobe.wasm"
    glue = "nova_web_runtime2d.js"
    records = manifest["artifacts"]
    if not compiled and ((folder / glue).exists() or any(a["path"] == glue for a in records)):
        raise RuntimeError("Template unexpectedly ships executable glue")
    for path in [name, "index.html", "nova_web_host.js"] + ([glue] if compiled else []):
        matches = [a for a in records if a["path"] == path]
        raw = (folder / path).read_bytes()
        if (len(matches) != 1 or not raw or matches[0]["sizeBytes"] != len(raw)
                or matches[0]["sha256"] != hashlib.sha256(raw).hexdigest()):
            raise RuntimeError(f"Web artifact mismatch: {path}")
    host_text = (folder / "nova_web_host.js").read_text(encoding="utf-8")
    leaked_host = [tok for tok in RETIRED_HOST_TOKENS if tok in host_text]
    if leaked_host:
        raise RuntimeError(f"Web host leaked retired button helpers: {leaked_host}")
    inspect = """
const m = new WebAssembly.Module(require('node:fs').readFileSync(process.argv[1]));
const functions = WebAssembly.Module.exports(m).filter(e => e.kind === 'function').map(e => e.name);
const metadata = WebAssembly.Module.customSections(m, 'nova_meta').map(b => new TextDecoder().decode(b));
console.log(JSON.stringify({functions,metadata}));
"""
    probe = subprocess.run(["node", "-e", inspect, folder / name], check=True, capture_output=True, timeout=30)
    payload = json.loads(probe.stdout)
    if compiled:
        # Emscripten shortens the WASM exports in MinSizeRel, leaving their public names in glue.
        bindings = dict(re.findall(r'Module\["_(nova_r2d_\w+)"\]=Module\["asm"\]\["([^"]+)"\]',
                                   (folder / glue).read_text(encoding="utf-8")))
        missing = {fn for fn in RUNTIME_EXPORTS if bindings.get(fn, fn) not in payload["functions"]}
        if missing:
            raise RuntimeError(f"WASM missing gameplay exports: {sorted(missing)}")
        leaked = {fn for fn in RETIRED_EXPORTS if fn in bindings or fn in payload["functions"]}
        if leaked:
            raise RuntimeError(f"WASM leaked retired exports: {sorted(leaked)}")
    elif payload["functions"] or payload["metadata"] != ["WebHostProbe:" + manifest["profile"]]:
        raise RuntimeError("Expected metadata-only WASM")


class ResultsHandler(SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/wait":
            self.send_response(204 if self.server.finished.wait(60) else 408)
            self.end_headers()
            return
        super().do_GET()

    def do_POST(self):
        self.server.result = self.path
        self.server.trace = self.rfile.read(int(self.headers["Content-Length"])).decode()
        if self.path != "/passed":
            print(self.server.trace, file=sys.stderr, flush=True)
        self.send_response(204)
        self.end_headers()
        self.server.finished.set()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--chrome", type=Path, help="Also exercise automatic startup under headless Chrome")
    parser.add_argument("--compiled", action="store_true", help="Compile the generic WebGL2 host probe with nano-aot")
    parser.add_argument("--output", type=Path, help="Write verification.json outside the repository")
    parser.add_argument("--package", type=Path, help="Check a copy of an existing compiled Web host probe")
    args = parser.parse_args()
    args.compiled = args.compiled or bool(args.package)
    if args.output and args.output.resolve().is_relative_to(ROOT):
        parser.error("--output must be outside the repository")
    checks = []
    with tempfile.TemporaryDirectory(prefix="nova-web-host-") as tmp:
        root = Path(tmp)
        key = root / "local.json"
        key.write_text(json.dumps({"keyId": 1, "seedHex": secrets.token_hex(32)}))
        project = None if args.package else host_inputs(root / "inputs")
        profiles = [STATIC]
        if not args.compiled:
            profiles.append(SOURCE)
        for profile in profiles:
            out = root / profile
            cli = [sys.executable, "-B", str(ROOT / "tools/project_builder/nova_build.py")]
            result = None
            if args.package:
                shutil.copytree(args.package, out)
            else:
                run = subprocess.run([*cli, "export", "--project", project, "--target", "web",
                                      "--profile", profile, "--out", out,
                                      "--runtime-mode", "runtime-2d",
                                      "--web-script-profile", "nano-aot" if profile == STATIC else "interpreter",
                                      "--signing-key", key, *(["--compile-native"] if args.compiled else [])],
                                     capture_output=True, text=True, encoding="utf-8", errors="replace")
                if run.returncode or not json.loads(run.stdout)["ok"]:
                    raise RuntimeError(run.stdout + run.stderr)
                result = json.loads(run.stdout)
            manifest = json.loads((out / "build-manifest.json").read_bytes())
            require_delivery_fields(manifest, profile, args.compiled, result)
            require_payload(out, manifest, args.compiled)
            checks.append({"profile": profile, "buildId": manifest["buildId"], "compiled": args.compiled,
                           "browserExecuted": bool(args.chrome), "physicalDeviceExecuted": False})
            handler = partial(ResultsHandler, directory=str(out))
            with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
                thread = threading.Thread(target=server.serve_forever, daemon=True)
                thread.start()
                base = f"http://127.0.0.1:{server.server_port}/"
                try:
                    if not args.compiled:
                        subprocess.run(["node", HERE / "check.cjs", out, base], check=True, timeout=60)
                    if args.chrome:
                        shutil.copyfile(HERE / "probe.html", out / "probe.html")
                        base += "probe.html" if args.compiled else "probe.html?metadata"
                        browser = [
                            args.chrome, "--headless", "--use-angle=swiftshader", "--enable-unsafe-swiftshader",
                            "--no-first-run",
                            "--disable-background-networking", "--disable-extensions",
                            f"--user-data-dir={root / ('chrome-' + profile)}",
                        ]
                        # Hold the page load until the host settles, including async asset validation.
                        server.finished = threading.Event()
                        result = subprocess.run([*browser, "--dump-dom", base], capture_output=True,
                                                timeout=120, check=True)
                        if not server.finished.is_set():
                            raise RuntimeError("Chrome did not report the Web host result within 60 seconds")
                        if server.result != "/passed" or b'data-result="pass"' not in result.stdout:
                            raise RuntimeError(server.trace)
                        trace = json.loads(server.trace)
                        checks[-1]["trace"] = trace
                        if args.compiled:
                            expected_trace = {
                                "lifecycle": "ok",
                                "input": "ok",
                                "surface": "ok",
                                "identity": "ok",
                                "shutdown": "ok",
                            }
                            if trace != expected_trace or b'data-backend="WebGL2"' not in result.stdout:
                                raise RuntimeError(server.trace)
                            print("PASS WEB_HOST runtime-2d backend=WebGL2 lifecycle=ok input=ok shutdown=ok")
                        elif trace.get("reason") != "runtime_unavailable":
                            raise RuntimeError(server.trace)
                        else:
                            print(profile, "Chrome rejected metadata only")
                finally:
                    server.shutdown()
                    thread.join()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / "verification.json").write_text(json.dumps({"passed": True, "checks": checks}, indent=2),
                                                       encoding="utf-8")


if __name__ == "__main__":
    main()
