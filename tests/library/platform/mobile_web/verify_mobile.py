"""Offline verifier for LBSHIP-05 mobile browser acceptance.

Binds mobile browser evidence strictly to a frozen LBSHIP-03 desktop matrix.json
and rejects desktop emulation, software WebGL, swapped site bytes, incomplete
touch/rotation/visibility/context-loss coverage, or missing Android Chrome /
iOS Safari physical device evidence.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import stat
import sys
import zipfile
from typing import Any

REQUIRED_TARGETS = ("android-chrome", "ios-safari")
ANDROID_DEVICE_ABI = "arm64-v8a"
# Receipt profile -> bootstrap.js startup label and SDK ABI.
_HOST_PROFILES = {"development": ("dev", 1), "shipping": ("ship", 3)}
# host.cpp prints %.6f milliseconds; JS emits the unrounded performance.now().
NOW_MS_EPSILON = 1e-6
REQUIRED_PACKAGES = (
    "web/development/native",
    "web/development/managed",
    "web/shipping/native",
    "web/shipping/managed",
)
_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_SOFTWARE_RENDERERS = (
    "swiftshader",
    "llvmpipe",
    "softpipe",
    "mesa offscreen",
    "microsoft basic render",
    "apple software",
    "software rasterizer",
    "google swiftshader",
)
_DESKTOP_UA_TOKENS = (
    "headlesschrome",
    "windows nt",
    "win64",
    "wow64",
    "macintosh",
    "x11;",
    "cros ",
)

_DESKTOP_OR_BOT_UA_TOKENS = (
    "headlesschrome",
    "windows nt",
    "win64",
    "wow64",
    "macintosh",
    "x11;",
    "cros ",
    "android",
    "simulator",
    "iphonesimulator",
    "ipadsimulator",
    "headless",
    "webdriver",
    "playwright",
    "curl/",
    "python-urllib",
    "python-requests",
)

_NON_SAFARI_IOS_UA_TOKENS = (
    "crios/",
    "fxios/",
    "edgios/",
    "opios/",
    "chrome/",
    "firefox/",
    "edg/",
    "duckduckgo/",
    "yabrowser/",
    "gsa/",
    "brave/",
)

_NON_SAFARI_BROWSER_VERSION_TOKENS = (
    "chrome",
    "crios",
    "firefox",
    "fxios",
    "edge",
    "edgios",
    "opera",
    "opios",
    "simulator",
    "emulator",
    "headless",
)

_SIMULATOR_OR_NON_IOS_TOKENS = (
    "simulator",
    "emulator",
    "virtual",
    "x86_64",
    "i386",
    "macbook",
    "imac",
    "mac mini",
    "mac studio",
    "mac pro",
    "android",
    "windows",
    "linux",
)

_EXTRA_SOFTWARE_OR_SIM_RENDERERS = (
    "apple software",
    "paravirtual",
    "simulator",
    "emulator",
    "swiftshader",
    "llvmpipe",
    "softpipe",
    "mesa offscreen",
    "microsoft basic render",
    "software rasterizer",
)


class MobileWebError(ValueError):
    """Raised when a frozen matrix, package, or mobile evidence record fails checks."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise MobileWebError(message)


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_number(value: object) -> bool:
    return (type(value) is int and abs(value) < 2**53) or (type(value) is float and math.isfinite(value))


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64.fullmatch(value) is not None


def _check_plain(path: Path) -> None:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode) or (getattr(st, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)):
        raise MobileWebError(f"linked or reparse entry rejected: {path}")
    if not (stat.S_ISREG(st.st_mode) or stat.S_ISDIR(st.st_mode)):
        raise MobileWebError(f"unsupported file type: {path}")


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _load_pinned_json(path: Path, pin: str) -> dict:
    _require(_is_digest(pin), f"invalid sha256 pin for {path}")
    _check_plain(path)
    _require(path.is_file(), f"missing regular file: {path}")
    raw = path.read_bytes()
    actual = _sha256_bytes(raw)
    _require(actual == pin, f"digest mismatch for {path}: expected {pin}, got {actual}")
    return _parse_json_object(raw, path)


