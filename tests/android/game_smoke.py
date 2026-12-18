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
                      r"selected=(\d+) deviceAPI=([0-9a-f]+) enabled=([0-9a-f]+) path=(classic|enhanced)\b", before)
    require(report["backend"] == "Vulkan" and ready, "missing Vulkan startup before first frame")
    require(logs.count("Vulkan stage=") == 1, "unexpected Vulkan device recreation")
    loader, instance, device, enabled = (int(ready[i], 16) for i in (1, 2, 4, 5))
    require(int(ready[3]) < 16 and max(loader, device) < (1 << 29)
            and VULKAN_1_1 <= enabled <= min(instance, device)
            and instance <= loader, "invalid Vulkan version negotiation")
    require(ready[6] == "classic" or enabled >= VULKAN_1_3, "enhanced Vulkan requires 1.3")


def review_log(report, logs, path, expect_old_vulkan_loader=False):
    path.write_text(logs, encoding="utf-8")
    return check_launch(report, logs, expect_old_vulkan_loader)


def run(args):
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
    require(not adb("shell", "pm", "list", "packages", "-u", app), "application already present")
    installed = adb("install", "-R", "--user", "current", str(args.apk.resolve()), timeout=90)
    require("Success" in installed.splitlines(), "install refused")
    try:
        require(installed_sha() == sha, "installed APK differs from audit")
        unlocked()
        start = adb("shell", "date", "+%m-%d_%H:%M:%S.000").replace("_", " ")
        result = adb("shell", "am", "start", "-W", "-n", app + "/com.novaengine.game.GameActivity", timeout=40)
        (out / "launch.txt").write_text(result, encoding="utf-8")
        time.sleep(4)
        logcat = ("logcat", "-d", "-v", "threadtime", "-T", start, "NovaGame:V", "*:S")
        logs = adb(*logcat)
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
        review_log(report, adb(*logcat), out / ("interaction.log" if args.tap else "final.log"))
        print("Presented", report["buildId"], args.apk.name)
    finally:
        require(installed_sha() == sha, "app changed, skipping removal")
        require("Success" in adb("uninstall", app), "diagnostic package cleanup failed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", type=Path, required=True)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--adb", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--capture", action="store_true")
    parser.add_argument("--tap", action="append", nargs=2, type=int, default=[], metavar=("X", "Y"))
    parser.add_argument("--expect-old-vulkan-loader", action="store_true",
                        help="expect startup rejection on a Vulkan loader below 1.1")
    run(parser.parse_args())
