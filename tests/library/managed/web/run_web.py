"""Publish the shared LBPORT sample once and replay that exact tree on a browser.

Run with --out <new external directory>. Add --reuse with the same --out for
another browser. --android-serial requires a separately reserved physical device.
"""
import argparse
from contextlib import ExitStack
import hashlib
from http.client import HTTPConnection
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import math
import os
from pathlib import Path
from queue import Queue
import re
import secrets
import shutil
import subprocess
from threading import Thread
import time
from urllib.parse import quote

ROOT = Path(__file__).resolve().parents[4]
PROJECT = Path("probes/library_managed/web")
CONTRACT = Path("tests/library/embed/contract")
LIBRARY = Path("engine/library")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def publish(args):
    workspace = args.out / "source"
    files = {
        PROJECT / name: ROOT / PROJECT / name
        for name in ["NovaWeb.csproj", "Program.cs", "wwwroot/index.html", "wwwroot/main.js"]
    }
    for name in ["nova_transport.cpp", "Transport.cs"]:
        path = PROJECT.parent / "shared" / name
        files[path] = ROOT / path
    for name in ["v04.cpp", "vectors.h", "v04.h"]:
        files[CONTRACT / name] = ROOT / CONTRACT / name
    runtime = args.runtime_snapshot or ROOT / LIBRARY
    # The first library snapshot has only runtime.hpp. Later snapshots also
    # need the public frame declarations and the private queue implementation.
    for headers in [runtime / "public/nova", runtime / "src"]:
        for header in headers.glob("*.hpp"):
            files[LIBRARY / header.relative_to(runtime)] = header
    files[LIBRARY / "src/runtime.cpp"] = runtime / "src/runtime.cpp"
    for rel, source in files.items():
        target = workspace / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    save(args.out / "sources.json", {str(k): digest(workspace / k) for k in files})
    temp = args.out / "temp"
    temp.mkdir()
    env = dict(os.environ, DOTNET_CLI_HOME=str(args.out / "home"), TEMP=str(temp), TMP=str(temp),
               DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               NUGET_PACKAGES=str(args.out / "packages"))
    cmd = ["dotnet", "publish", "NovaWeb.csproj", "-c", "Release", "-o", str(args.out / "publish")]
    if args.feed:
        cmd.extend(["--source", str(args.feed.resolve())])
    with (args.out / "build.log").open("wb") as log:
        for command in [["dotnet", "--info"], cmd]:
            log.write((subprocess.list2cmdline(command) + "\n").encode())
            log.flush()
            subprocess.run(command, cwd=workspace / PROJECT, env=env, stdout=log,
                           stderr=subprocess.STDOUT, check=True)


def manifest(root):
    paths = {file.relative_to(root).as_posix(): digest(file)
             for file in sorted(root.rglob("*")) if file.is_file()}
    if not {"index.html", "main.js", "_framework/dotnet.js"}.issubset(paths):
        raise RuntimeError("Missing browser startup files")
    if not any(name.startswith("_framework/dotnet.native") and name.endswith(".wasm") for name in paths):
        raise RuntimeError("Missing native WebAssembly payload")
    return paths


def receive(root, results, token, run):
    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(root), **kwargs)

        def end_headers(self):
            self.send_header("Cache-Control", "no-store")
            super().end_headers()

        def log_message(self, format, *args):
            super().log_message("%s", (format % args).replace(token, "<redacted>"))

        def do_POST(self):
            size = int(self.headers.get("Content-Length", "0"))
            if self.path != "/result/" + token or not 0 < size <= 65536:
                self.send_error(400)
                return
            data = json.loads(self.rfile.read(size))
            # A lost ADB connection can interrupt cleanup after a successful
            # POST. Preserve the raw response separately from an accepted run.
            save(run / "response.json", data)
            self.send_response(204)
            self.end_headers()
            results.put(data)

    return ThreadingHTTPServer(("127.0.0.1", 0), Handler)


