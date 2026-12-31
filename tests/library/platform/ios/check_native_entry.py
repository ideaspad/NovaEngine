"""LBSHIP-02 offline UIKit entry contracts, with optional Clang / Darwin LLD smoke link.

python -B tests/library/platform/ios/check_native_entry.py
python -B tests/library/platform/ios/check_native_entry.py --clang CLANG --ld64 LD64 --out NEW_EXTERNAL_DIR

The optional link uses synthetic declarations, system imports and six host ABI
stubs. No Apple SDK is included. Never sign, distribute or run the linked fixture.
Real Apple headers, Metal, NativeAOT and scene behavior require the Mac handoff.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SOURCE = ROOT / "templates/library/ios/native_main.mm"
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder import platform_ios as ios


def require(ok, message):
    if not ok:
        raise ValueError(message)


def _in_method(source, selector, *steps):
    """Check ordered calls in one Objective-C method, excluding declarations and line comments."""
    body = re.search(rf"^- \(void\){selector}[^;\n]*\{{(.*?)^\}}", source, re.M | re.S)
    require(body, f"missing native method {selector}")
    remaining = " ".join(re.sub(r"//[^\n]*", "", body[1]).split())
    for step in steps:
        _, found, remaining = remaining.partition(step)
        require(found, f"missing or out-of-order {selector} step: {step}")


def contracts(source: str, cmake: str):
    """Confirm that only the no-VM host provides main, including after SDK relocation."""
    branches = re.search(r"if\(NOVA_LIBRARY_MANAGED\)\s*(.*?)\belse\(\)\s*(.*?)endif\(\)", cmake, re.S)
    require(branches and cmake.count("native_main.mm") == 1 and "native_main.mm" in branches[2]
            and "../project/native.cpp" in branches[2] and "native.cpp" not in branches[1],
            "native entry must be exclusive to the native build")
    for token in (
        "int main(", "UIApplicationMain(", "NovaSceneDelegate", "initWithWindowScene:",
        "safeAreaLayoutGuide", "CAMetalLayer", "displayLinkWithTarget:", "NSRunLoopCommonModes",
        "NovaIosStart(nullptr,", "NovaIosState(", "NovaIosInput(", "NovaIosTick()", "NovaIosStop()",
        "NOVA_IOS_INPUT_CAPTURE", "NOVA_IOS_INPUT_UNCAPTURE", "touchesCancelled:",
        "NOVA_IOS_FLAG_INTERRUPTED", "NOVA_IOS_FLAG_CANCEL", "sceneDidDisconnect:",
        "AVAudioSessionInterruptionNotification", "UIWindowDidResignKeyNotification",
    ):
        require(token in source, f"missing native host contract: {token}")
    for event, visible, focus in (("sceneDidBecomeActive", "YES", "YES"),
                                  ("sceneWillResignActive", "YES", "NO"),
                                  ("sceneDidEnterBackground", "NO", "NO"),
                                  ("sceneWillEnterForeground", "YES", "NO")):
        require(re.search(rf"{event}:[^{{]+\{{[^}}]*setVisible:{visible} focused:{focus}", source),
                f"invalid {event} transition")
    _in_method(source, "setAudioActive:", "AVAudioSession.sharedInstance", "setCategory:AVAudioSessionCategoryAmbient",
               "NSLog(", "return;", "setActive:active error:&error", "NSLog(", "return;", "_audioActive = active;")
    _in_method(source, "audioChanged:", "AVAudioSessionInterruptionTypeKey", "AVAudioSessionInterruptionReasonKey",
               "AVAudioSessionInterruptionReasonAppWasSuspended", "|| delayed)", "return;",
               "== AVAudioSessionInterruptionTypeBegan", "_audioActive = NO;", "[self setAudioActive:YES]",
               "[self sync:_interrupted]")
    _in_method(source, "setVisible:", "if (!visible || focused)", "_interrupted = NO;",
               "if (focused)", "[self setAudioActive:YES]",
               "[self sync:!visible || !focused]", "if (!visible)", "[self setAudioActive:NO]",
               "[_metal removeFromSuperlayer]", "_metal = nil;")
    _in_method(source, "sync:", "if (resized && _touch)", "cancel = YES;", "_touch = nil;",
               "if (!active)", "_display.paused = YES;",
               "NovaIosState(flags, nullptr, 0, 0)", "return;", "replacing = _started && !_metal;",
               "if (!_metal)", "_metal = [CAMetalLayer layer];", "[self.layer addSublayer:_metal]",
               "_metal.frame = self.bounds;", "_metal.contentsScale = scale;", "layer = (__bridge void*)_metal;",
               "NovaIosStart(nullptr, layer,", "else if (replacing)",
               "NOVA_IOS_FLAG_VISIBLE | NOVA_IOS_FLAG_SIZED | NOVA_IOS_FLAG_LOST | NOVA_IOS_FLAG_CANCEL",
               "NovaIosState(lost, layer, width, height)", "NOVA_IOS_FLAG_ACTIVE",
               "NovaIosState(flags, layer, width, height)", "_statePending = status == kPending;")
    require(source.count("NOVA_IOS_FLAG_LOST") == 1, "replacement must only signal loss once")
    _in_method(source, "frameReady:", "if (_statePending)", "[self sync:NO]", "return;", "NovaIosTick()",
               "if (result == kPending)", "[self sync:NO]", "else if (result == kCancelled)", "[self sync:YES]")
    _in_method(source, "scene:", "surface.multipleTouchEnabled = YES;", "UILongPressGestureRecognizer",
               "initWithTarget:surface action:@selector(endSession:)", "finish.numberOfTouchesRequired = 3;",
               "finish.minimumPressDuration = 1.5;", "[surface addGestureRecognizer:finish]")
    _in_method(source, "endSession:", "gesture.state == UIGestureRecognizerStateBegan", "[self shutdown]")
    shipping = re.sub(r"^#if NOVA_LIBRARY_DEVELOPMENT\s*\n.*?^#endif\b", "", source, flags=re.M | re.S)
    require(not re.search(r"UILongPressGestureRecognizer|endSession:|addGestureRecognizer:", shipping),
            "development gesture leaks into shipping")
    _in_method(shipping, "sceneDidDisconnect:", "[self.surface shutdown]")
    _in_method(shipping, "terminate:", "[self shutdown]")
    require("NovaIosInput(kind, 1, x, y)" in shipping and "Pixel(point.x, size.width, _width, x)" in shipping
            and "Pixel(point.y, size.height, _height, y)" in shipping, "missing drawable touch coordinates")
    _in_method(source, "shutdown", "if (_closed)", "_closed = YES;", "[self setAudioActive:NO]", "[_display invalidate]",
               "while (NovaIosStop() == kPending)", "[_metal removeFromSuperlayer]")
    require(not re.search(r"\b(?:exit|abort|_exit)\s*\(", source), "scene must not exit the process")


# Stand-ins only. Include the actual host header so changed signatures break the build.
HOST = """#include "host.hpp"
extern "C" {
const char* NovaIosBackendName(void) noexcept { return "metal"; }
int NovaIosStart(void*, void*, const char*, int, int) noexcept { return 0; }
int NovaIosState(int, void*, int, int) noexcept { return 0; }
int NovaIosInput(int, int, int, int) noexcept { return 0; }
int NovaIosTick(void) noexcept { return 0; }
int NovaIosStop(void) noexcept { return 0; }
}
"""


def _synthetic_system(imports: set[str]) -> str:
    # Explicit system symbol families only. A missing Nova definition must never
    # become a synthetic import, especially _main or a C++-mangled host function.
    allowed = re.compile(
        r"_(?:UIApplicationMain|NSStringFromClass|CGRectZero|NSRunLoopCommonModes|strcmp|"
        r"UIWindowDid(?:Become|Resign)KeyNotification|UIApplicationWillTerminateNotification|"
        r"AVAudioSession(?:CategoryAmbient|Interruption(?:TypeKey|ReasonKey|Notification))|"
        r"NSLog|__CFConstantStringClassReference|OBJC_(?:META)?CLASS_\$_(?:AVAudioSession|(?:NS|UI|CA)\w+)|"
        r"_?objc_\w+|_Unwind_Resume|__gxx_personality_v0|__stack_chk_(?:fail|guard))"
    )
    unknown = sorted(s for s in imports if not allowed.fullmatch(s))
    require(not unknown, f"unexpected synthetic imports: {unknown}")
    symbols = ", ".join(f"'{name}'" for name in sorted(imports | {"dyld_stub_binder"}))
    return f"""--- !tapi-tbd-v3