def _parse_json_object(raw: bytes, path: Path) -> dict:
    def unique_pairs(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise MobileWebError(f"duplicate JSON key {k!r} in {path}")
            obj[k] = v
        return obj

    try:
        parsed = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise MobileWebError(f"invalid JSON in {path}: {exc}") from exc
    _require(isinstance(parsed, dict), f"expected JSON object in {path}")
    return parsed


def load_frozen_web_matrix(matrix_path: Path, matrix_pin: str) -> dict:
    """Validate and extract the four frozen Web builds from an LBSHIP-03 matrix.json."""
    matrix = _load_pinned_json(matrix_path, matrix_pin)
    builds = matrix.get("builds")
    _require(isinstance(builds, dict), "matrix.json missing builds map")
    web_builds = {}
    kits = set()
    for key in REQUIRED_PACKAGES:
        entry = builds.get(key)
        _require(isinstance(entry, dict), f"matrix.json missing frozen build {key}")
        _, expected_profile, expected_lang = key.split("/")
        _require(entry.get("target") == "web", f"{key}: expected target=web")
        _require(entry.get("profile") == expected_profile, f"{key}: profile mismatch")
        _require(entry.get("language") == expected_lang, f"{key}: language mismatch")
        _require(_is_digest(entry.get("buildId")), f"{key}: invalid buildId")
        _require(_is_digest(entry.get("receipt")), f"{key}: invalid receipt sha256")
        _require(_is_digest(entry.get("kit")), f"{key}: invalid kit sha256")
        kits.add(entry["kit"])
        files = entry.get("files")
        _require(isinstance(files, dict) and files, f"{key}: missing files map")
        for rel, digest in files.items():
            _require(_is_str(rel) and rel and not rel.startswith("/") and ".." not in rel.split("/"),
                     f"{key}: invalid file path {rel!r}")
            _require(_is_digest(digest), f"{key}: invalid digest for {rel}")
        for req in ("index.html", "main.js", "bootstrap.js",
                    "p/delivery.json", "p/catalog.json", "p/startup.pack", "p/onDemand.pack",
                    "q/delivery.json", "q/catalog.json", "q/startup.pack", "q/onDemand.pack"):
            _require(req in files, f"{key}: missing required file {req}")
        if expected_profile == "shipping":
            _require("p/sources.json" not in files and "q/sources.json" not in files,
                     f"{key}: shipping build must not contain sources.json")
        if expected_lang == "native":
            _require("nova.wasm" in files and "nova.js" in files, f"{key}: native build missing nova.wasm/js")
            _require(not any(name.startswith("_framework/") for name in files),
                     f"{key}: native build must not include _framework/")
        else:
            _require("_framework/dotnet.js" in files, f"{key}: managed build missing _framework/dotnet.js")
        content = entry.get("content")
        _require(isinstance(content, dict) and set(content.keys()) == {"p", "q"},
                 f"{key}: content must contain p and q")
        for slot in ("p", "q"):
            c = content[slot]
            _require(isinstance(c, dict), f"{key}: invalid content.{slot}")
            for field in ("buildId", "compatibility", "contentRevision", "delivery"):
                _require(_is_digest(c.get(field)), f"{key}: invalid content.{slot}.{field}")
            _require(c["contentRevision"] == files[f"{slot}/catalog.json"],
                     f"{key}: content.{slot}.contentRevision mismatch with catalog.json")
            _require(c["delivery"] == files[f"{slot}/delivery.json"],
                     f"{key}: content.{slot}.delivery mismatch with delivery.json")
        _require(content["p"]["buildId"] == content["q"]["buildId"], f"{key}: p/q content buildId mismatch")
        _require(content["p"]["compatibility"] == content["q"]["compatibility"],
                 f"{key}: p/q compatibility mismatch")
        _require(content["p"]["contentRevision"] != content["q"]["contentRevision"],
                 f"{key}: p/q contentRevision must differ")
        web_builds[key] = entry
    _require(len(kits) == 1, "all four frozen Web builds must share the same kit sha256")
    return {
        "matrixPin": matrix_pin,
        "kit": next(iter(kits)),
        "builds": web_builds,
        "archives": matrix.get("archives"),
        "packageRoot": str(matrix_path.absolute().parent / "packages"),
    }


def validate_ios_safari_user_agent(ua: object) -> str:
    """Validate that a User-Agent string belongs to physical iPhone/iPad Safari."""
    _require(_is_str(ua) and len(ua.strip()) >= 12, "missing or invalid iOS Safari userAgent")
    cleaned = ua.strip()
    ua_low = cleaned.casefold()
    for bad in _DESKTOP_OR_BOT_UA_TOKENS:
        _require(bad not in ua_low, f"desktop, simulator, or non-iOS userAgent rejected: {bad}")
    for bad in _NON_SAFARI_IOS_UA_TOKENS:
        _require(bad not in ua_low, f"non-Safari iOS browser userAgent rejected: {bad}")
    _require("iphone" in ua_low or "ipad" in ua_low,
             f"ios-safari requires iPhone or iPad userAgent, got: {cleaned!r}")
    _require("applewebkit/" in ua_low and "version/" in ua_low and "safari/" in ua_low,
             f"ios-safari requires genuine Safari WebKit userAgent, got: {cleaned!r}")
    return cleaned


def validate_ios_browser_version(browser_version: object) -> str:
    """Validate browserVersion identifies Safari and not Chrome/Firefox/Edge/Simulator."""
    _require(_is_str(browser_version) and browser_version.strip(), "missing browserVersion")
    cleaned = browser_version.strip()
    low = cleaned.casefold()
    for bad in _NON_SAFARI_BROWSER_VERSION_TOKENS:
        _require(bad not in low, f"non-Safari or simulated browserVersion rejected: {cleaned!r}")
    _require("safari" in low, f"ios-safari requires Safari browserVersion, got: {cleaned!r}")
    return cleaned


# Keep discovery, collection and offline replay aligned with the USB UDID
# contract used by platform/ios/run_device.py, including older 40-hex devices.
_UDID_RE = re.compile(r"(?:[0-9A-Fa-f]{40}|[0-9A-Fa-f]{8}-[0-9A-Fa-f]{16})", re.ASCII)


def is_ios_udid(value: object) -> bool:
    return _is_str(value) and _UDID_RE.fullmatch(value) is not None and bool(value.strip("0-"))


def validate_ios_device_info(device: object) -> dict[str, Any]:
    """Validate physical iPhone/iPad hardware metadata and reject Simulator/non-iOS devices."""
    _require(isinstance(device, dict), "device info must be an object")
    if "isSimulator" in device:
        _require(_is_bool(device["isSimulator"]) and device["isSimulator"] is False,
                 "iOS Simulator rejected (isSimulator != false)")
    if "emulated" in device:
        _require(_is_bool(device["emulated"]) and device["emulated"] is False,
                 "emulated device rejected (emulated != false)")
    if "reality" in device:
        reality = device["reality"]
        _require(_is_str(reality) and reality.casefold() == "physical",
                 f"non-physical device rejected (reality={reality!r})")

    device_id = device.get("deviceId")
    _require(is_ios_udid(device_id), "invalid physical iOS deviceId/UDID")

    model = device.get("deviceModel")
    _require(_is_str(model) and model.strip(), "missing physical iOS deviceModel")
    model = model.strip()
    model_low = model.casefold()
    for bad in _SIMULATOR_OR_NON_IOS_TOKENS:
        _require(bad not in model_low, f"simulator or non-iOS deviceModel rejected: {model!r}")
    _require("iphone" in model_low or "ipad" in model_low,
             f"ios-safari requires physical iPhone/iPad deviceModel, got: {model!r}")

    os_ver = device.get("osVersion")
    _require(_is_str(os_ver) and os_ver.strip(), "missing iOS/iPadOS osVersion")
    os_ver = os_ver.strip()
    os_low = os_ver.casefold()
    for bad in ("simulator", "emulator", "macos", "mac os", "android", "windows", "linux"):
        _require(bad not in os_low, f"non-physical or non-iOS osVersion rejected: {os_ver!r}")
    _require(os_low.startswith("ios ") or os_low.startswith("ipados "),
             f"osVersion must start with 'iOS ' or 'iPadOS ', got: {os_ver!r}")

    result: dict[str, Any] = {
        "deviceId": device_id,
        "deviceModel": model,
        "osVersion": os_ver,
    }

    if "abi" in device and device["abi"] is not None:
        abi = device["abi"]
        _require(_is_str(abi) and abi.strip(), "invalid abi")
        abi = abi.strip()
        abi_low = abi.casefold()
        _require(abi_low in ("arm64", "arm64e"),
                 f"physical iOS device requires arm64 ABI, got: {abi!r}")
        result["abi"] = abi

    if "hardwarePlatform" in device and device["hardwarePlatform"] is not None:
        hp = device["hardwarePlatform"]
        _require(_is_str(hp) and hp.strip(), "invalid hardwarePlatform")
        hp = hp.strip()
        _require("simulator" not in hp.casefold() and "x86" not in hp.casefold(),
                 f"simulator hardwarePlatform rejected: {hp!r}")
        result["hardwarePlatform"] = hp

    if "productType" in device and device["productType"] is not None:
        pt = device["productType"]
        _require(_is_str(pt) and pt.strip(), "invalid productType")
        pt = pt.strip()
        pt_low = pt.casefold()
        _require((pt_low.startswith("iphone") or pt_low.startswith("ipad"))
                 and "simulator" not in pt_low,
                 f"invalid physical iOS productType: {pt!r}")
        result["productType"] = pt

    if "browserVersion" in device and device["browserVersion"] is not None:
        result["browserVersion"] = validate_ios_browser_version(device["browserVersion"])

    return result


def android_emulator_reason(serial: str, model: str = "", *, hardware: str = "",
                            kernel_qemu: str = "", boot_qemu: str = "") -> str:
    """Share the Android exclusions across discovery, both transports and replay."""
    if not serial or any(c.isspace() for c in serial):
        return "invalid Android serial"
    if serial.casefold().startswith("emulator-"):
        return "emulator serial rejected"
    if any(token in model.casefold() for token in
           ("sdk_gphone", "android sdk built for", "simulator", "emulator", "virtual", "cuttlefish")):
        return "emulator model rejected"
    if hardware.casefold() in ("ranchu", "goldfish", "cutf_cvm", "qemu"):
        return "emulator hardware rejected"
    # Match device_http.deploy. An unset property prints the empty string.
    for key, value in (("ro.kernel.qemu", kernel_qemu), ("ro.boot.qemu", boot_qemu)):
        if value not in ("", "0"):
            return f"{key}={value!r} rejected"
    return ""


def validate_android_device_abi(device: dict) -> None:
    # Historical HTTP controls and assembled sessions can omit this field.
    # The application's numeric event ABI is unrelated to this ADB property.
    if "abi" in device:
        _require(device["abi"] == ANDROID_DEVICE_ABI, "physical Android ARM64 device ABI required")


def android_chrome_major(ua: str) -> str:
    """Accept reduced Android UA strings, while rejecting conflicting identities."""
    _require(_is_str(ua) and re.search(r"\bAndroid\b", ua, re.I), "missing Android userAgent")
    versions = re.findall(r"\bChrome/([0-9]+)(?:\.[0-9]+)*(?=\s|$)", ua)
    _require(len(versions) == 1 and ua.casefold().count("chrome/") == 1,
             "expected one Android Chrome userAgent version")
    forbidden = _DESKTOP_UA_TOKENS + (
        "headless", "webdriver", "playwright", "iphone", "ipad", "ipod",
        "firefox/", "edga/", "edg/", "opr/", "samsungbrowser/", "; wv)", "crios/",
    )
    _require(not any(token in ua.casefold() for token in forbidden),
             "desktop, headless or non-Chrome Android browser rejected")
    return versions[0]


def _verify_device_environment(target: str, env: dict) -> dict:
    _require(target in REQUIRED_TARGETS, f"unsupported mobile target: {target}")
    _require(isinstance(env, dict), "session.environment must be an object")
    _require(_is_bool(env.get("emulated")) and env["emulated"] is False,
             "emulated browser environment is rejected")
    ua = env.get("userAgent")
    _require(_is_str(ua) and len(ua.strip()) >= 12, "missing userAgent")
    ua_low = ua.casefold()
    for bad in _DESKTOP_UA_TOKENS:
        _require(bad not in ua_low, f"desktop or headless userAgent token rejected: {bad}")
    platform = env.get("platform")
    _require(_is_str(platform) and platform.strip(), "missing navigator.platform")
    plat_low = platform.casefold()
    _require(not any(tok in plat_low for tok in ("win32", "win64", "macintel", "linux x86_64", "linux i686")),
             f"desktop navigator.platform rejected: {platform}")
    touch_points = env.get("maxTouchPoints")
    _require(_is_int(touch_points) and touch_points >= 1, "physical touch capability (maxTouchPoints >= 1) required")
    model = env.get("deviceModel")
    _require(_is_str(model) and model.strip() and "simulator" not in model.casefold()
             and "emulator" not in model.casefold(),
             f"invalid or simulated deviceModel: {model!r}")
    os_ver = env.get("osVersion")
    _require(_is_str(os_ver) and os_ver.strip(), "missing osVersion")
    browser_ver = env.get("browserVersion")
    _require(_is_str(browser_ver) and browser_ver.strip(), "missing browserVersion")
    renderer = env.get("webglRenderer")
    vendor = env.get("webglVendor")
    _require(_is_str(renderer) and renderer.strip(), "missing webglRenderer")
    _require(_is_str(vendor) and vendor.strip(), "missing webglVendor")
    ren_low = renderer.casefold()
    for bad in _SOFTWARE_RENDERERS:
        _require(bad not in ren_low, f"software WebGL renderer rejected: {renderer}")

    if target == "android-chrome":
        major = android_chrome_major(ua)
        version = re.fullmatch(r"(?:Chrome[ /])?([0-9]+)(?:\.[0-9]+)*", browser_ver)
        _require(version and version[1] == major, "Chrome version disagrees with Android userAgent")
        _require(re.fullmatch(r"Android \S.*", os_ver) and plat_low not in ("iphone", "ipad", "ipod"),
                 "Android OS or platform mismatch")
        serial = env.get("deviceId")
        _require(_is_str(serial) and serial.strip(),
                 f"android-chrome requires physical deviceId, got: {serial!r}")
        reason = android_emulator_reason(serial, model)
        _require(not reason, reason)
        validate_android_device_abi(env)
    else:
        # The same checks apply to the Safari collector, standalone session and matrix.
        validate_ios_safari_user_agent(ua)
        validate_ios_device_info(env)
        family = "iPad" if "ipad" in model.casefold() else "iPhone"
        _require(platform.strip() == family and family.casefold() in ua_low,
                 "Safari device model, navigator.platform and userAgent disagree")
        for token in _EXTRA_SOFTWARE_OR_SIM_RENDERERS:
            _require(token not in ren_low, f"simulator or software WebGL renderer rejected: {renderer!r}")

    return {
        "deviceModel": model,
        "osVersion": os_ver,
        "browserVersion": browser_ver,
        "webglRenderer": renderer,
        "webglVendor": vendor,
        "maxTouchPoints": touch_points,
    }


def _verify_http_responses(
    responses: object, expected_files: dict, profile: str, *, no_store: bool = False,
) -> dict:
    _require(isinstance(responses, list) and len(responses) > 0, "missing served HTTP responses")
    served = {}
    total_bytes = 0
    for idx, item in enumerate(responses):
        _require(isinstance(item, dict), f"httpResponses[{idx}] must be an object")
        rel = item.get("path")
        status = item.get("status")
        digest = item.get("sha256")
        size = item.get("bytes")
        _require(_is_str(rel) and rel, f"httpResponses[{idx}] missing path")
        _require(_is_int(status) and status in (200, 304), f"httpResponses[{idx}] unexpected status {status}")
        _require(_is_int(size) and size >= 0, f"httpResponses[{idx}] invalid bytes")
        if profile == "shipping":
            _require(not rel.endswith("sources.json"), f"shipping run served sources.json: {rel}")
        _require(rel in expected_files, f"served file not in frozen LBSHIP-03 package: {rel}")
        _require(not no_store or status == 200, "Safari no-store server only serves HTTP 200")
        if status == 200:
            _require(_is_digest(digest), f"httpResponses[{idx}] missing sha256")
            _require(digest == expected_files[rel],
                     f"served byte mismatch for {rel}: expected {expected_files[rel]}, got {digest}")
            _require(size > 0 or digest == _sha256_bytes(b""), f"empty HTTP body for {rel}")
            _require(served.setdefault(rel, size) == size, f"inconsistent HTTP body sizes for {rel}")
            total_bytes += size
    # Both color changes require their startup groups. The complete deployment
    # is pinned separately. Match optional transfers to host events in verify_session.
    for req in ("index.html", "main.js", "bootstrap.js",
                "p/delivery.json", "p/catalog.json", "p/startup.pack",
                "q/delivery.json", "q/catalog.json", "q/startup.pack"):
        _require(req in served, f"frozen package file was never served: {req}")
    # The b3 site loads raw JS/WASM, never the compressed transport siblings.
    # A cache validation without an observed response body cannot attest to these bytes.
    runtime = {path for path in expected_files if path in ("nova.js", "nova.wasm") or
               (path.startswith("_framework/") and path.endswith((".js", ".wasm")))}
    _require(any(path.endswith(".wasm") for path in runtime), "missing WebAssembly runtime in frozen package")
    for rel in sorted(runtime):
        _require(rel in served, f"frozen runtime file was never served: {rel}")
    return {"responses": len(responses), "uniqueFiles": len(served), "transferredBytes": total_bytes}


def verify_safari_downloads(matrix_info: dict, key: str, responses: list[dict]) -> None:
    """The desktop handoff pins ZIPs as well as file digests. Bind byte counts to the same app."""
    archives = matrix_info.get("archives")
    if archives is None:  # A standalone files-only matrix has no independent lengths.
        return
    _require(isinstance(archives, dict) and isinstance(archives.get(key), dict),
             f"missing desktop archive for {key}")
    meta = archives[key]
    name = meta.get("file")
    _require(_is_str(name) and re.fullmatch(r"[A-Za-z0-9_.-]+\.zip", name), "invalid Web archive name")
    path = Path(matrix_info["packageRoot"]) / name
    _check_plain(path)
    _require(path.is_file(), f"missing frozen Web archive {path}")
    raw = path.read_bytes()
    _require(_is_int(meta.get("size")) and len(raw) == meta["size"] and
             _sha256_bytes(raw) == meta.get("sha256"), f"desktop archive mismatch for {key}")
    build = matrix_info["builds"][key]
    try:
        with zipfile.ZipFile(io.BytesIO(raw)) as package:
            names = package.namelist()
            expected = {"app/" + rel for rel in build["files"]} | {"receipt.json"}
            _require(len(names) == len(expected) and set(names) == expected,
                     "unexpected Web archive inventory")
            _require(_sha256_bytes(package.read("receipt.json")) == build["receipt"],
                     "desktop archive receipt mismatch")
            sizes = {}
            for row in responses:
                rel = row["path"]
                if rel not in sizes:
                    body = package.read("app/" + rel)
                    _require(_sha256_bytes(body) == build["files"][rel], f"desktop payload mismatch for {rel}")
                    sizes[rel] = len(body)
                _require(row["bytes"] == sizes[rel], f"HTTP byte count mismatch for {rel}")
    except (zipfile.BadZipFile, RuntimeError, EOFError) as exc:
        raise MobileWebError(f"invalid Web archive for {key}: {exc}") from exc


def _color_label(event: dict) -> str:
    r, g, b, a = event.get("r"), event.get("g"), event.get("b"), event.get("a")
    if not all(_is_int(v) for v in (r, g, b, a)):
        raise MobileWebError("present event missing integer RGBA channels")
    if (r, g, b, a) == (255, 0, 0, 255):
        return "red"
    if (r, g, b, a) == (0, 255, 0, 255):
        return "green"
    raise MobileWebError(f"unexpected center pixel RGBA=({r},{g},{b},{a})")


def verify_rotation_sample(sample: object) -> str:
    """Check a real viewport measurement against the frozen 16:9 canvas layout."""
    _require(isinstance(sample, dict), "rotation sample must be an object")
    _require(sample.get("__novaRotation", True) is True, "invalid rotation sample marker")
    _require(_is_number(sample.get("nowMs")) and sample["nowMs"] >= 0, "invalid rotation timestamp")
    for field in ("innerWidth", "innerHeight", "screenWidth", "screenHeight", "width", "height"):
        _require(_is_int(sample.get(field)) and 0 < sample[field] <= 0x3FFFFFFF,
                 f"invalid rotation {field}")
    vw, vh = sample["innerWidth"], sample["innerHeight"]
    sw, sh = sample["screenWidth"], sample["screenHeight"]
    _require(vw != vh and sw != sh and (vw > vh) == (sw > sh),
             "screen and viewport orientation disagree")
    _require(vw <= sw + 1 and vh <= sh + 1, "viewport exceeds physical screen")
    direction = "landscape" if vw > vh else "portrait"
    _require(sample.get("type") in (direction + "-primary", direction + "-secondary"),
             "screen.orientation.type disagrees with viewport")
    _require(_is_int(sample.get("angle")) and sample["angle"] in (0, 90, 180, 270),
             "invalid screen.orientation.angle")
    dpr, css_w, css_h = (sample.get(k) for k in ("dpr", "cssWidth", "cssHeight"))
    _require(_is_number(dpr) and 0 < dpr <= 8 and
             all(_is_number(v) and 0 < v <= 641 for v in (css_w, css_h)),
             "invalid rotation DPR or canvas CSS dimensions")
    # innerWidth/Height are rounded CSS pixels. The canvas rect is fractional.
    expected_width = min(640, vw, (vh - 64) * 16 / 9)
    _require(abs(css_w - expected_width) <= 1 and abs(css_h - css_w * 9 / 16) <= 1,
             "canvas CSS dimensions disagree with the frozen 16:9 page")
    # Use the host's Math.round, including positive half-pixel cases.
    _require(sample["width"] == math.floor(css_w * dpr + 0.5) and
             sample["height"] == math.floor(css_h * dpr + 0.5),
             "rotation canvas dimensions disagree with CSS and DPR")
    return direction


def verify_viewport_rotation(
    events: list[dict], observation: object, *, required: bool = False,
) -> tuple[int, int] | None:
    """Bind browser orientation to actual host resize, target, and displayed frame."""
    if not isinstance(observation, dict) or "rotation" not in observation:
        _require(not required, "missing observation.rotation for physical Android capture")
        return None
    pair = observation["rotation"]
    _require(isinstance(pair, list) and len(pair) == 2, "expected exactly two rotation samples")
    before, after = pair
    _require(verify_rotation_sample(before) != verify_rotation_sample(after),
             "rotation requires portrait and landscape viewports")
    _require((after["angle"] - before["angle"]) % 360 in (90, 270),
             "rotation angle did not change by a quarter turn")
    _require(before["dpr"] == after["dpr"], "rotation changed device pixel ratio")
    _require(before["nowMs"] < after["nowMs"], "unordered rotation samples")
    _require((before["width"], before["height"]) != (after["width"], after["height"]),
             "rotation did not change backing dimensions")

    # A phone can emit multiple intermediate resizes. Match the latest surface
    # at each measurement, never a later unrelated resize or context restart.
    index = 0
    surface = state = present = None
    last_target = 0
    last_device = None
    for sample in pair:
        while index < len(events) and events[index]["nowMs"] <= sample["nowMs"] + NOW_MS_EPSILON:
            event = events[index]
            index += 1
            name = event["event"]
            _require(name not in ("release", "quit", "stopped"), "rotation measured after shutdown")
            if name in ("startup", "resize"):
                surface = event
                state = present = None
            elif name == "state":
                state = event
            elif name == "present":
                _require(state is not None, "rotation present before surface state")
                present = event
        _require(surface is not None and state is not None and present is not None,
                 "missing surface, state or present for rotation sample")
        _require(surface.get("dpr") == sample["dpr"] and _is_number(surface.get("dpr")),
                 "rotation DPR disagrees with host")
        _require(state.get("active") is True and state.get("suspended") is False,
                 "rotation sample has no active target")
        for item in (surface, state, present):
            _require(all(_is_int(item.get(k)) and item[k] == sample[k] for k in ("width", "height")),
                     "rotation measurement disagrees with surface, state or present dimensions")
        for k in ("device", "targetGeneration"):
            _require(_is_int(state.get(k)) and _is_int(present.get(k)) and state[k] == present[k] > 0,
                     f"rotation state and present disagree on {k}")
        if last_device is not None:
            _require(surface["event"] == "resize" and surface["nowMs"] > before["nowMs"],
                     "missing host resize between rotation samples")
            _require(present["device"] == last_device, "rotation changed WebGL device")
            _require(all(_is_int(state.get(k)) and state[k] == 0 for k in ("pressed", "captured")),
                     "rotation retained stale input")
        _require(present["targetGeneration"] > last_target, "rotation did not advance targetGeneration")
        last_target = present["targetGeneration"]
        last_device = present["device"]
    return after["width"], after["height"]


def verify_launch_identity(
    app: object, startup: object, *, profile: str, language: str, build_id: str,
    require_wire_profile: bool = False,
) -> None:
    """Bind the original application and startup events to a single receipt."""
    _require(isinstance(app, dict) and app.get("event") == "application", "missing application event")
    _require(isinstance(startup, dict) and startup.get("event") == "startup", "missing startup event")
    _require(_is_str(profile) and profile in _HOST_PROFILES, "unknown receipt profile")
    wire, abi = _HOST_PROFILES[profile]
    _require(_is_int(app.get("status")) and app["status"] == 0, "application status != 0")
    _require(_is_digest(build_id) and app.get("appBuildId") == build_id, "application buildId mismatch")
    _require(_is_int(app.get("abi")) and app["abi"] == abi, "application abi mismatch")
    if require_wire_profile or "runtime" in app or "generation" in app:
        _require(all(_is_int(app.get(k)) and app[k] > 0 for k in ("runtime", "generation")),
                 "invalid application instance identity")
    _require(all(_is_int(event.get("frame")) and event["frame"] == 0 for event in (app, startup)),
             "application/startup must precede the first frame")
    _require(language in ("native", "managed") and startup.get("language") == language, "startup language mismatch")
    # Legacy v1 summaries may carry the receipt's full profile. New viewport
    # captures must contain the exact short label emitted by the frozen host.
    label = startup.get("profile")
    _require(label == wire or (not require_wire_profile and label == profile), "startup profile mismatch")


def _verify_recovered_input(events: list[dict], restored: int, edges: list[dict]) -> None:
    # Older compact traces contain DOM events alone. When the host wire
    # records are available, changed pixels cannot substitute for delivery.
    if not any(row["event"] in ("input", "receipt") or
               (row["event"] == "release" and "gameFrames" in row) for row in events):
        return
    after = events[restored + 1:]
    serials = set()
    for kind, source in enumerate(edges[:2], start=2):
        index = after.index(source) + 1
        _require(index < len(after), "missing host input after recovery")
        event = after[index]
        serial = event.get("serial")
        _require(event["event"] == "input" and _is_int(serial) and serial > 0 and serial not in serials
                 and _is_int(event.get("kind")) and event["kind"] == kind
                 and _is_int(event.get("code")) and event["code"] == 1
                 and all(_is_int(event.get(k)) and event[k] == source.get(k) for k in ("frame", "x", "y")),
                 "recovered host input disagrees with the touch")
        serials.add(serial)
        acknowledgements = [row for row in after[index + 1:]
                            if row["event"] == "receipt" and row.get("serial") == serial]
        _require(len(acknowledgements) == 1, "missing or duplicate recovered touch receipt")
        ack = acknowledgements[0]
        _require(all(_is_int(ack.get(k)) for k in ("serial", "result", "deliveredFrame"))
                 and ack["result"] == 2 and ack["deliveredFrame"] == ack["frame"] == event["frame"] + 1,
                 "recovered touch was not delivered to the game")


def verify_context_recovery(events: list[dict]) -> str:
    """Check the controlled WebGL loss exercise in a measured mobile session."""
    # An animation frame can see gl.isContextLost() before the DOM callback.
    # Either ordering must describe one uninterrupted pause on the same frame.
    markers = [i for i, row in enumerate(events) if row["event"] == "webglcontextlost"]
    restored = [i for i, row in enumerate(events) if row["event"] == "webglcontextrestored"]
    suspended = [i for i, row in enumerate(events) if row["event"] == "state"
                 and _is_int(row.get("flags")) and row["flags"] & 4]
    _require(len(markers) == len(suspended) == len(restored) == 1,
             "expected one WebGL loss event, lost state and restoration")
    start, end = sorted((markers[0], suspended[0]))
    resume = restored[0]
    _require(end < resume and resume + 1 < len(events), "restoration before WebGL loss acknowledgement")
    previous = next((e for e in reversed(events[:start]) if e["event"] == "present"), None)
    _require(previous is not None, "missing pre-loss present")
    for i in range(start, resume):
        if i not in (start, end):
            _require(events[i]["event"] == "receipt", "unexpected activity during WebGL loss")
    lost, active = events[suspended[0]], events[resume + 1]
    _require(active["event"] == "state", "restored event not followed by host state")
    _require(all(e["frame"] == lost["frame"] for e in events[start:resume + 2]),
             "WebGL loss and recovery crossed a frame boundary")
    for state, available, flags, gpu in ((lost, False, 15, 2), (active, True, 11, 1)):
        _require(state.get("active") is available and state.get("focused") is available
                 and state.get("suspended") is (not available)
                 and _is_int(state.get("gpuState")) and state["gpuState"] == gpu
                 and _is_int(state.get("flags")) and state["flags"] == flags,
                 "invalid WebGL loss or restoration state")
        _require(all(_is_int(state.get(k)) and state[k] == 0 for k in ("pressed", "captured")),
                 "retained input across WebGL loss")
    _require(lost["device"] == previous["device"] < active["device"],
             "WebGL loss and recovery have mismatched device generations")
    _require(all(_is_int(e.get("generation")) and e["generation"] > 0 for e in (previous, lost, active))
             and previous["generation"] < lost["generation"] == active["generation"],
             "WebGL loss did not revoke the old input generation")

    rebound = next((e for e in events[resume + 2:] if e["event"] not in ("receipt", "sample")), None)
    _require(rebound is not None and rebound["event"] == "present" and rebound["frame"] > active["frame"]
             and rebound["device"] == active["device"], "missing fresh present after WebGL recovery")
    for key in ("targetGeneration", "width", "height"):
        _require(all(_is_int(e.get(key)) and e[key] == previous.get(key) and e[key] > 0
                     for e in (previous, lost, active, rebound)), f"WebGL recovery changed {key}")
    _require(rebound.get("revision") == previous.get("revision"),
             "WebGL recovery switched content before the new touch")
    # Only a fresh, complete contact on the rebuilt device can prove input recovery.
    inputs = []
    changed = False
    for row in events[resume + 2:]:
        name = row["event"]
        if name in ("quit", "release", "stopped"):
            break
        if name in ("pointerdown", "pointerup", "pointercancel", "lostpointercapture"):
            inputs.append(row)
        elif name in ("input", "present"):
            _require(_is_int(row.get("generation")) and row["generation"] == active["generation"],
                     "stale input generation after WebGL recovery")
            if name == "present":
                _require(all(_is_int(row.get(k)) and row[k] == active[k]
                             for k in ("device", "targetGeneration", "width", "height")),
                         "stale or unrelated target in post-recovery present")
                if row.get("revision") != rebound.get("revision"):
                    _require(inputs and row["frame"] > inputs[0]["frame"],
                             "post-recovery content changed without a fresh touch")
                    changed = True
    _require(len(inputs) >= 2 and inputs[0]["event"] == "pointerdown" and inputs[1]["event"] == "pointerup"
             and inputs[0].get("pointerType") == inputs[1].get("pointerType") == "touch"
             and _is_int(inputs[0].get("pointerId")) and _is_int(inputs[1].get("pointerId"))
             and inputs[0]["pointerId"] == inputs[1]["pointerId"], "missing fresh post-recovery touch pair")
    _require(changed, "missing content change on the rebuilt device")
    _verify_recovered_input(events, resume, inputs)
    return "state-first" if start == suspended[0] else "dom-first"


def verify_teardown(events: list[dict]) -> None:
    """The host releases one runtime and synchronously reports stopped on that frame."""
    _require(len(events) >= 3, "missing shutdown events")
    quit_event, release, stopped = events[-3:]
    _require(quit_event["event"] == "quit" and quit_event.get("reason") == "button"
             and sum(row["event"] == "quit" for row in events) == 1
             and release["event"] == "release" and stopped["event"] == "stopped"
             and quit_event["frame"] == release["frame"] == stopped["frame"],
             "button quit, release and stopped must terminate the event stream on the same frame")
    counters = ("gameFrames", "callbacks", "settled", "cancelled")
    if any(k in release for k in counters):
        _require(all(_is_int(release.get(k)) and release[k] >= 0 for k in counters)
                 and release["frame"] == release["gameFrames"] == release["settled"]
                 and release["cancelled"] == 1 and release["callbacks"] + 1 == release["settled"],
                 "inconsistent game frame and callback counters at release")
        samples = sum(row["event"] == "sample" for row in events)
        _require(not samples or samples == release["gameFrames"], "sample count disagrees with release")


def _verify_events(events: object, build: dict, observation: object, *, require_rotation: bool = False) -> dict:
    _require(isinstance(events, list) and len(events) >= 10, "insufficient NOVA_WEB events")
    profile = build["profile"]
    language = build["language"]
    p_rev = build["content"]["p"]["contentRevision"]
    q_rev = build["content"]["q"]["contentRevision"]
    c_build = build["content"]["p"]["buildId"]

    app_evt = None
    startup_evt = None
    release_evt = None
    stopped_evt = None
    touch_down = 0
    touch_up = 0
    touch_cancel_idx = -1
    cancel_verified = False
    rotation_idx = -1
    rotation_verified = False
    vis_hidden_idx = -1
    vis_resumed_idx = -1
    vis_suspended_seen = False
    vis_resumed_present = False
    ctx_lost_idx = -1
    ctx_restored_idx = -1
    device_before_loss = None
    device_after_recovery = None
    post_recovery_touch_idx = -1
    post_recovery_color_before = None
    post_recovery_verified = False

    colors_seen = set()
    revisions_seen = set()
    initial_aspect = None
    rotated_dims = None
    last_present = None
    present_count = 0

    for idx, evt in enumerate(events):
        _require(isinstance(evt, dict), f"events[{idx}] must be an object")
        name = evt.get("event")
        _require(_is_str(name) and name, f"events[{idx}] missing event name")
        _require(_is_number(evt.get("nowMs")) and evt["nowMs"] >= 0, f"events[{idx}] missing numeric nowMs")
        _require(_is_int(evt.get("frame")) and evt["frame"] >= 0, f"events[{idx}] invalid frame")
        if idx:
            _require(evt["nowMs"] >= events[idx - 1]["nowMs"] - NOW_MS_EPSILON and evt["frame"] >= events[idx - 1]["frame"],
                     f"events[{idx}] regressing time or frame")

        if name == "error":
            raise MobileWebError(f"runtime reported error event: {evt.get('message')}")
        elif name == "application":
            _require(app_evt is None, "duplicate application event")
            app_evt = evt
        elif name == "startup":
            _require(startup_evt is None, "duplicate startup event")
            verify_launch_identity(
                app_evt, evt, profile=profile, language=language, build_id=build["buildId"],
                require_wire_profile=require_rotation or (isinstance(observation, dict) and "rotation" in observation),
            )
            w, h, dpr = evt.get("width"), evt.get("height"), evt.get("dpr")
            _require(_is_int(w) and w > 0 and _is_int(h) and h > 0 and _is_number(dpr) and dpr > 0,
                     "invalid startup dimensions/dpr")
            initial_aspect = w > h
            startup_evt = evt
        elif name == "pointerdown":
            _require(evt.get("pointerType") == "touch",
                     f"LBSHIP-05 requires real touch input, got pointerType={evt.get('pointerType')!r}")
            touch_down += 1
            if ctx_restored_idx >= 0 and device_after_recovery is not None and post_recovery_touch_idx < 0:
                post_recovery_touch_idx = idx
                if last_present is not None:
                    post_recovery_color_before = _color_label(last_present)
        elif name == "pointerup":
            _require(evt.get("pointerType") == "touch",
                     f"LBSHIP-05 requires real touch input, got pointerType={evt.get('pointerType')!r}")
            touch_up += 1
        elif name in ("pointercancel", "lostpointercapture"):
            if touch_cancel_idx < 0:
                touch_cancel_idx = idx
        elif name == "resize":
            w, h = evt.get("width"), evt.get("height")
            _require(_is_int(w) and w > 0 and _is_int(h) and h > 0, "invalid resize dimensions")
            if initial_aspect is not None and (w > h) != initial_aspect and rotation_idx < 0:
                rotation_idx = idx
                rotated_dims = (w, h)
        elif name == "visibilitychange":
            hidden = evt.get("hidden")
            _require(_is_bool(hidden), "visibilitychange.hidden must be boolean")
            if hidden and vis_hidden_idx < 0:
                vis_hidden_idx = idx
            elif (not hidden) and vis_hidden_idx >= 0 and vis_resumed_idx < 0:
                vis_resumed_idx = idx
        elif name == "pagehide":
            if evt.get("persisted") is True and vis_hidden_idx < 0:
                vis_hidden_idx = idx
        elif name == "pageshow":
            if vis_hidden_idx >= 0 and vis_resumed_idx < 0:
                vis_resumed_idx = idx
        elif name == "webglcontextlost":
            if ctx_lost_idx < 0:
                ctx_lost_idx = idx
                if last_present is not None:
                    device_before_loss = last_present["device"]
        elif name == "webglcontextrestored":
            if ctx_lost_idx >= 0 and ctx_restored_idx < 0:
                ctx_restored_idx = idx
        elif name == "state":
            active = evt.get("active")
            suspended = evt.get("suspended")
            captured = evt.get("captured")
            pressed = evt.get("pressed")
            device = evt.get("device")
            tgen = evt.get("targetGeneration")
            _require(_is_bool(active) and _is_bool(suspended), "state missing booleans")
            _require(_is_int(captured) and _is_int(pressed) and _is_int(device) and _is_int(tgen),
                     "state missing integer counters")
            if touch_cancel_idx >= 0 and idx > touch_cancel_idx and not cancel_verified:
                if captured == 0 and pressed == 0:
                    cancel_verified = True
            if vis_hidden_idx >= 0 and idx > vis_hidden_idx and vis_resumed_idx < 0:
                if not active and suspended:
                    vis_suspended_seen = True
            if ctx_restored_idx >= 0 and idx > ctx_restored_idx and device_before_loss is not None:
                if device > device_before_loss and active:
                    device_after_recovery = device
        elif name == "present":
            _require(evt["frame"] > (last_present["frame"] if last_present else 0),
                     "present must advance the application frame")
            present_count += 1
            _require(evt.get("build") == c_build, "present content buildId mismatch")
            rev = evt.get("revision")
            _require(rev in (p_rev, q_rev), f"present revision {rev!r} not in frozen p/q")
            revisions_seen.add(rev)
            color = _color_label(evt)
            colors_seen.add(color)
            if rev == p_rev:
                _require(color == "red", "p revision must render red center pixel")
            else:
                _require(color == "green", "q revision must render green center pixel")
            _require(_is_bool(evt.get("managed")) and evt["managed"] == (language == "managed"),
                     "present managed flag mismatch")
            device = evt.get("device")
            tgen = evt.get("targetGeneration")
            _require(_is_int(device) and device >= 1 and _is_int(tgen) and tgen >= 1,
                     "present invalid device/targetGeneration")
            if rotation_idx >= 0 and idx > rotation_idx and rotated_dims is not None:
                if evt.get("width") == rotated_dims[0] and evt.get("height") == rotated_dims[1] and tgen >= 2:
                    rotation_verified = True
            if vis_resumed_idx >= 0 and idx > vis_resumed_idx:
                vis_resumed_present = True
            if ctx_restored_idx >= 0 and idx > ctx_restored_idx and device_before_loss is not None:
                if device > device_before_loss:
                    device_after_recovery = device
            if (post_recovery_touch_idx >= 0 and idx > post_recovery_touch_idx
                    and device_after_recovery is not None and device >= device_after_recovery):
                if post_recovery_color_before is None or color != post_recovery_color_before:
                    post_recovery_verified = True
            last_present = evt
        elif name == "release":
            _require(release_evt is None, "duplicate release event")
            _require(_is_int(evt.get("status")) and evt["status"] == 0, "release status != 0")
            _require(_is_int(evt.get("runtime")) and evt["runtime"] == 0, "runtime token leaked at release")
            _require(_is_bool(evt.get("display")) and evt["display"] is False, "display leaked at release")
            _require(_is_bool(evt.get("state")) and evt["state"] is False, "state leaked at release")
            _require(_is_int(evt.get("sourceReferences")) and evt["sourceReferences"] == 0,
                     "sourceReferences leaked at release")
            release_evt = evt
        elif name == "stopped":
            _require(stopped_evt is None, "duplicate stopped event")
            _require(_is_bool(evt.get("ok")) and evt["ok"] is True, "stopped.ok must be true")
            _require(_is_int(evt.get("status")) and evt["status"] == 0, "stopped.status != 0")
            stopped_evt = evt

    _require(app_evt is not None, "missing application event")
    _require(startup_evt is not None, "missing startup event")
    _require(present_count >= 2, "expected at least 2 present events")
    _require(colors_seen == {"red", "green"} and revisions_seen == {p_rev, q_rev},
             "mobile run must verify both p (red) and q (green) content revisions")
    _require(touch_down >= 1 and touch_up >= 1, "missing touch pointerdown/pointerup pair")
    _require(touch_cancel_idx >= 0 and cancel_verified, "missing touch cancel recovery check")
    measured = verify_viewport_rotation(events, observation, required=require_rotation)
    if measured is None:
        _require(rotation_idx >= 0 and rotation_verified, "missing orientation rotation resize/present check")
    else:
        rotated_dims = measured
    _require(vis_hidden_idx >= 0 and vis_suspended_seen and vis_resumed_idx > vis_hidden_idx and vis_resumed_present,
             "missing page hide/suspend/resume present cycle")
    _require(ctx_lost_idx >= 0 and ctx_restored_idx > ctx_lost_idx
             and device_before_loss is not None and device_after_recovery is not None
             and device_after_recovery > device_before_loss,
             "missing WebGL2 context loss and device generation recovery")
    _require(post_recovery_touch_idx >= 0 and post_recovery_verified,
             "missing post-recovery valid touch input and color change")
    _require(release_evt is not None and stopped_evt is not None, "missing clean release/stopped events")
    verify_teardown(events)
    loss_order = verify_context_recovery(events) if measured else None

    _require(isinstance(observation, dict), "missing observation block")
    has_inspect = observation.get("novaInspectPresent")
    _require(_is_bool(has_inspect), "observation.novaInspectPresent must be boolean")
    if profile == "shipping":
        _require(has_inspect is False, "shipping package must not expose novaInspect")
    else:
        _require(has_inspect is True, "development package must expose novaInspect")
        _require(observation.get("novaInspectAfterStop") is None,
                 "development novaInspect must return null after stop")

    return {
        "presents": present_count,
        "touchDowns": touch_down,
        "touchUps": touch_up,
        "deviceBeforeLoss": device_before_loss,
        "deviceAfterRecovery": device_after_recovery,
        "rotatedDimensions": list(rotated_dims),
        "rotationSource": "viewport" if measured else "legacy-canvas",
        "contextLossOrder": loss_order,
    }


def verify_session(
    matrix_info: dict, session_path: Path, session_pin: str, *, require_android_rotation: bool = False,
) -> dict:
    """Verify one physical mobile browser session against the frozen desktop Web matrix."""
    session = _load_pinned_json(session_path, session_pin)
    _require(session.get("schema") == "nova.platform.mobile_web.session.v1",
             f"unexpected session schema: {session.get('schema')!r}")
    _require(session.get("matrixPin") == matrix_info["matrixPin"],
             "session matrixPin does not match frozen LBSHIP-03 matrix")
    target = session.get("browserTarget")
    pkg_key = session.get("packageKey")
    _require(pkg_key in matrix_info["builds"], f"unknown packageKey: {pkg_key!r}")
    build = matrix_info["builds"][pkg_key]
    _require(session.get("receiptPin") == build["receipt"],
             f"{pkg_key}: session receiptPin does not match frozen LBSHIP-03 receipt")
    _require(session.get("buildId") == build["buildId"],
             f"{pkg_key}: session buildId does not match frozen LBSHIP-03 buildId")
    _require(_is_bool(session.get("serverClosed")) and session["serverClosed"] is True,
             "local HTTP server must be verified closed")

    _require(session.get("syntheticControlOnly", False) is False,
             "a synthetic control cannot supply a physical session")
    env_summary = _verify_device_environment(target, session.get("environment"))
    http_summary = _verify_http_responses(
        session.get("httpResponses"), build["files"], build["profile"], no_store=target == "ios-safari",
    )
    if target == "ios-safari":
        verify_safari_downloads(matrix_info, pkg_key, session["httpResponses"])
    event_summary = _verify_events(
        session.get("events"), build, session.get("observation"),
        require_rotation=require_android_rotation and target == "android-chrome",
    )
    optional = ["p/onDemand.pack", "q/onDemand.pack"]
    served = {row["path"] for row in session["httpResponses"]}
    startup = next(row for row in session["events"] if row["event"] == "startup")
    # Earlier hosts always fetched both packs. Only an explicit new-mode
    # receipt can justify a subset, and it must match every observed transfer.
    requested = (session["events"][-1].get("requestedPacks")
                 if startup.get("content") == "on-request" else optional)
    _require(isinstance(requested, list) and all(_is_str(name) for name in requested)
             and sorted(requested) == [name for name in optional if name in served],
             "optional pack traffic mismatch")
    if event_summary["rotationSource"] == "viewport":
        # A separately pinned session must prove the same lifecycle as its raw replay.
        # Older summaries may omit coordinates. Never ignore partial measurements.
        from check_touch_rotation_lifecycle import TouchRotationLifecycleError, verify_touch_rotation_events
        events = session["events"]
        measured = any(e["event"] in ("pointerdown", "pointerup") and
                       any(field in e for field in ("x", "y", "clientX", "clientY")) for e in events)
        try:
            verify_touch_rotation_events(events, target=target, observation=session["observation"],
                                         require_touch_coords=measured)
        except TouchRotationLifecycleError as exc:
            raise MobileWebError(str(exc)) from exc

    return {
        "schema": "nova.platform.mobile_web.session_verdict.v1",
        "status": "PASSED",
        "browserTarget": target,
        "packageKey": pkg_key,
        "matrixPin": matrix_info["matrixPin"],
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "sessionPin": session_pin,
        "environment": env_summary,
        "http": http_summary,
        "events": event_summary,
    }


def verify_gate(
    matrix_path: Path, matrix_pin: str, session_specs: list[tuple[Path, str]], *,
    require_android_rotation: bool = False,
) -> dict:
    """Evaluate full LBSHIP-05 gate across Android Chrome and iOS Safari."""
    matrix_info = load_frozen_web_matrix(matrix_path, matrix_pin)
    coverage = {target: {} for target in REQUIRED_TARGETS}
    verified = []
    seen_pins = set()

    for session_path, session_pin in session_specs:
        verdict = verify_session(matrix_info, session_path, session_pin,
                                 require_android_rotation=require_android_rotation)
        _require(session_pin not in seen_pins, f"duplicate session pin supplied: {session_pin}")
        seen_pins.add(session_pin)
        target = verdict["browserTarget"]
        pkg = verdict["packageKey"]
        _require(pkg not in coverage[target], f"duplicate session for {target} / {pkg}")
        coverage[target][pkg] = session_pin
        verified.append(verdict)

    missing = {}
    for target in REQUIRED_TARGETS:
        absent = [pkg for pkg in REQUIRED_PACKAGES if pkg not in coverage[target]]
        if absent:
            missing[target] = absent

    passed = len(missing) == 0
    return {
        "schema": "nova.platform.mobile_web.gate.v1",
        "verdict": "PASSED" if passed else "BLOCKED",
        "matrixPin": matrix_info["matrixPin"],
        "kit": matrix_info["kit"],
        "requiredTargets": list(REQUIRED_TARGETS),
        "requiredPackages": list(REQUIRED_PACKAGES),
        "verifiedCount": len(verified),
        "missing": missing,
        "coverage": coverage,
        "sessions": verified,
    }


def _parse_session_arg(value: str) -> tuple[Path, str]:
    if "=" not in value:
        raise MobileWebError(f"expected <session.json>=<sha256>, got: {value!r}")
    raw_path, pin = value.rsplit("=", 1)
    return Path(raw_path).resolve(), pin


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_mat = sub.add_parser("check-matrix", help="Validate frozen LBSHIP-03 desktop matrix.json")
    p_mat.add_argument("--matrix", type=Path, required=True)
    p_mat.add_argument("--matrix-pin", required=True)

    p_ses = sub.add_parser("verify-session", help="Verify one mobile browser session record")
    p_ses.add_argument("--matrix", type=Path, required=True)
    p_ses.add_argument("--matrix-pin", required=True)
    p_ses.add_argument("--session", type=Path, required=True)
    p_ses.add_argument("--session-pin", required=True)
    p_ses.add_argument("--out", type=Path)

    p_gate = sub.add_parser("verify-gate", help="Evaluate full LBSHIP-05 gate across Android Chrome & iOS Safari")
    p_gate.add_argument("--matrix", type=Path, required=True)
    p_gate.add_argument("--matrix-pin", required=True)
    p_gate.add_argument("--session", action="append", default=[], metavar="PATH=SHA256")
    p_gate.add_argument("--out", type=Path)
    for command in (p_ses, p_gate):
        command.add_argument("--require-android-rotation", action="store_true",
                             help="Require measured screen and viewport rotation for Android Chrome")

    args = parser.parse_args(argv)
    try:
        if args.command == "check-matrix":
            info = load_frozen_web_matrix(args.matrix.resolve(), args.matrix_pin)
            summary = {
                "schema": "nova.platform.mobile_web.matrix_check.v1",
                "status": "OK",
                "matrixPin": info["matrixPin"],
                "kit": info["kit"],
                "packages": {k: {"buildId": v["buildId"], "receipt": v["receipt"], "fileCount": len(v["files"])}
                             for k, v in info["builds"].items()},
            }
            print(json.dumps(summary, indent=2, sort_keys=True))
            return 0
        if args.command == "verify-session":
            info = load_frozen_web_matrix(args.matrix.resolve(), args.matrix_pin)
            result = verify_session(info, args.session.resolve(), args.session_pin,
                                    require_android_rotation=args.require_android_rotation)
            if args.out:
                _require(not os.path.lexists(args.out), f"refusing to overwrite existing {args.out}")
                args.out.parent.mkdir(parents=True, exist_ok=True)
                args.out.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
            print(json.dumps(result, indent=2, sort_keys=True))
            return 0
        specs = [_parse_session_arg(item) for item in args.session]
        result = verify_gate(args.matrix.resolve(), args.matrix_pin, specs,
                             require_android_rotation=args.require_android_rotation)
        if args.out:
            _require(not os.path.lexists(args.out), f"refusing to overwrite existing {args.out}")
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(json.dumps(result, indent=2, sort_keys=True))
        return 0 if result["verdict"] == "PASSED" else 2
    except MobileWebError as exc:
        print(f"LBSHIP-05 verification failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
