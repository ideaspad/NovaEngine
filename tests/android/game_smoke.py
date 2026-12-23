"""Opt-in local Android game smoke check. Operates on one authorized, unlocked device."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import time


VULKAN_1_1 = 0x00401000
VULKAN_1_3 = 0x00403000
# vulkan_requirements.hpp keeps the legacy Loader13 bit at zero.
MISSING_LOADER_11 = 1 << 17


def require(value, message):
    if not value:
        raise RuntimeError(message)


def check_launch(report, logs, expect_old_vulkan_loader=False):
    """Validate the entire cold-start window, including messages after first present."""
    identity = "Native package SHA256=" + report["nativePackageSha256"]
    require(identity in logs, "wrong native package")
    launch = logs.split(identity, 1)[1]
    rejection = re.search(r"requires Vulkan loader 1\.1\b", launch)
    if expect_old_vulkan_loader:
        startup = re.search(r"Vulkan stage=0 loader=([0-9a-f]+) instanceMissing=([0-9a-f]+)\b", launch)
        require(report["backend"] == "Vulkan" and startup and int(startup[1], 16) < VULKAN_1_1
                and int(startup[2], 16) & MISSING_LOADER_11 and rejection and "Presented " not in logs
                and "Vulkan stage=8 " not in launch, "expected a Vulkan loader rejection with no fallback")
        return startup[1]
    # NovaGame logs Presented once per attachment. Recreating the device can
    # otherwise hide a failed second frame behind a series of good first frames.
    failure = re.search(r"^.*(?:\b[EFA](?:\s+|/)NovaGame\s*[:(]|\bframe failed\b|"
                        r"\bRHI\.\w+ \[\d+]|\bdevice or swapchain unavailable\b).*$", logs, re.M)
    if failure:
        raise RuntimeError("game error during smoke check: " + failure[0].strip())
    require(logs.count("Native package SHA256=") == 1, "unexpected game restart or mixed launch logs")
    presented = re.search(r"Presented " + re.escape(report["buildId"]) + r"(?=\s|$)", launch)
    require(presented and not rejection, "first frame was not presented")
    require(logs.count("Presented ") == 1 and len(re.findall(r"\bswapchain \d+x\d+", logs)) <= 1,
            "unexpected reattachment during cold start")
    before = launch[:presented.start()]
    if report["backend"] == "GLES3":
        require("Vulkan stage=" not in logs, "unexpected Vulkan startup in GLES3 game")
        return
    ready = re.search(r"Vulkan stage=8 loader=([0-9a-f]+) instanceMissing=0 instance=([0-9a-f]+) "
                      r"selected=(\d+) deviceAPI=([0-9a-f]+) enabled=([0-9a-f]+) path=(classic|modern|enhanced)(?=\s|$)", before)
    require(report["backend"] == "Vulkan" and ready, "missing Vulkan startup before first frame")
    require(logs.count("Vulkan stage=") == 1, "unexpected Vulkan device recreation")
    loader, instance, device, enabled = (int(ready[i], 16) for i in (1, 2, 4, 5))
    require(int(ready[3]) < 16 and max(loader, device) < (1 << 29)
            and VULKAN_1_1 <= enabled <= min(instance, device)
            and instance in (VULKAN_1_1, VULKAN_1_3) and instance <= loader,
            "invalid Vulkan version negotiation")
    # Startup::Record enables 1.1 for classic and 1.3 for both modern paths.
    expected_version = VULKAN_1_1 if ready[6] == "classic" else VULKAN_1_3
    require(enabled == expected_version, "Vulkan path disagrees with enabled version")


def review_log(report, logs, path, expect_old_vulkan_loader=False):
    path.write_text(logs, encoding="utf-8")
    return check_launch(report, logs, expect_old_vulkan_loader)


def check_resize(report, logs, landscape):
    """Require a healthy in-place resize followed by a real present on that generation."""
    require(logs.count("Native package SHA256=") == 1 and
            len(re.findall(r"\bswapchain \d+x\d+", logs)) == 1, "resize restarted game or graphics device")
    require(not re.search(r"\b[EFA]\s+NovaGame\s*:|\bframe failed\b|\bRHI\.\w+ \[\d+]", logs),
            "game reported an error during resize")
    transitions = list(re.finditer(r"surface_resize generation=(\d+) size=(\d+)x(\d+)", logs))
    require(transitions and all(i[1] == "1" for i in transitions), "missing resize or changed device generation")
    last = transitions[-1]
    w, h = int(last[2]), int(last[3])
    require(w != h and (w > h) == landscape, "unexpected orientation")
    require("Presented " + report["buildId"] in logs[last.end():], "resize never presented")
    return {"generation": int(last[1]), "width": w, "height": h}


def check_vfx_dispatch(report, logs, *, generation=1, history=None):
    require(report["backend"] == "Vulkan", "VFX dispatch check requires Vulkan")
    samples = re.findall(r"vfx_dispatch_draw generation=(\d+) particles=(\d+) side=(\d+) step=(\d+)\b"
                         r"(?: first=(\d+) history=(\d+)\b)?", logs)
    require(len(samples) == 1, "expected one first VFX dispatch per device")
    actual, particles, side, step = map(int, samples[0][:4])
    require(actual == generation and particles > 0 and side > 0, "invalid VFX dispatch")
    result = {"generation": generation, "particles": particles, "textureSide": side, "step": step}
    if samples[0][4]:
        result.update(firstStep=int(samples[0][4]), historyCapacity=int(samples[0][5]))
    if history is not None:
        require(history > 0 and history == result.get("historyCapacity"), "unexpected VFX history")
    return result


def check_recovery(report, logs):
    generations = re.findall(r"Startup run=(\d+) gen=(\d+) backend=\w+ .*outcome=ready", logs)
    require(len(generations) == 2 and generations[0][0] == generations[1][0] and
            [i[1] for i in generations] == ["1", "2"], "expected same-session recovery from gen 1 to 2")
    require(logs.count("Native package SHA256=") == 1 and logs.count("Runtime2D initialized") == 1,
            "unexpected game restart")
    require(not re.search(r"\b[EFA]\s+NovaGame\s*:|\bframe failed\b|\bRHI\.\w+ \[\d+]", logs),
            "game error during recovery")
    require("Presented " + report["buildId"] in logs.rsplit("Startup run=", 1)[-1],
            "replacement device never presented")


def rotate_and_restore(adb, observe):
    """Exercise both orientations on a dedicated phone. Always restore the user's rotation settings."""
    def read(key):
        return adb("shell", "settings", "get", "system", key)

    def write(key, value):
        adb("shell", "settings", "put", "system", key, value)

    auto = read("accelerometer_rotation")
    rotation = read("user_rotation")
    require(auto in ("0", "1") and rotation in ("0", "1", "2", "3"), "unknown rotation state")
    try:
        write("accelerometer_rotation", "0")
        for angle in ("1", "0"):
            write("user_rotation", angle)
            observe(angle)
    finally:
        try:
            write("user_rotation", rotation)
        finally:
            write("accelerometer_rotation", auto)
        require(read("user_rotation") == rotation and read("accelerometer_rotation") == auto,
                "could not restore device rotation settings")


