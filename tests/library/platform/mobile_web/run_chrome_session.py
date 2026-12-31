"""Run a frozen LBSHIP-03 game on one reserved Android Chrome device.

capture writes a new external directory. replay derives the result from the raw
data and an independently supplied digest, without talking to a device.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack, contextmanager
from datetime import datetime, timezone
from hashlib import sha256
import json
import math
from pathlib import Path
import re
import sys
import time

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import cdp_capture as cdp
import check_screenshots as shots
import drive_chrome
import run_android_chrome as chrome
import verify_mobile as vm


def require(ok, reason):
    if not ok:
        raise vm.MobileWebError(reason)


def save(path: Path, value: dict) -> None:
    with path.open("x", encoding="utf8", newline="\n") as f:
        json.dump(value, f, indent=2, sort_keys=True, ensure_ascii=True, allow_nan=False)
        f.write("\n")


def utc() -> str:
    return datetime.now(timezone.utc).isoformat()


def rotation_settings(run) -> tuple[str, str]:
    values = run("shell", "settings get system accelerometer_rotation; settings get system user_rotation").split()
    require(len(values) == 2 and values[0] in ("0", "1") and values[1] in ("0", "1", "2", "3"),
            "Cannot establish the original system rotation")
    return values[0], values[1]


@contextmanager
def system_rotation(run, log: dict):
    original = rotation_settings(run)
    log["original"] = list(original)
    changed = False

    def turn(angle):
        nonlocal changed
        require(not changed and type(angle) is int and angle in (0, 90, 180, 270),
                "Expected a single physical quarter turn")
        require(rotation_settings(run) == original, "Rotation changed outside the test")
        target = "1" if angle in (0, 180) else "0"
        log.update(angle=angle, requested=target)
        # Check the state even if ADB loses the acknowledgement of this write.
        changed = True
        run("shell", "wm", "user-rotation", "lock", target)
        require(rotation_settings(run) == ("0", target), "Android did not confirm the rotation lock")

    try:
        yield turn
    finally:
        if changed:
            current = rotation_settings(run)
            if current != original:
                require(current == ("0", log["requested"]),
                        "Rotation was changed by another actor, refusing to overwrite it")
                run("shell", "wm", "user-rotation", "lock", original[1])
                if original[0] == "1":
                    run("shell", "wm", "user-rotation", "free")
        log["final"] = list(rotation_settings(run))
        require(log["final"] == log["original"], "Original Android rotation was not restored")


def navigate(site, client):
    require(site.check_target() == site.landing_url, "Lost ownership of landing tab")
    client.start()
    require(site.check_target() == site.landing_url, "Target changed before navigation")
    reply = client.send_command("Page.navigate", {"url": site.url}, timeout=30)
    require(not reply.get("errorText") and not reply.get("isDownload"), "Navigation failed")
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        if site.check_target() == site.url:
            return
        client.pump(timeout=0.1)
    raise vm.MobileWebError("Target did not navigate to the frozen game")


def interact(site, client, out, binding, turn, timeout):
    def rotate():
        require(site.check_target() == site.url, "Lost target before rotation")
        geometry = client.evaluate_json("({angle:screen.orientation.angle})")
        turn(geometry.get("angle"))

    with ExitStack() as stack:
        phase = "visible"

        def background():
            nonlocal phase
            require(phase == "visible", "Repeated background request")
            stack.enter_context(site.background_page())
            phase = "hidden"

        def foreground():
            nonlocal phase
            require(phase == "hidden", "No background tab to close")
            stack.close()
            phase = "restored"

        result = drive_chrome.drive(
            client, expected_url=site.url, out=out, timeout=timeout,
            rotate=rotate, background=background, foreground=foreground, binding=binding,
        )
        require(phase == "restored" and site.check_target() == site.url,
                "Original application tab was not restored")
        return result


def validate_cleanup(state):
    transport = state.get("transport", "reverse")
    require(transport in ("device", "reverse"), "Unknown HTTP transport")
    clean = state.get("cleanup", {})
    require(isinstance(clean, dict), "Missing site cleanup results")
    required = ("server", "forward", "tab")
    if transport == "device":
        pin = state.get("deviceHttpPin")
        require(isinstance(pin, str) and re.fullmatch("[0-9a-f]{64}", pin)
                and "reverse" not in state and "reverseRequested" not in state
                and "reverse" not in clean, "Inconsistent device HTTP transport")
    else:
        required += ("reverse",)
        require("deviceHttpPin" not in state, "Inconsistent reverse transport")
    require(state.get("completed") is True and state.get("manual") is False
            and all(clean.get(k) == "ok" for k in required)
            and all(v == "ok" for v in clean.values()), "Site cleanup incomplete")
    pages = state.get("backgrounds")
    require(isinstance(pages, list) and len(pages) == 1 and isinstance(pages[0], dict)
            and pages[0].get("closed") is True
            and pages[0].get("restored") is True and pages[0].get("target")
            and state.get("target") and pages[0]["target"] != state["target"],
            "Secondary page lifecycle incomplete")


def validate_rotation(rotation):
    original = rotation.get("original")
    angle = rotation.get("angle")
    require(isinstance(original, list) and len(original) == 2
            and original[0] in ("0", "1") and original[1] in ("0", "1", "2", "3")
            and original == rotation.get("final")
            and type(angle) is int and angle in (0, 90, 180, 270)
            and rotation.get("requested") == ("1" if angle in (0, 180) else "0"),
            "Unconfirmed rotation")


def validate_phone(state, phone, http, expected):
    """Compare the returned bytes and the response sequence to the frozen package."""
    require(phone.get("schema") == "nova.platform.mobile_web.device_http.v1"
            and phone.get("protocol") == "NOVAHTTP2"
            and phone.get("binaryPin") == state.get("deviceHttpPin")
            and phone.get("deviceId") == http["device"]["deviceId"]
            and type(phone.get("port")) is int and 1024 <= phone["port"] <= 65535
            and phone["port"] == state.get("server")
            and type(phone.get("adbPort")) is int and 1 <= phone["adbPort"] <= 65535
            and phone["adbPort"] == state.get("adbPort")
            and phone.get("cleaned") is True and phone.get("serverClosed") is True
            and type(phone.get("exitCode")) is int and phone["exitCode"] == 0 and "failure" not in phone,
            "Inconsistent phone HTTP identity or cleanup")
    entries = phone.get("echo")
    order = phone.get("sent")
    count = len(expected)
    extra = int(state["launch"] == "intent")
    require(type(phone.get("appCount")) is int and phone["appCount"] == count
            and isinstance(entries, list) and len(entries) == count + extra
            and isinstance(order, list) and type(phone.get("done")) is int
            and phone["done"] == len(order), "Incomplete phone HTTP transfer")
    for entry, name in zip(entries, sorted(expected)):
        require(isinstance(entry, dict) and entry.get("path") == name
                and entry.get("sha256") == expected[name]
                and type(entry.get("bytes")) is int and entry["bytes"] >= 0, "Wrong phone file " + name)
    if extra:
        landing = entries[-1]
        page = b"<!doctype html><meta charset=utf-8><title>Nova</title>"
        require(isinstance(landing, dict) and isinstance(landing.get("path"), str)
                and re.fullmatch(r"nova-landing-[a-f0-9]{32}\.html", landing["path"])
                and landing["path"] not in expected and type(landing.get("bytes")) is int
                and landing["bytes"] == len(page) and landing.get("sha256") == sha256(page).hexdigest()
                and order and order[0] == count, "Wrong phone landing page")
        url = f"http://127.0.0.1:{phone['port']}/{landing['path']}"
        require(sha256(url.encode()).hexdigest() == state.get("landingSha256"),
                "Phone landing page does not match the opened tab")
    served = []
    for index in order:
        require(type(index) is int and 0 <= index < len(entries), "Invalid phone HTTP response index")
        if index < count:
            served.append(dict(entries[index], status=200))
    require(json.dumps(served, sort_keys=True) == json.dumps(http["httpResponses"], sort_keys=True),
            "Phone HTTP responses differ from the game session")


def validate_navigation(state, commands):
    """Bind the recorded page to the same loopback service and unique test launch."""
    nav = [item.get("params") for item in commands if item.get("method") == "Page.navigate"]
    require(len(nav) == 1 and isinstance(nav[0], dict) and set(nav[0]) == {"url"},
            "Expected one controlled game navigation")
    url = nav[0]["url"]
    port = state.get("server") if state["transport"] == "device" else state.get("reverse")
    require(type(port) is int and 1024 <= port <= 65535 and isinstance(url, str),
            "Invalid game URL or HTTP port")
    base = f"http://127.0.0.1:{port}"
    match = re.fullmatch(re.escape(base) + r"/index\.html#([0-9a-f]{32})", url)
    require(match and sha256(url.encode()).hexdigest() == state.get("urlSha256"),
            "Navigation differs from the controlled game URL")
    if state["launch"] == "intent":
        landing = f"{base}/nova-landing-{match[1]}.html"
        require(sha256(landing.encode()).hexdigest() == state.get("landingSha256"),
                "Landing page and game belong to different launches")


def validate_images(manifest, files):
    stages = ["first", "touch", "cancel", "rotated", "resumed", "restored", "recoveredTouch"]
    images = manifest.get("shots")
    require(isinstance(images, list) and all(isinstance(s, dict) for s in images)
            and [s.get("name") for s in images] == stages, "Incomplete interaction screenshots")
    for stage, item in zip(stages, images):
        file = stage + ".png"
        require(item.get("file") == file and "drive/" + file in files
                and item.get("sha256") == files["drive/" + file], "Unbound screenshot " + stage)


def validate_capture_device(meta, rotation, http):
    device = http.get("device")
    require(isinstance(device, dict) and device.get("abi") == vm.ANDROID_DEVICE_ABI
            and isinstance(device.get("deviceId"), str) and not vm.android_emulator_reason(device["deviceId"])
            and device["deviceId"] == meta.get("deviceId") == rotation.get("deviceId"),
            "Chrome capture, HTTP and rotation require the same physical Android ARM64 device")


def validate_capture_shots(manifest, files):
    validate_images(manifest, files)
    require(manifest.get("syntheticControlOnly", False) is False
            and all(s.get("syntheticControlOnly", False) is False for s in manifest["shots"]),
            "Synthetic Chrome screenshots rejected")
    require([s.get("expectedColor") for s in manifest["shots"]] ==
            ["red", "green", "red", "red", "red", "red", "green"],
            "Screenshot sequence differs from the Chrome driver")


def replay_observations(commands, messages):
    """Keep the driver's measurements in wire order, including the console events."""
    collector = cdp.CdpEventCollector()
    images = 0
    observations = []
    for message in messages:
        request = message.get("id")
        if request is not None:
            require(type(request) is int and 1 <= request <= len(commands), "Unknown CDP response")
            command = commands[request - 1]
            result = message.get("result", {})
            require(type(command.get("id")) is int and command["id"] == request and isinstance(result, dict),
                    "Mismatched CDP command and response")
            remote = result.get("result", {})
            value = remote.get("value") if isinstance(remote, dict) else None
            if command.get("method") == "Page.captureScreenshot":
                images += 1
            if "product" in result or "Browser" in result:
                require(command.get("method") == "Browser.getVersion", "Unbound browser version")
            if isinstance(value, dict):
                params = command.get("params", {})
                require(isinstance(params, dict) and value.get("syntheticControlOnly", False) is False,
                        "Invalid or synthetic Chrome observation")
                expr = params.get("expression")
                for marker in ("__novaTelemetry", "__novaRotation", "__novaPostStop"):
                    if marker not in value:
                        continue
                    require(value[marker] is True and command.get("method") == "Runtime.evaluate"
                            and params.get("returnByValue") is True, "Unbound Chrome observation")
                    if marker == "__novaTelemetry":
                        require(expr == cdp.TELEMETRY_EXPRESSION and not collector.has_stopped()
                                and value.get("webdriver") is False and value.get("emulated") is False
                                and any(e["event"] == "present" for e in collector.events),
                                "Chrome telemetry must follow first presentation")
                    elif marker == "__novaRotation":
                        require(isinstance(expr, str) and expr.startswith("(window.top === window && location.href === ")
                                and expr.endswith(" ? (" + cdp.ROTATION_EXPRESSION + ") : ({wrongPage:true})"),
                                "Wrong rotation measurement")
                    else:
                        require(expr == cdp.POST_STOP_INSPECT_EXPRESSION and collector.has_stopped(),
                                "Chrome post-stop inspection must follow stopped")
                        require(value.get("novaInspectPresentAfterStop") is False
                                and "novaInspectAfterStop" in value and value["novaInspectAfterStop"] is None,
                                "Chrome stopped without removing novaInspect")
                    observations.append((marker, images))
        collector.feed(message)
    require(observations == [("__novaTelemetry", 0), ("__novaRotation", 3),
                             ("__novaRotation", 3), ("__novaPostStop", 7)],
            "Missing or misplaced Chrome environment, rotation or post-stop observation")
    return collector