def chrome_request(port, method, endpoint):
    # Do not use the system proxy for ADB's loopback endpoint.
    connection = HTTPConnection("127.0.0.1", port, timeout=20)
    try:
        connection.request(method, "/json/" + endpoint)
        response = connection.getresponse()
        body = response.read()
        if response.status != 200:
            raise RuntimeError(f"Chrome returned {response.status}: {body[:200]}")
        return body
    finally:
        connection.close()


def find_probe_tab(devtools, url):
    tabs = json.loads(chrome_request(devtools, "GET", "list"))
    if not isinstance(tabs, list) or not all(isinstance(tab, dict) for tab in tabs):
        return None
    matches = [tab.get("id") for tab in tabs if tab.get("type") == "page" and tab.get("url") == url]
    if len(matches) != 1 or not isinstance(matches[0], str) or not matches[0]:
        return None
    target = matches[0]
    return target if sum(tab.get("id") == target for tab in tabs) == 1 else None


def close_probe_tab(devtools, target, url):
    # An ID captured at launch can outlive the document. Recheck ownership
    # immediately before close, including the unique fragment of this run.
    try:
        current = find_probe_tab(devtools, url)
    except (OSError, ValueError, RuntimeError):
        raise RuntimeError("Could not recheck Chrome tab. No close attempted.") from None
    if current != target:
        raise RuntimeError("Chrome tab ID or URL changed or ambiguous. No close attempted.")
    chrome_request(devtools, "GET", "close/" + quote(target, safe=""))


def start_android(args, port, token, cleanup, run):
    adb = [str(args.adb), "-P", str(args.adb_port), "-s", args.android_serial]
    # The device port and the DevTools forward both belong to this run only.
    remote = int(subprocess.check_output(adb + ["reverse", "--no-rebind", "tcp:0", f"tcp:{port}"]))
    cleanup.callback(subprocess.run, adb + ["reverse", "--remove", f"tcp:{remote}"], check=True)
    url = f"http://127.0.0.1:{remote}/index.html#{token}"
    # Record only an exact-match digest, never the one-use receipt secret.
    session = {"serial": args.android_serial, "adbPort": args.adb_port, "server": port,
               "reverse": remote, "urlSha256": hashlib.sha256(url.encode()).hexdigest()}
    save(run / "android.json", session)
    devtools = int(subprocess.check_output(adb + [
        "forward", "--no-rebind", "tcp:0", "localabstract:chrome_devtools_remote"]))
    cleanup.callback(subprocess.run, adb + ["forward", "--remove", f"tcp:{devtools}"], check=True)
    session["forward"] = devtools
    save(run / "android.json", session)
    # Launch directly into a fresh tab even if Chrome was not running. Match
    # only the generated URL, never close by position or by current focus.
    launch = subprocess.run(adb + ["shell", "am", "start", "-W", "-a", "android.intent.action.VIEW",
                            "-d", url, "--ez", "create_new_tab", "true", "-p", "com.android.chrome"],
                            capture_output=True)
    if launch.returncode:
        raise RuntimeError(f"Could not launch Chrome (ADB exit {launch.returncode})")
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        try:
            target = find_probe_tab(devtools, url)
        except (OSError, ValueError):
            target = None
        if target is not None:
            cleanup.callback(close_probe_tab, devtools, target, url)
            session["tab"] = target
            save(run / "android.json", session)
            print(f"Android probe tab {target} reverse {remote} forward {devtools}", flush=True)
            return
        time.sleep(0.25)
    raise RuntimeError("Could not identify the test tab. Other tabs left untouched.")