def run(args, *, measure=None):
    root = args.apk.resolve(strict=True).parent
    report = json.loads((root / "audit.json").read_bytes())
    app = report["applicationId"]
    require(re.fullmatch(r"com\.novaengine\.game\.g[0-9a-f]{24}", app), "invalid application ID")
    require(args.apk.name in ("game.apk", "universal.apk"), "expected the audited APK or universal APK")
    sha = hashlib.sha256(args.apk.read_bytes()).hexdigest()
    require(sha == report["archives"][args.apk.name], "APK changed after audit")
    out = args.output.resolve()
    require(not out.is_relative_to(Path(__file__).resolve().parents[2]), "use external output")
    out.mkdir(parents=True)

    def adb(*command, timeout=12, binary=False):
        data = subprocess.check_output([args.adb, "-s", args.serial, *command], timeout=timeout)
        return data if binary else data.decode("utf-8", errors="replace").strip()

    def unlocked():
        require("mWakefulness=Awake" in adb("shell", "dumpsys", "power"), "screen off")
        policy = adb("shell", "dumpsys", "window", "policy")
        for flag in ("showing", "inputRestricted"):
            require(re.findall(r"^\s*" + flag + r"=(\w+)", policy, re.M) == ["false"], "lock state uncertain")

    def foreground():
        unlocked()
        window = adb("shell", "dumpsys", "window")
        focus = [line for line in window.splitlines() if "mCurrentFocus=" in line]
        require(len(focus) == 1 and app + "/com.novaengine.game.GameActivity" in focus[0], "game not focused")
        require(adb("shell", 'dumpsys input_method | grep -o "mInputShown=[a-z]*"') == "mInputShown=false",
                "input method may obscure the game")

    def capture(name):
        foreground()
        image = adb("exec-out", "screencap", "-p", binary=True)
        foreground()
        require(image.startswith(b"\x89PNG"), "invalid capture")
        (out / name).write_bytes(image)

    def installed_sha():
        package = adb("shell", "pm", "path", app)
        require(re.fullmatch(r"package:/data/app/[\w/+=.~%-]+/base\.apk", package), "unknown install location")
        return adb("shell", "sha256sum", package[8:]).split()[0]

    require(adb("get-state") == "device", "device not authorized")
    # Android 11 cmd package help returns 255 even when it prints the option list.
    help_text = subprocess.run([args.adb, "-s", args.serial, "shell", "cmd", "package", "help"],
                               stdout=subprocess.PIPE, timeout=12).stdout
    require(b"-R: disallow replacement" in help_text, "missing no-replace support")
    unlocked()
    def idle():
        if not getattr(args, "idle_launcher", False):
            return
        launcher = adb("shell", "cmd", "package", "resolve-activity", "--brief", "-a",
                       "android.intent.action.MAIN", "-c", "android.intent.category.HOME").splitlines()[-1]
        package = launcher.partition("/")[0]
        require("/" in launcher and re.fullmatch(r"[a-zA-Z0-9_.]+", package), "unknown launcher")
        windows = adb("shell", "dumpsys", "window")
        focus = [line for line in windows.splitlines() if "mCurrentFocus=" in line]
        require(len(focus) == 1 and package + "/" in focus[0], "phone not on launcher")

    idle()
    require(not adb("shell", "pm", "list", "packages", "-u", app), "application already present")
    proc = stream = None
    installed = adb("install", "-R", "--user", "current", str(args.apk.resolve()), timeout=90)
    require("Success" in installed.splitlines(), "install refused")
    try:
        require(installed_sha() == sha, "installed APK differs from audit")
        unlocked()
        idle()
        start = adb("shell", "date", "+%m-%d_%H:%M:%S.000").replace("_", " ")
        if measure is not None:
            # A 30-minute run can wrap Android's log ring. Keep only the
            # game tag on the host and reject an interrupted stream.
            stream = (out / "live.log").open("wb")
            proc = subprocess.Popen([str(args.adb), "-s", args.serial, "logcat", "-v", "threadtime",
                                     "-T", start, "NovaGame:V", "*:S"], stdout=stream,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        result = adb("shell", "am", "start", "-W", "-n", app + "/com.novaengine.game.GameActivity", timeout=40)
        (out / "launch.txt").write_text(result, encoding="utf-8")
        time.sleep(4)
        logcat = ("logcat", "-d", "-v", "threadtime", "-T", start, "NovaGame:V", "*:S")

        def read_logs():
            if proc is None:
                return adb(*logcat)
            require(proc.poll() is None, "live log stream stopped")
            return (out / "live.log").read_text(encoding="utf8", errors="replace")

        logs = read_logs()
        rejected_loader = review_log(report, logs, out / "game.log", args.expect_old_vulkan_loader)
        if args.expect_old_vulkan_loader:
            print("Rejected unsupported Vulkan loader", rejected_loader, args.apk.name)
            return
        if args.capture:
            capture("presented.png")
        for index, (x, y) in enumerate(args.tap):
            extent = re.findall(r"swapchain (\d+)x(\d+)", logs)
            require(extent and 0 <= x < int(extent[-1][0]) and 0 <= y < int(extent[-1][1]),
                    "tap outside game surface")
            foreground()
            adb("shell", "input", "tap", str(x), str(y))
            time.sleep(1)
            if args.capture:
                capture(f"tap-{index}.png")
        # Recheck the full interval, including captures and all taps. Keep a
        # second log even for a launch with no scripted interaction.
        final_logs = read_logs()
        review_log(report, final_logs, out / ("interaction.log" if args.tap else "final.log"))
        history = getattr(args, "require_vfx_history", None)
        if args.require_vfx or history is not None:
            evidence = check_vfx_dispatch(report, final_logs, history=history)
            (out / "vfx-dispatch.json").write_text(json.dumps(evidence), encoding="utf-8")
        if measure is not None:
            foreground()
            measure(adb, report, out)
            foreground()
            review_log(report, read_logs(), out / "after-measure.log")
            if args.capture:
                capture("after-measure.png")
        if args.rotate:
            sizes = re.findall(r"swapchain (\d+)x(\d+)", logs)
            require(sizes and int(sizes[0][0]) < int(sizes[0][1]), "rotation check requires a portrait phone")
            foreground()
            results = []

            def observe(angle):
                time.sleep(3)
                foreground()
                interval = read_logs()
                (out / f"rotation-{angle}.log").write_text(interval, encoding="utf-8")
                results.append(check_resize(report, interval, angle == "1"))
                if args.capture:
                    capture(f"rotation-{angle}.png")

            rotate_and_restore(adb, observe)
            (out / "rotation.json").write_text(json.dumps(results), encoding="utf-8")
        if args.resume:
            foreground()
            pid = adb("shell", "pidof", app)
            require(pid.isdecimal(), "unknown game PID")
            adb("shell", "input", "keyevent", "KEYCODE_HOME")
            time.sleep(2)
            unlocked()
            idle()
            resumed = adb("shell", "am", "start", "-W", "--activity-single-top", "-n",
                          app + "/com.novaengine.game.GameActivity", timeout=40)
            (out / "resume.txt").write_text(resumed, encoding="utf-8")
            time.sleep(3)
            foreground()
            require(adb("shell", "pidof", app) == pid, "game process changed on resume")
            interval = read_logs()
            (out / "resume.log").write_text(interval, encoding="utf-8")
            check_recovery(report, interval)
            if history is not None:
                evidence = check_vfx_dispatch(report, interval.rsplit("Startup run=", 1)[-1],
                                              generation=2, history=history)
                (out / "vfx-resumed.json").write_text(json.dumps(evidence), encoding="utf-8")
            if args.capture:
                capture("resumed.png")
        print("Presented", report["buildId"], args.apk.name)
    finally:
        try:
            if proc is not None and proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=10)
        finally:
            if stream is not None:
                stream.close()
            require(installed_sha() == sha, "app changed, skipping removal")
            require("Success" in adb("uninstall", app), "diagnostic package cleanup failed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", type=Path, required=True)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--adb", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--capture", action="store_true")
    parser.add_argument("--require-vfx", action="store_true",
                        help="Require a successful game-driven Vulkan VFX dispatch and draw before rotation")
    parser.add_argument("--require-vfx-history", type=int,
                        help="Require this nonzero Vulkan trail capacity, including after --resume")
    parser.add_argument("--idle-launcher", action="store_true",
                        help="Require the launcher before installation, start and resume")
    parser.add_argument("--rotate", action="store_true",
                        help="Temporarily rotate an authorized portrait phone and verify same-device presentation")
    parser.add_argument("--resume", action="store_true",
                        help="Exercise HOME and verify a replacement device presents in the same game session")
    parser.add_argument("--tap", action="append", nargs=2, type=int, default=[], metavar=("X", "Y"))
    parser.add_argument("--expect-old-vulkan-loader", action="store_true",
                        help="expect startup rejection on a Vulkan loader below 1.1")
    run(parser.parse_args())
