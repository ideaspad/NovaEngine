"""LBSHIP-02 offline checks of the real iOS host Objective-C++ translation unit.

Without arguments check source contracts only. To emit all four arm64 iOS
objects with local LLVM, pass --clang CLANG --out NEW_EXTERNAL_DIR --sdk SDK
--sdk-pin SHA256_OF_SIBLING_SDK_JSON --cook COOK --cook-pin SHA256_OF_REPORT_JSON.
Use --nm if llvm-nm is not next to clang. COOK/report.json contains entries
ios-{development,shipping}-{p,q}, each with path relative to COOK and pin
of delivery.json. Installed Windows/Web SDKs provide portable headers only.
No Apple SDK, iOS library link, GPU work, app or device execution is involved.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HOST = ROOT / "shells/ios/library/host.mm"
SHARED = ROOT / "templates/library/shared"
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder import platform, platform_ios as ios


REJECTIONS = {
    "simulator": ("-DTARGET_OS_SIMULATOR=1", "requires physical iPhoneOS arm64"),
    "other-platform": ("-DTARGET_OS_IPHONE=0", "requires Apple iOS/iPadOS SDK"),
    "old-ios": ("-D__IPHONE_OS_VERSION_MIN_REQUIRED=140000", "15.0 minimum deployment target"),
    "wrong-arch": ("-U__aarch64__", "requires arm64"),
}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def source_contract(source):
    for mark in ("TARGET_OS_SIMULATOR", "__aarch64__", "__IPHONE_OS_VERSION_MIN_REQUIRED",
                 "r::Target::Ios", "NOVA_METAL", "MTLGPUFamilyApple3", "NovaLangBind", "project::BindNative",
                 "NOVA_LIBRARY_DEVELOPMENT", "NOVA_LIBRARY_MANAGED", *ios.REQUIRED_IOS_SYMBOLS):
        require(mark in source, f"missing iOS host contract: {mark}")
    require("r::Target::IOS" not in source, "invalid resource target spelling")


def includes(sdk, development):
    suffix = "dev" if development else "ship"
    graphics = sdk / "graphics/metal" if (sdk / "graphics/metal").is_dir() else sdk / "graphics"
    resources = sdk / "resources"
    if not development and (resources / "ship").is_dir():
        resources = resources / "ship"
    roots = (graphics / suffix, resources, sdk / "language", sdk / "runtime", sdk / "world", sdk / "ship")
    return [prefix / "include" for prefix in roots]


def content(cook, report, profile):
    def slot(name):
        item = report[f"ios-{profile}-{name}"]
        folder = (cook / item["path"]).resolve(strict=True)
        require(folder.is_relative_to(cook) and folder != cook, "content outside cook root")
        return folder, item["pin"]

    pair = platform._pair(*slot("p"), *slot("q"), "ios", profile)
    return platform._header(pair, platform._ABI[profile]).encode("ascii")


def declarations(out):
    out.mkdir()
    for name in ("native_entry_contract.h", "host_objcxx_contract.h"):
        shutil.copyfile(HERE / name, out / name)
    for name in ("stdio.h", "stdlib.h", "string.h", "time.h", "inttypes.h", "mach-o/dyld.h", "os/log.h",
                 "Foundation/Foundation.h", "QuartzCore/QuartzCore.h", "Metal/Metal.h"):
        (out / name).parent.mkdir(exist_ok=True)
        (out / name).write_text('#include "host_objcxx_contract.h"\n', encoding="ascii")
    conditions = {
        "TARGET_OS_IPHONE": "1",
        "TARGET_OS_SIMULATOR": "0",
        "__IPHONE_OS_VERSION_MIN_REQUIRED": "__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__",
    }
    (out / "TargetConditionals.h").write_text(
        "".join(f"#ifndef {name}\n#define {name} {value}\n#endif\n" for name, value in conditions.items()),
        encoding="ascii")


def observed_headers(trace, sdk, inventory, roots, generated):
    """Check the actual Clang -H trace, including the caller-selected profile directories."""
    observed = {Path(line).resolve() for line in re.findall(r"^\.+ ([^\r\n]+)", trace, re.MULTILINE)}
    for file in (HOST.with_suffix(".hpp"), SHARED / "application.hpp", SHARED / "project.hpp", generated):
        require(file in observed, f"missing host header: {file}")
    expected = (("graphics.hpp",), ("resources.hpp", "resources_change.hpp"),
                ("language_host.hpp", "language.h"), ("runtime.hpp", "frame.hpp"),
                ("world.hpp", "world_resources.hpp", "world_draw.hpp"))
    for prefix, names in zip(roots[:5], expected, strict=True):
        for name in names:
            require(prefix / "nova" / name in observed, f"wrong SDK header: {name}")
    result = {}
    for path in observed:
        if path.is_relative_to(sdk):
            name = path.relative_to(sdk).as_posix()
            actual = platform._sha(path)
            require(inventory.get(name) == actual, f"SDK header digest mismatch: {name}")
            result[name] = actual
    return result


def object_contract(data, symbols, managed, development):
    # An unlinked MH_OBJECT has no installed Apple SDK version or system dylibs.
    require(len(data) >= 32, "short Mach-O object header")
    magic, cpu, _, kind, count, size = struct.unpack_from("<6I", data)
    require((magic, cpu, kind) == (ios.MACHO_MAGIC_64, ios.MACHO_CPU_TYPE_ARM64, 1)
            and 0 < count <= size // 8 and size <= len(data) - 32, "expected arm64 Mach-O object")
    offset, versions = 32, []
    for _ in range(count):
        require(offset + 8 <= 32 + size, "missing object load command")
        command, length = struct.unpack_from("<II", data, offset)
        require(8 <= length <= 32 + size - offset, "invalid object load command")
        if command == ios.MACHO_LC_BUILD_VERSION:
            require(length >= 24, "short object version")
            versions.append(struct.unpack_from("<II", data, offset + 8))
        offset += length
    require(offset == 32 + size and versions == [(ios.MACHO_PLATFORM_IOS, ios.IOS_MIN_VERSION_PACKED)],
            "wrong iOS object platform or deployment target")
    exported = re.findall(r"\bT (_NovaIos\w+)", symbols)
    expected = {"_" + name for name in ios.REQUIRED_IOS_SYMBOLS}
    if development:
        expected.add("_NovaIosQueryObservation")
    require(sorted(exported) == sorted(expected) and "_main" not in symbols.split(), "wrong host exports")
    bindings = [line.split()[-2:] for line in symbols.splitlines()
                if "BindNative" in line or "_NovaLangBind" in line]
    expected_binding = "_NovaLangBind" if managed else "__ZN4nova7project10BindNativeER12NovaLangGame"
    require(bindings == [["U", expected_binding]], "wrong managed/native binding")
    return sorted(exported)


def compile_matrix(clang, nm, sdk, sdk_pin, cook, cook_pin, out):
    sdk, cook = sdk.resolve(strict=True), cook.resolve(strict=True)
    require(out.is_absolute() and not any(out.resolve().is_relative_to(p) for p in (ROOT, sdk, cook)),
            "use a new external output directory")
    inventory = platform._read(sdk.parent / "sdk.json", sdk_pin)
    report = platform._read(cook / "report.json", cook_pin)
    clang = clang.absolute()
    nm = (nm or clang.with_name("llvm-nm" + clang.suffix)).absolute()
    out.mkdir(parents=True, exist_ok=False)
    declarations(out / "include")

    def run(tag, *args, reject=None):
        cmd = list(map(str, args))
        proc = subprocess.run(cmd, cwd=out, capture_output=True, timeout=90)
        text = (proc.stdout + proc.stderr).decode("utf-8", errors="replace").replace("\r\n", "\n")
        (out / f"{tag}.log").write_text(json.dumps(cmd) + "\n" + text, encoding="utf-8")
        if reject:
            require(proc.returncode and reject in text, f"incorrect compiler rejection: {tag}")
        else:
            require(proc.returncode == 0, f"{tag}: {text[-900:]}")
        return text

    builtin = Path(run("resource", clang, "-print-resource-dir").strip()) / "include"
    flags = [clang, "-target", ios.TARGET_TRIPLE, "-std=c++20", "-nostdinc", "-isystem", builtin,
             "-isystem", out / "include", "-I", SHARED, "-fobjc-arc", "-Wall", "-Wextra", "-Wpedantic",
             "-Werror", "-fno-rtti", "-fno-exceptions", "-O2", "-DNOVA_IOS_BACKEND_METAL=1",
             "-DNOVA_IOS_STATIC_PLUGINS_ONLY=1", "-DNOVA_ENABLE_DYNAMIC_PLUGINS=0"]
    table = {}
    initial = platform._sha(HOST)
    for profile in ("development", "shipping"):
        dev = profile == "development"
        roots = includes(sdk, dev)
        generated = out / profile / "packages.hpp"
        generated.parent.mkdir()
        header = content(cook, report, profile)
        generated.write_bytes(header)
        common = [*flags, "-I", generated.parent, *("-I" + str(p) for p in roots),
                  f"-DNOVA_LIBRARY_DEVELOPMENT={int(dev)}"]
        if not dev:
            common.extend(["-g0", "-DNDEBUG=1", "-DNOVA_SHIPPING=1"])
        for mode in ("native", "managed"):
            managed = mode == "managed"
            label = f"{profile}-{mode}"
            build_id = digest(header + (initial + label + sdk_pin).encode("ascii"))
            cmd = [*common, f"-DNOVA_LIBRARY_MANAGED={int(managed)}", f'-DNOVA_LIBRARY_BUILD_ID="{build_id}"']
            obj = out / (label + ".o")
            trace = run(label, *cmd, "-H", "-c", HOST, "-o", obj)
            headers = observed_headers(trace, sdk, inventory, roots, generated)
            symbols = run(label + "-nm", nm, "-g", obj)
            exports = object_contract(obj.read_bytes(), symbols, managed, dev)
            table[label] = {"objectSha256": platform._sha(obj), "packagesSha256": digest(header),
                            "fixtureBuildId": build_id, "headers": headers, "exports": exports}
            if dev and not managed:
                for case, (flag, reason) in REJECTIONS.items():
                    run("reject-" + case, *cmd, flag, "-fsyntax-only", HOST, reject=reason)
    require(initial == platform._sha(HOST), "host source changed during compilation")
    return {"objects": table, "rejections": sorted(REJECTIONS), "hostSha256": initial,
            "sdkPin": sdk_pin, "cookPin": cook_pin, "syntheticAppleDeclarations": True}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("clang", "nm", "sdk", "cook", "out"):
        parser.add_argument("--" + option, type=Path)
    parser.add_argument("--sdk-pin")
    parser.add_argument("--cook-pin")
    args = parser.parse_args(argv)
    if any(vars(args).values()) and not all((args.clang, args.sdk, args.sdk_pin, args.cook, args.cook_pin, args.out)):
        parser.error("compilation requires --clang --sdk --sdk-pin --cook --cook-pin --out")
    try:
        source_contract(HOST.read_text(encoding="utf-8"))
        result = compile_matrix(**vars(args)) if args.clang else None
    except (ValueError, TypeError, KeyError, OSError, struct.error, subprocess.TimeoutExpired) as error:
        print(json.dumps({"status": "REJECTED", "error": str(error)}))
        return 1
    print(json.dumps({"status": "PASSED_OFFLINE_ONLY", "macHandoffRequired": True,
                      "deviceExecution": "not_run", "compile": result}, sort_keys=True, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