archs: [ arm64 ]
platform: ios
install-name: '/usr/lib/libSystem.B.dylib'
exports:
  - archs: [ arm64 ]
    symbols: [ {symbols} ]
...
"""


def smoke_link(out: Path, clang: Path, ld64: Path, ar: Path | None = None, nm: Path | None = None):
    require(out.is_absolute() and not out.resolve().is_relative_to(ROOT), "use a new external output directory")
    clang = clang.absolute()
    ld64 = ld64.absolute()
    ar = (ar or clang.with_name("llvm-ar" + clang.suffix)).absolute()
    nm = (nm or clang.with_name("llvm-nm" + clang.suffix)).absolute()
    for path in (clang, ld64, ar, nm):
        require(path.is_file(), f"missing LLVM tool: {path}")
    out.mkdir(parents=True, exist_ok=False)

    def run(label, *args, reject=None):
        command = list(map(str, args))
        proc = subprocess.run(command, cwd=out, capture_output=True, timeout=60)
        log = (proc.stdout + proc.stderr).decode("utf-8", errors="replace")
        (out / f"{label}.log").write_text(json.dumps(command) + "\n" + log, encoding="utf-8")
        if reject:
            require(proc.returncode != 0 and reject in log, f"unexpected negative result: {label}")
        else:
            require(proc.returncode == 0, f"{label} failed: {log[:500]}")
        return log

    include = out / "include"
    include.mkdir()
    shutil.copyfile(HERE / "native_entry_contract.h", include / "contract.h")
    for name in ("AVFAudio/AVAudioSession.h", "QuartzCore/CADisplayLink.h", "QuartzCore/CAMetalLayer.h",
                 "QuartzCore/CATransaction.h",
                 "UIKit/UIKit.h"):
        (include / name).parent.mkdir(exist_ok=True)
        (include / name).write_text('#include "contract.h"\n', encoding="ascii")
    (include / "string.h").write_text('extern "C" int strcmp(const char*, const char*);\n', encoding="ascii")
    (out / "abi.cpp").write_text(HOST, encoding="ascii")
    builtin = Path(run("resource", clang, "-print-resource-dir").strip()) / "include"
    flags = [clang, "-target", ios.TARGET_TRIPLE, "-std=c++20", "-nostdinc", "-isystem", builtin,
             "-isystem", include, "-I", ROOT / "shells/ios/library", "-I", ROOT / "engine/library/public",
             "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-fno-rtti", "-fno-exceptions", "-O2", "-c"]
    run("abi", *flags, "abi.cpp", "-o", "abi.o")
    run("native", *flags, "-fobjc-arc", "-DNOVA_LIBRARY_MANAGED=0", SOURCE, "-o", "native.o")
    for profile, enabled in (("shipping", 0), ("development", 1)):
        run(profile, *flags, "-fobjc-arc", "-DNOVA_LIBRARY_MANAGED=0", f"-DNOVA_LIBRARY_DEVELOPMENT={enabled}",
            SOURCE, "-o", profile + ".o")
    for profile in ("native", "shipping", "development"):
        obj = (out / (profile + ".o")).read_bytes()
        for marker in (b"UILongPressGestureRecognizer", b"endSession:", b"addGestureRecognizer:"):
            require((marker in obj) == (profile == "development"), f"{profile}: invalid gesture symbol {marker!r}")
    (out / "pixel.mm").write_text("""