def capture(args):
    out = args.out.resolve()
    require(not out.is_relative_to(_HERE.parents[3]), "Use a fresh directory outside the repository")
    require(math.isfinite(args.timeout) and 0 < args.timeout <= 3600, "Invalid operation timeout")
    require((args.device_http is None) == (args.device_http_pin is None),
            "Device HTTP binary and pin must be supplied together")
    if args.device_http is not None:
        require(cdp.pin_file(args.device_http) == args.device_http_pin, "Wrong device HTTP binary")
    info = vm.load_frozen_web_matrix(args.matrix, args.matrix_pin)
    build, _ = chrome.load_pinned_app_tree(info, args.package_key, args.package_dir)
    binding = dict(packageKey=args.package_key, matrixPin=info["matrixPin"],
                   receiptPin=build["receipt"], buildId=build["buildId"])
    out.mkdir(parents=True, exist_ok=False)
    run = chrome._adb(args.adb, args.serial, args.adb_port)
    rotation = {"deviceId": args.serial}
    started = utc()
    try:
        with chrome.controlled_site(
            matrix=args.matrix, matrix_pin=args.matrix_pin, package_key=args.package_key,
            package_dir=args.package_dir, adb=args.adb, serial=args.serial,
            adb_port=args.adb_port, out=out / "http.json", launch=args.launch,
            device_http=args.device_http, device_http_pin=args.device_http_pin,
        ) as site:
            with system_rotation(run, rotation) as turn:
                with cdp.CdpSessionClient(
                    site.ws_url, raw_path=out / "cdp.ndjson", commands_path=out / "commands.ndjson"
                ) as client:
                    navigate(site, client)
                    result = interact(site, client, out, binding, turn, args.timeout)
            save(out / "driver.json", result)
    finally:
        save(out / "rotation.json", rotation)
    state = json.loads((out / "http.lifecycle.json").read_bytes())
    validate_cleanup(state)
    validate_rotation(rotation)
    require(state.get("launch") == args.launch
            and state.get("deviceHttpPin") == args.device_http_pin, "Unexpected Chrome launch or HTTP server")
    files = {p.relative_to(out).as_posix(): cdp.pin_file(p)
             for p in sorted(out.rglob("*")) if p.is_file()}
    save(out / "capture.json", dict(schema="nova.platform.mobile_web.chrome_capture.v1",
                                    deviceId=args.serial,
                                    start=started, end=utc(), files=files, launch=args.launch,
                                    transport=state["transport"], deviceHttpPin=args.device_http_pin, **binding))
    return cdp.pin_file(out / "capture.json")