def run_browser(args, root, run):
    results = Queue()
    token = secrets.token_hex(16)
    with receive(root, results, token, run) as server, ExitStack() as cleanup:
        worker = Thread(target=server.serve_forever, daemon=True)
        worker.start()
        port = server.server_port
        chrome = None
        try:
            if args.android_serial:
                start_android(args, port, token, cleanup, run)
            else:
                with (run / "browser.log").open("wb") as log:
                    chrome = subprocess.Popen([str(args.chrome), "--headless=new", "--no-first-run",
                        "--no-default-browser-check", "--disable-background-networking", "--disable-extensions",
                        f"--user-data-dir={run / 'profile'}", f"http://127.0.0.1:{port}/index.html#{token}"],
                        stdout=log, stderr=subprocess.STDOUT)
            return results.get(timeout=180)
        finally:
            server.shutdown()
            worker.join()
            if chrome and chrome.poll() is None:
                chrome.terminate()
                chrome.wait(timeout=30)


def validate(report, android):
    lines = report.get("results")
    if report.get("ok") is not True or not isinstance(lines, list) or len(lines) != 2:
        raise RuntimeError("Managed round trip failed")
    tokens = set()
    for line in lines:
        result = re.fullmatch(
            r"V04 OK vectors=22 staleCallbacks=0 callbacks=1 pointerBits=32 batch=40 result=12 "
            r"instance=([1-9][0-9]{0,9})/([1-9][0-9]{0,9})->([1-9][0-9]{0,9})/([1-9][0-9]{0,9})\r?\n?",
            line if isinstance(line, str) else "")
        if not result or any(int(word) > 0xffffffff for word in result.groups()):
            raise RuntimeError("Unexpected V04 status, layout or token")
        tokens.update([result.groups()[:2], result.groups()[2:]])
    if len(tokens) != 4:
        raise RuntimeError("Reused runtime identity")
    before, after = report.get("before"), report.get("after")
    if not (type(before) is int and type(after) is int and 0 < before < after <= 2**32
            and before % 65536 == after % 65536 == 0 and report.get("detached") is True
            and report.get("readback") == 0x5A):
        raise RuntimeError("WASM growth check failed")
    frames = report.get("frames")
    if not (isinstance(frames, list) and len(frames) == 2 and
            all(type(x) in (float, int) and math.isfinite(x) for x in frames) and 0 <= frames[0] < frames[1]):
        raise RuntimeError("Missing consecutive frame opportunities")
    browser = report.get("browser")
    if not isinstance(browser, str) or not browser or ("Android" in browser) != android:
        raise RuntimeError("Browser platform mismatch")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--runtime-snapshot", type=Path, help="Read public/ and src/ from this library copy")
    parser.add_argument("--feed", type=Path, help="Offline NuGet source for the installed .NET SDK")
    parser.add_argument("--reuse", action="store_true", help="Skip publish and verify every deployed file")
    parser.add_argument("--chrome", default=Path(os.environ.get("ProgramFiles", "")) /
                        "Google/Chrome/Application/chrome.exe")
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--adb-port", default=5037, type=int)
    parser.add_argument("--android-serial")
    args = parser.parse_args()
    args.out = args.out.resolve()
    if args.out.is_relative_to(ROOT):
        parser.error("Use an isolated directory outside the repository")
    root = args.out / "publish/wwwroot"
    recorded = args.out / "manifest.json"
    if not args.reuse:
        args.out.mkdir(parents=True, exist_ok=False)
        publish(args)
        save(recorded, manifest(root))
    identifier = digest(recorded)
    expected = json.loads(recorded.read_text(encoding="utf-8"))
    if manifest(root) != expected:
        raise RuntimeError("Published Web files changed")
    run = args.out / ("run-" + str(time.time_ns()))
    run.mkdir()
    report = run_browser(args, root, run)
    report["manifest"] = identifier
    report["target"] = args.android_serial or "desktop"
    print(json.dumps(report, indent=2, ensure_ascii=True))
    validate(report, android=bool(args.android_serial))
    if manifest(root) != expected or digest(recorded) != report["manifest"]:
        raise RuntimeError("Published Web files changed during the run")
    save(run / "receipt.json", report)


if __name__ == "__main__":
    main()
