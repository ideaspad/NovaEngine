"""Publish the shared LBPORT sample once and replay that exact tree on a browser.

Run with --out <new external directory>. Add --reuse with the same --out for
another browser. --android-serial requires a separately reserved physical device.
Use --verify-receipt PATH PIN and --manifest-pin SHA256 for read-only replay.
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
import sys
from threading import Thread
import time
from urllib.parse import quote

ROOT = Path(__file__).resolve().parents[4]
PROJECT = Path("probes/library_managed/web")
CONTRACT = Path("tests/library/embed/contract")
LIBRARY = Path("engine/library")
MOBILE_WEB = ROOT / "tests/library/platform/mobile_web"
if str(MOBILE_WEB) not in sys.path:
    sys.path.insert(0, str(MOBILE_WEB))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def probe_sources():
    return ([PROJECT / name for name in ("NovaWeb.csproj", "Program.cs", "wwwroot/index.html", "wwwroot/main.js")]
            + [PROJECT.parent / "shared" / name for name in ("nova_transport.cpp", "Transport.cs")]
            + [CONTRACT / name for name in ("v04.cpp", "vectors.h", "v04.h")])


def publish(args):
    workspace = args.out / "source"
    files = {rel: ROOT / rel for rel in probe_sources()}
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
    from run_android_chrome import probe_physical_android

    # Verify the target before creating mappings or starting an application.
    device = probe_physical_android(args.adb, args.android_serial, args.adb_port)
    adb = [str(args.adb), "-P", str(args.adb_port), "-s", args.android_serial]
    # The device port and the DevTools forward both belong to this run only.
    remote = int(subprocess.check_output(adb + ["reverse", "--no-rebind", "tcp:0", f"tcp:{port}"]))
    cleanup.callback(subprocess.run, adb + ["reverse", "--remove", f"tcp:{remote}"], check=True)
    url = f"http://127.0.0.1:{remote}/index.html#{token}"
    # Record only an exact-match digest, never the one-use receipt secret.
    session = {"serial": args.android_serial, "device": device, "adbPort": args.adb_port, "server": port,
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
            if args.android_serial is not None:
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


def android_major(browser):
    from verify_mobile import android_chrome_major, MobileWebError

    try:
        return android_chrome_major(browser)
    except MobileWebError as exc:
        raise RuntimeError("Browser platform mismatch") from exc


def validate(report, android):
    if report.get("syntheticControlOnly", False) is not False:
        raise RuntimeError("Synthetic browser controls cannot be accepted")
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
    if not isinstance(browser, str) or not re.search(r"\b(?:Headless)?Chrome/[0-9]+", browser):
        raise RuntimeError("Chrome browser required")
    ua = browser.casefold()
    if android:
        android_major(browser)
    elif any(token in ua for token in ("android", "iphone", "ipad", "ipod", "mobile/")):
        raise RuntimeError("Browser platform mismatch")
    if "target" in report:
        target = report["target"]
        if (not isinstance(target, str) or not target or any(c.isspace() for c in target)
                or target.casefold().startswith("emulator-") or (target == "desktop") == android):
            raise RuntimeError("Receipt target mismatch")


def check_android_record(device_record, report):
    from verify_mobile import ANDROID_DEVICE_ABI, android_emulator_reason

    serial = report.get("target")
    device = device_record.get("device")
    if (not isinstance(serial, str) or not isinstance(device, dict)
            or device.get("deviceId") != serial or device_record.get("serial") != serial
            or device.get("abi") != ANDROID_DEVICE_ABI
            or not isinstance(device.get("deviceModel"), str) or not device["deviceModel"].strip()
            or android_emulator_reason(serial, device["deviceModel"])
            or not isinstance(device.get("osVersion"), str) or not re.fullmatch(r"Android \S.*", device["osVersion"])
            or not isinstance(device.get("browserVersion"), str)
            or not re.fullmatch(r"[0-9]+(?:\.[0-9]+){3}", device["browserVersion"])
            or android_major(report.get("browser")) != device["browserVersion"].split(".")[0]):
        raise RuntimeError("Android device record disagrees with the Chrome receipt")


def validate_response(response, android):
    """A live POST or archived response must match the full V04 probe protocol."""
    fields = {"browser", "frames", "results", "diagnostics", "ok", "startupMs",
              "before", "after", "detached", "readback"}
    if not isinstance(response, dict) or response.keys() != fields:
        raise RuntimeError("Unexpected fields in the raw browser response")
    if response["diagnostics"] != [] or type(response["readback"]) is not int:
        raise RuntimeError("Expected a clean browser response and integer readback")
    elapsed = response["startupMs"]
    if not (type(elapsed) in (int, float) and 0 <= elapsed <= 2**53 - 1):
        raise RuntimeError("Invalid browser startup duration")
    frames = response["frames"]
    if isinstance(frames, list) and any(type(v) is int and abs(v) > 2**53 - 1 for v in frames):
        raise RuntimeError("Frame time outside exact browser range")
    validate(response, android)
    if not android and (not re.search(r"\b(?:Windows NT|Macintosh|X11|CrOS)\b", response["browser"])
                        or re.search(r"Mobi", response["browser"], re.I)):
        raise RuntimeError("Expected a desktop user agent")


def verify_sources(out, pin):
    """Check archived inputs only. The build generates unrelated intermediates in source/."""
    import verify_mobile as vm

    recorded = vm._load_pinned_json(out / "sources.json", pin)
    required = {path.as_posix() for path in probe_sources()}
    required.update(("engine/library/src/runtime.cpp", "engine/library/public/nova/runtime.hpp"))
    seen = set()
    for name, expected in recorded.items():
        rel = name.replace("\\", "/")
        if (rel.casefold() in seen or (rel not in required and not re.fullmatch(
                r"engine/library/(?:public/nova|src)/[A-Za-z0-9_.-]+\.hpp", rel))):
            raise RuntimeError("Unexpected or duplicate probe source")
        seen.add(rel.casefold())
        path = out / "source"
        vm._check_plain(path)
        for part in rel.split("/"):
            path /= part
            vm._check_plain(path)
        if not path.is_file() or digest(path) != expected:
            raise RuntimeError(f"Archived probe source changed: {rel}")
    if not {rel.casefold() for rel in required}.issubset(seen):
        raise RuntimeError("Incomplete probe source list")
    return len(seen)


def verify_receipt(out, manifest_pin, receipt_path, receipt_pin, android_serial=None, source_pin=None):
    """Recompute deployment, browser payload and platform binding without starting the harness."""
    import verify_mobile as vm

    out, receipt_path = out.absolute(), receipt_path.absolute()
    if receipt_path.name != "receipt.json" or receipt_path.parent.parent != out:
        raise RuntimeError("Receipt must be in a run directory under --out")
    root = out / "publish/wwwroot"
    for item in (out, receipt_path.parent, root.parent, root):
        vm._check_plain(item)
    for item in root.rglob("*"):
        vm._check_plain(item)
    expected = vm._load_pinned_json(out / "manifest.json", manifest_pin)
    if manifest(root) != expected:
        raise RuntimeError("Published Web files changed")
    report = vm._load_pinned_json(receipt_path, receipt_pin)
    if report.get("manifest") != manifest_pin or report.get("target") != (
            android_serial if android_serial is not None else "desktop"):
        raise RuntimeError("Receipt belongs to another deployment or target")
    payload = dict(report)
    del payload["manifest"], payload["target"]
    if android_serial is not None:
        device = vm._load_pinned_json(receipt_path.with_name("android.json"), payload.pop("androidSha256", None))
        check_android_record(device, report)
    elif "androidSha256" in report or os.path.lexists(receipt_path.with_name("android.json")):
        raise RuntimeError("Android evidence cannot identify a desktop run")
    response = receipt_path.with_name("response.json")
    vm._check_plain(response)
    # The independent receipt pin binds this payload, without run-specific annotations.
    recorded = vm._parse_json_object(response.read_bytes(), response)
    if json.dumps(payload, sort_keys=True, allow_nan=False) != json.dumps(recorded, sort_keys=True, allow_nan=False):
        raise RuntimeError("Receipt differs from the raw browser response")
    validate_response(recorded, android=android_serial is not None)
    validate(report, android=android_serial is not None)
    result = {"status": "MATCHED_OFFLINE_ONLY", "deviceExecution": "not_run",
              "platform": "android-chrome" if android_serial is not None else "desktop",
              "userAgent": report["browser"],
              "manifest": manifest_pin, "files": len(expected), "receipt": receipt_pin}
    if source_pin is not None:
        result.update(sources=source_pin, sourceFiles=verify_sources(out, source_pin))
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--runtime-snapshot", type=Path, help="Read public/ and src/ from this library copy")
    parser.add_argument("--feed", type=Path, help="Offline NuGet source for the installed .NET SDK")
    parser.add_argument("--reuse", action="store_true", help="Skip publish and verify every deployed file")
    parser.add_argument("--chrome", default=Path(os.environ.get("ProgramFiles", "")) /
                        "Google/Chrome/Application/chrome.exe")
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--adb-port", default=5037, type=int)
    parser.add_argument("--android-serial")
    parser.add_argument("--verify-receipt", nargs=2, metavar=("PATH", "SHA256"),
                        help="Check a saved run offline, with --android-serial for an Android run")
    parser.add_argument("--manifest-pin", help="Independent manifest.json SHA-256 for replay or --reuse")
    parser.add_argument("--source-pin", help="Also verify the archived sources.json and source copies during replay")
    args = parser.parse_args(argv)
    if args.verify_receipt:
        if args.reuse or not args.manifest_pin:
            parser.error("--verify-receipt requires --manifest-pin and cannot be combined with --reuse")
        path, pin = args.verify_receipt
        try:
            result = verify_receipt(args.out, args.manifest_pin, Path(path), pin, args.android_serial, args.source_pin)
        except (OSError, RuntimeError, ValueError) as exc:
            parser.error(str(exc))
        print(json.dumps(result, sort_keys=True))
        return
    if args.source_pin is not None:
        parser.error("--source-pin requires --verify-receipt")
    if args.manifest_pin is not None and not args.reuse:
        parser.error("--manifest-pin requires --reuse or --verify-receipt")
    if args.android_serial is not None and (not args.android_serial or args.android_serial == "desktop"
            or any(c.isspace() for c in args.android_serial) or args.android_serial.casefold().startswith("emulator-")):
        parser.error("Provide a physical Android serial")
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
    if args.manifest_pin is not None and identifier != args.manifest_pin:
        raise RuntimeError("Published Web manifest differs from the pinned deployment")
    expected = json.loads(recorded.read_text(encoding="utf-8"))
    if manifest(root) != expected:
        raise RuntimeError("Published Web files changed")
    run = args.out / ("run-" + str(time.time_ns()))
    run.mkdir()
    report = run_browser(args, root, run)
    validate_response(report, android=bool(args.android_serial))
    report["manifest"] = identifier
    report["target"] = args.android_serial or "desktop"
    validate(report, android=bool(args.android_serial))
    if args.android_serial:
        path = run / "android.json"
        check_android_record(json.loads(path.read_bytes()), report)
        report["androidSha256"] = digest(path)
    print(json.dumps(report, indent=2, ensure_ascii=True))
    if manifest(root) != expected or digest(recorded) != report["manifest"]:
        raise RuntimeError("Published Web files changed during the run")
    save(run / "receipt.json", report)


if __name__ == "__main__":
    main()