def review(matrix, matrix_pin, capture_path, capture_pin, out):
    info = vm.load_frozen_web_matrix(matrix, matrix_pin)
    meta = cdp.load_pinned_json(capture_path, capture_pin)
    require(meta.get("syntheticControlOnly", False) is False, "Synthetic Chrome capture rejected")
    require(meta.get("schema") == "nova.platform.mobile_web.chrome_capture.v1"
            and meta.get("matrixPin") == info["matrixPin"], "Wrong capture or matrix")
    key = meta.get("packageKey")
    build = info["builds"].get(key)
    require(build and meta.get("receiptPin") == build["receipt"]
            and meta.get("buildId") == build["buildId"], "Wrong package")
    base = capture_path.resolve().parent
    files = meta["files"]
    require(isinstance(files, dict) and {"http.lifecycle.json", "rotation.json", "http.json",
            "cdp.ndjson", "commands.ndjson", "driver.json", "drive/actions.jsonl",
            "drive/screenshots.json"}.issubset(files), "Incomplete capture")
    for name, digest in files.items():
        path = base / name
        require(path.resolve().is_relative_to(base) and path.relative_to(base).as_posix() == name,
                "Invalid capture path")
        require(cdp.pin_file(path) == digest, "Capture has changed: " + name)
    state = cdp.load_pinned_json(base / "http.lifecycle.json", files["http.lifecycle.json"])
    validate_cleanup(state)
    require(state.get("schema") == "nova.platform.mobile_web.chrome_lifecycle.v1"
            and meta.get("launch") in ("cdp", "intent") and state.get("launch") == meta["launch"]
            and meta.get("transport") in ("device", "reverse")
            and state.get("transport") == meta.get("transport")
            and state.get("deviceHttpPin") == meta.get("deviceHttpPin"), "HTTP transport mismatch")
    commands = cdp.load_pinned_cdp_messages(base / "commands.ndjson", files["commands.ndjson"])
    validate_navigation(state, commands)
    if state.get("transport") == "device":
        require("http.phone.json" in files
                and state.get("deviceHttpReportSha256") == files["http.phone.json"],
                "Missing pinned device HTTP report")
    rotation = cdp.load_pinned_json(base / "rotation.json", files["rotation.json"])
    validate_rotation(rotation)
    driver = cdp.load_pinned_json(base / "driver.json", files["driver.json"])
    require(all(row.get("syntheticControlOnly", False) is False for row in (state, rotation, driver)),
            "Synthetic Chrome source record rejected")
    require(driver.get("manifest") == "drive/screenshots.json" and driver.get("shots") == 7
            and driver.get("actions") == "drive/actions.jsonl"
            and driver.get("sha256") == files["drive/screenshots.json"], "Driver manifest mismatch")
    http = cdp.load_pinned_http_capture(base / "http.json", files["http.json"])
    validate_capture_device(meta, rotation, http)
    if state.get("transport") == "device":
        phone = cdp.load_pinned_json(base / "http.phone.json", files["http.phone.json"])
        require(phone.get("syntheticControlOnly", False) is False, "Synthetic Chrome HTTP record rejected")
        validate_phone(state, phone, http, build["files"])
    logs = cdp.load_pinned_cdp_messages(base / "cdp.ndjson", files["cdp.ndjson"])
    collector = replay_observations(commands, logs)
    session = cdp.assemble_session(info, http, collector, expected_package_key=key,
                                   require_android_rotation=True)
    require(session["observation"]["rotation"][0]["angle"] == rotation["angle"],
            "Chrome and Android disagree about the initial rotation")
    require(any(e["event"] == "release" and "gameFrames" in e for e in session["events"]),
            "Missing original Chrome runtime release counters")
    from check_touch_rotation_lifecycle import verify_capture_log_data
    verify_capture_log_data(session, matrix_info=info, require_android_rotation=True)
    out = out.resolve()
    require(not out.is_relative_to(_HERE.parents[3]), "Use an external review directory")
    out.mkdir(parents=True, exist_ok=False)
    session_path = out / "session.json"
    cdp.write_pinned_session(session, session_path, info, pin_out=out / "session.pin.json")
    pin = cdp.pin_file(session_path)
    verdict = vm.verify_session(info, session_path, pin, require_android_rotation=True)
    shot_path = base / "drive/screenshots.json"
    shot_pin = files["drive/screenshots.json"]
    manifest = cdp.load_pinned_json(shot_path, shot_pin)
    validate_capture_shots(manifest, files)
    picture_result = shots.verify_screenshot_manifest(
        shot_path, shot_pin, session_path=session_path, session_pin=pin,
        commands_path=base / "commands.ndjson", commands_pin=files["commands.ndjson"],
        cdp_path=base / "cdp.ndjson", cdp_pin=files["cdp.ndjson"],
    )
    save(out / "screens.json", picture_result)
    save(out / "verdict.json", verdict)
    return dict(packageKey=key, capturePin=capture_pin, sessionPin=pin,
                screenshots=7, result=verdict["status"], scope="android-chrome")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="action", required=True)
    live = modes.add_parser("capture")
    offline = modes.add_parser("replay")
    for cmd in (live, offline):
        cmd.add_argument("--matrix", required=True, type=Path)
        cmd.add_argument("--matrix-pin", required=True)
        cmd.add_argument("--out", required=True, type=Path)
    live.add_argument("--adb", type=Path, required=True)
    live.add_argument("--adb-port", type=int, required=True)
    live.add_argument("--serial", required=True)
    live.add_argument("--launch", choices=("cdp", "intent"), default="cdp")
    live.add_argument("--device-http", type=Path, help="Use a pinned loopback server on the phone")
    live.add_argument("--device-http-pin", help="Expected SHA-256 of the ARM64 HTTP server")
    live.add_argument("--package-key", required=True)
    live.add_argument("--package-dir", required=True, type=Path)
    live.add_argument("--timeout", type=float, default=180.0)
    offline.add_argument("--capture", type=Path, required=True)
    offline.add_argument("--capture-pin", required=True)
    args = parser.parse_args(argv)
    if args.action == "capture":
        pin = capture(args)
        print("capture", pin, flush=True)
        verdict = review(args.matrix, args.matrix_pin, args.out / "capture.json",
                         pin, args.out / "review")
    else:
        verdict = review(args.matrix, args.matrix_pin, args.capture, args.capture_pin, args.out)
    print(json.dumps(verdict, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
