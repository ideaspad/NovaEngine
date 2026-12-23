"""Run the Metal burst pixel check on an already provisioned QA iPhone. No production export."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[3]
HERE = Path(__file__).resolve().parent


def check_log(text: str, build: str, require_spacing: bool = False) -> None:
    # One QA launch captures through first visibility. CheckBurst runs twice
    # (direct and indirect) but emits a single combined pixel receipt.
    rows = text.splitlines()
    visible = next((i for i, row in enumerate(rows)
                    if re.search(r"(?<!\w)Nova iOS frame visible(?:\s|$)", row)), -1)
    if visible < 0:
        raise ValueError("Missing visible-frame receipt")

    def require_one(marker: str, expected: str) -> None:
        hits = [i for i, row in enumerate(rows) if marker in row]
        if (len(hits) != 1 or hits[0] >= visible or rows[hits[0]].count(marker) != 1
                or not re.search(r"(?<!\w)" + re.escape(expected) + r"\s*$", rows[hits[0]])):
            raise ValueError("Missing or ambiguous QA receipt: " + marker)

    require_one("Nova iOS burst pixel",
                f"Nova iOS burst pixel PASS build={build} items=65 timed=6 dispatch=16 direct=8 indirect=8")
    if require_spacing:
        require_one("Nova iOS CoreText spacing", f"Nova iOS CoreText spacing PASS build={build} cases=13")
    for key in ("burst pixel check failed", "Metal burst unavailable", "Nova iOS frame error",
                "GPU Fault", "Command buffer execution aborted", "failed assertion"):
        if key in text:
            raise ValueError("Rejected device log: " + key)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--rmlui", type=Path, required=True)
    parser.add_argument("--team", required=True)
    parser.add_argument("--bundle-id", required=True, help="Dedicated QA ID only. Existing test app will be replaced.")
    parser.add_argument("--device", required=True)
    parser.add_argument("--install-and-run", action="store_true", help="Install and run the QA caller after archive.")
    parser.add_argument("--with-spacing", action="store_true", help="Also require the CoreText layout checks.")
    args = parser.parse_args()
    out = args.out.resolve()
    if sys.platform != "darwin" or out.exists() or out.is_relative_to(ROOT):
        parser.error("requires macOS with Xcode and a fresh output directory outside the source tree")
    env = dict(os.environ, NOVA_IOS_MIN_VERSION="15.0", NOVA_MSL_VERSION="2.4")
    out.mkdir(parents=True)
    env["TMPDIR"] = str(out)
    qa, shader, build = out / "caller", out / "burst", out / "build"
    archive = out / "Burst.xcarchive"
    app = archive / "Products/Applications/NovaGame.app"

    def run(label, *cmd):
        with (out / (label + ".log")).open("xb") as log:
            subprocess.run(cmd, env=env, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True)

    run("prepare", sys.executable, "-B", HERE / "prepare.py", "--out", qa)
    run("shader", sys.executable, "-B", HERE.parent / "compile_live_vfx.py", "--output", shader)
    defs = dict(CMAKE_PROJECT_NovaEngine_INCLUDE=HERE / "arena.cmake", CMAKE_SYSTEM_NAME="iOS",
                CMAKE_OSX_SYSROOT="iphoneos", CMAKE_OSX_ARCHITECTURES="arm64", CMAKE_OSX_DEPLOYMENT_TARGET="15.0",
                CMAKE_CONFIGURATION_TYPES="Release", CMAKE_XCODE_ATTRIBUTE_SKIP_INSTALL="YES", NOVA_TARGET="ios",
                NOVA_BACKEND="Metal", NOVA_BUILD_RHI_BACKENDS="ON", NOVA_BUILD_SHELLS="ON", BUILD_TESTING="OFF",
                NOVA_SHIPPING="ON", NOVA_DIAG_PROFILE_MODE="SHIPPING", NOVA_BUILD_FOUNDATION_TESTS="OFF",
                NOVA_IOS_MIN_VERSION="0x000f0000", NOVA_MSL_VERSION="0x00020400",
                RMLUI_SOURCE_DIR=args.rmlui.resolve(), NOVA_IOS_TEMPLATE_DIR=qa / "tpl",
                NOVA_IOS_TEAM_ID=args.team, NOVA_IOS_BUNDLE_ID=args.bundle_id, NOVA_IOS_VERSION="1.0.0",
                NOVA_IOS_BUILD_NUMBER="1", NOVA_IOS_BURST_DIR=shader, NOVA_IOS_BURST_REQUIRED=1,
                NOVA_IOS_BURST_INDIRECT=1)
    run("configure", "cmake", "-S", ROOT, "-B", build, "-G", "Xcode", *(f"-D{k}={v}" for k, v in defs.items()))
    run("archive", "xcodebuild", "-project", build / "NovaEngine.xcodeproj", "-scheme", "NovaGame",
        "-destination", "platform=iOS,id=" + args.device, "-configuration", "Release", "-derivedDataPath",
        out / "derived", "-archivePath", archive, "archive")
    receipt = json.loads((qa / "prepare_receipt.json").read_text(encoding="utf-8"))
    receipt.update(scope="QA_BURST_ONLY", bundleId=args.bundle_id, device=args.device,
                   executableSha256=hashlib.sha256((app / "NovaGame").read_bytes()).hexdigest(),
                   shaderSha256=hashlib.sha256((shader / "ios_burst.nvsh").read_bytes()).hexdigest())
    launch_args = ["-NovaQABurst"]
    if args.with_spacing:
        launch_args.append("-NovaQATextSpacing")
        receipt.update(scope="QA_BURST_AND_CORETEXT", coreTextCheck="NOT_RUN", coreTextSha256={
            str(src.relative_to(ROOT)): hashlib.sha256(src.read_bytes()).hexdigest()
            for src in (HERE.parent / "core_text.mm", HERE / "spacing_probe.hpp", ROOT / "engine/ui/glyph_atlas.hpp")
        })
    if args.install_and_run:
        run("install", "xcrun", "devicectl", "device", "install", "app", "--device", args.device, app)
        log = out / "device.log"
        with log.open("xb") as capture:
            proc = subprocess.Popen(["xcrun", "devicectl", "device", "process", "launch", "--device", args.device,
                                     "--terminate-existing", "--console", args.bundle_id, "--", *launch_args],
                                    env=env, stdout=capture, stderr=subprocess.STDOUT)
            try:
                end = time.monotonic() + 90
                while proc.poll() is None and time.monotonic() < end:
                    if b"Nova iOS frame visible" in log.read_bytes():
                        break
                    time.sleep(0.25)
                if proc.poll() not in (None, 0):
                    raise RuntimeError("QA launch failed")
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=10)
        check_log(log.read_text(encoding="utf-8", errors="replace"), receipt["buildId"], args.with_spacing)
        if args.with_spacing:
            receipt.update(coreTextCheck="PASS")
        receipt.update(physicalDeviceExecuted=True, pixelCheck="PASS",
                       logSha256=hashlib.sha256(log.read_bytes()).hexdigest())
    (out / "receipt.json").write_text(json.dumps(receipt, indent=2), encoding="utf-8")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    main()