static_assert([] {
    int p = 0;
    return Pixel(0, 100, 201, p) && p == 0 &&
           Pixel(99.9, 100, 201, p) && p == 200 &&
           Pixel(-0.1, 100, 201, p) && p == -1 &&
           Pixel(100, 100, 201, p) && p == 201 &&
           !Pixel(10, 0, 201, p) && !Pixel(1e12, 100, 201, p);
}());
""", encoding="ascii")
    run("pixel", *flags, "-fobjc-arc", "-DNOVA_LIBRARY_MANAGED=0", "-include", SOURCE, "pixel.mm", "-o", "pixel.o")
    run("reject-managed", *flags, "-fobjc-arc", "-DNOVA_LIBRARY_MANAGED=1", SOURCE, "-o", "managed.o",
        reject="NativeAOT must not link")
    imports = set(run("imports", nm, "-u", "native.o").split())
    required = {"_" + name for name in ios.REQUIRED_IOS_SYMBOLS}
    require(required | {"_UIApplicationMain"} <= imports, "missing UIKit or host ABI calls")
    (out / "libSystem.tbd").write_text(_synthetic_system(imports - required), encoding="ascii", newline="\n")
    run("archive", ar, "--format=darwin", "rcs", "libhost.a", "native.o", "abi.o")
    driver = [] if ld64.name.removesuffix(".exe") == "ld64.lld" else ["-flavor", "darwin"]
    link = [ld64, *driver, "-platform_version", "ios", "15.0", "27.0", "-arch", "arm64",
            "-dead_strip", "-L.", "-lSystem", "-force_load"]
    run("reject-no-main", *link, "abi.o", "-o", "missing", reject="undefined symbol: _main")
    run("link", *link, "libhost.a", "-o", "fixture")
    symbols = run("symbols", nm, "-g", "--defined-only", "fixture").split()
    require(symbols.count("_main") == 1 and required | {"_OBJC_CLASS_$_NovaSceneDelegate"} <= set(symbols),
            "missing native entry, scene delegate or host symbol after dead stripping")
    fixture = out / "fixture"
    return {"syntheticSystem": True, "syntheticHost": True, "machO": ios.inspect_macho_binary(fixture),
            "sha256": hashlib.sha256(fixture.read_bytes()).hexdigest(), "expectedRejections": 2}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("clang", "ld64", "ar", "nm", "out"):
        parser.add_argument("--" + name, type=Path)
    args = parser.parse_args(argv)
    if any(vars(args).values()) and not all((args.clang, args.ld64, args.out)):
        parser.error("cross-link requires --clang, --ld64 and --out")
    try:
        contracts(SOURCE.read_text(encoding="utf-8"), SOURCE.with_name("CMakeLists.txt").read_text(encoding="utf-8"))
        link = smoke_link(**vars(args)) if args.out else None
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(json.dumps({"status": "REJECTED", "error": str(error)}))
        return 1
    print(json.dumps({"status": "PASSED_OFFLINE_ONLY", "deviceExecution": "not_run",
                      "macHandoffRequired": True, "crossLink": link}, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
