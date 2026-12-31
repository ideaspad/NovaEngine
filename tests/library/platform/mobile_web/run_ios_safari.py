"""Physical iOS Safari harness and session capture helper for LBSHIP-05.

Serves verified in-memory bytes from an unpacked frozen LBSHIP-03 Web package
strictly bound to matrix.json over an ephemeral HTTP server. Refuses iOS
Simulators, Chrome/Firefox/Edge/Opera on iOS, desktop browsers, unpinned or
swapped site bytes, and shipping sources.json leaks. Emits both
`nova.platform.mobile_web.http_capture.v1` and a `nova.platform.mobile_web.session.v1`
template with `serverClosed=true` only after the local HTTP server is shut down.
Run `assemble --help` for offline replay of the completed Safari records.
"""
from __future__ import annotations

import argparse
from functools import partial
import hashlib
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
from types import MappingProxyType
from typing import Any

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

from verify_mobile import (  # noqa: E402
    MobileWebError,
    _check_plain,
    _is_bool,
    _is_digest,
    _is_int,
    _is_str,
    _load_pinned_json,
    _sha256_bytes,
    _verify_device_environment,
    _verify_events,
    _verify_http_responses,
    is_ios_udid,
    load_frozen_web_matrix,
    verify_safari_downloads,
    validate_ios_safari_user_agent,
    validate_ios_browser_version,
    validate_ios_device_info,
)

BROWSER_TARGET = "ios-safari"
HTTP_CAPTURE_SCHEMA = "nova.platform.mobile_web.http_capture.v1"
SESSION_SCHEMA = "nova.platform.mobile_web.session.v1"

_MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".wasm": "application/wasm",
    ".json": "application/json; charset=utf-8",
    ".webmanifest": "application/manifest+json; charset=utf-8",
}

_SAFARI_VERSION_RE = re.compile(r"\bVersion/([0-9]+(?:\.[0-9]+)*)\b", re.IGNORECASE)
_NOVA_WEB_LINE_RE = re.compile(r"\bNOVA_WEB\s+(\{.*\})\s*$")


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise MobileWebError(message)


def _loads_strict_json(raw: bytes | str, label: str) -> Any:
    text = raw.decode("utf-8") if isinstance(raw, bytes) else raw

    def unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for k, v in pairs:
            if k in obj:
                raise MobileWebError(f"duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    try:
        return json.loads(text, object_pairs_hook=unique_pairs)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise MobileWebError(f"invalid JSON in {label}: {exc}") from exc


def extract_safari_version_from_ua(ua: str) -> str:
    """Extract a normalized 'Safari <version>' string from a validated iOS Safari UA."""
    validate_ios_safari_user_agent(ua)
    match = _SAFARI_VERSION_RE.search(ua)
    _require(match is not None, f"unable to extract Safari Version/ from userAgent: {ua!r}")
    return f"Safari {match.group(1)}"


def validate_ios_safari_environment(env: object) -> dict[str, Any]:
    """Validate a complete `session.environment` record for physical iOS Safari."""
    _require(isinstance(env, dict), "session.environment must be an object")
    _verify_device_environment(BROWSER_TARGET, env)
    return {
        "deviceId": env["deviceId"].strip(),
        "deviceModel": env["deviceModel"].strip(),
        "osVersion": env["osVersion"].strip(),
        "browserVersion": env["browserVersion"].strip(),
        "platform": env["platform"].strip(),
        "webglVendor": env["webglVendor"].strip(),
        "webglRenderer": env["webglRenderer"].strip(),
        "maxTouchPoints": env["maxTouchPoints"],
    }


def probe_physical_ios_ideviceinfo(ideviceinfo: Path, udid: str) -> dict[str, Any]:
    """Probe a physical USB-attached iOS device via libimobiledevice `ideviceinfo`."""
    _require(is_ios_udid(udid), "invalid physical iOS UDID")
    _check_plain(ideviceinfo)
    exe = ideviceinfo.resolve()
    _check_plain(exe)
    _require(exe.is_file(), f"missing ideviceinfo executable: {exe}")

    proc = subprocess.run([str(exe), "-u", udid], capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise MobileWebError(f"ideviceinfo -u {udid} failed ({proc.returncode}): {proc.stderr.strip()}")

    props: dict[str, str] = {}
    for line in proc.stdout.splitlines():
        if ":" in line:
            key, val = line.split(":", 1)
            key = key.strip()
            if key in ("UniqueDeviceID", "DeviceClass", "ProductType", "ProductName", "ProductVersion",
                       "CPUArchitecture", "HardwarePlatform"):
                _require(key not in props, f"duplicate ideviceinfo field: {key}")
                props[key] = val.strip()

    reported_udid = props.get("UniqueDeviceID", "")
    _require(reported_udid == udid,
             f"ideviceinfo UniqueDeviceID mismatch: expected {udid!r}, got {reported_udid!r}")
    device_class = props.get("DeviceClass", "")
    _require(device_class in ("iPhone", "iPad"),
             f"unsupported iOS DeviceClass (expected iPhone/iPad): {device_class!r}")
    product_type = props.get("ProductType", "")
    product_version = props.get("ProductVersion", "")
    _require(bool(product_version), "ideviceinfo missing ProductVersion")
    os_prefix = "iPadOS" if device_class == "iPad" else "iOS"
    model = props.get("ProductName") or product_type
    if model and "iphone" not in model.casefold() and "ipad" not in model.casefold():
        model = product_type or device_class

    return validate_ios_device_info({
        "deviceId": udid,
        "deviceModel": model,
        "productType": product_type or None,
        "osVersion": f"{os_prefix} {product_version}",
        "abi": props.get("CPUArchitecture", ""),
        "hardwarePlatform": props.get("HardwarePlatform") or None,
        "isSimulator": False,
        "reality": "physical",
    })


def probe_physical_ios_devicectl(
    udid: str,
    *,
    devicectl_json: Path | None = None,
    xcrun: Path | None = None,
) -> dict[str, Any]:
    """Verify a physical iOS device from `xcrun devicectl list devices --json-output`."""
    _require(is_ios_udid(udid), "invalid physical iOS UDID")

    if devicectl_json is not None:
        _check_plain(devicectl_json)
        json_path = devicectl_json.resolve()
        _check_plain(json_path)
        _require(json_path.is_file(), f"missing devicectl JSON: {json_path}")
        payload = _loads_strict_json(json_path.read_bytes(), str(json_path))
    else:
        _require(xcrun is not None, "either devicectl_json or xcrun must be provided")
        _check_plain(xcrun)
        xcrun_path = xcrun.resolve()
        _check_plain(xcrun_path)
        _require(xcrun_path.is_file(), f"missing xcrun executable: {xcrun_path}")
        with tempfile.TemporaryDirectory() as tmp:
            out_json = Path(tmp) / "devices.json"
            proc = subprocess.run(
                [str(xcrun_path), "devicectl", "list", "devices", "--json-output", str(out_json)],
                capture_output=True, text=True, check=False,
            )
            if proc.returncode != 0:
                raise MobileWebError(f"xcrun devicectl failed ({proc.returncode}): {proc.stderr.strip()}")
            _require(out_json.is_file(), "xcrun devicectl did not produce devices.json")
            payload = _loads_strict_json(out_json.read_bytes(), str(out_json))

    _require(isinstance(payload, dict), "devicectl output must be a JSON object")
    result_block = payload.get("result")
    _require(isinstance(result_block, dict), "devicectl output missing result object")
    devices = result_block.get("devices")
    _require(isinstance(devices, list), "devicectl output missing result.devices list")

    matches = []
    for entry in devices:
        if not isinstance(entry, dict):
            continue
        hw = entry.get("hardwareProperties") or {}
        if not isinstance(hw, dict):
            continue
        if hw.get("udid") == udid or entry.get("identifier") == udid:
            matches.append(entry)
    _require(len(matches) == 1, f"expected one devicectl record for the UDID, found {len(matches)}")
    matched = matches[0]

    hw = matched.get("hardwareProperties") or {}
    dev_props = matched.get("deviceProperties") or {}
    conn_props = matched.get("connectionProperties") or {}
    _require(isinstance(hw, dict) and isinstance(dev_props, dict) and isinstance(conn_props, dict),
             "malformed devicectl device entry")
    _require(hw.get("udid", matched.get("identifier")) == udid, "devicectl hardware UDID mismatch")

    reality = hw.get("reality")
    _require(_is_str(reality) and reality.casefold() == "physical",
             f"iOS Simulator or non-physical device rejected (reality={reality!r})")
    platform = hw.get("platform")
    _require(_is_str(platform) and platform in ("iOS", "iPadOS"),
             f"non-iOS or Simulator platform rejected: {platform!r}")
    device_type = hw.get("deviceType")
    _require(_is_str(device_type) and device_type in ("iPhone", "iPad"),
             f"unsupported iOS deviceType rejected: {device_type!r}")
    pairing = conn_props.get("pairingState")
    _require(_is_str(pairing) and pairing.casefold() == "paired",
             f"iOS device {udid!r} is not paired (pairingState={pairing!r})")

    os_ver_num = dev_props.get("osVersionNumber")
    _require(_is_str(os_ver_num) and os_ver_num.strip(), "devicectl missing deviceProperties.osVersionNumber")
    os_prefix = "iPadOS" if device_type == "iPad" else "iOS"
    model = hw.get("marketingName") or hw.get("productType") or ""
    cpu_type = hw.get("cpuType")
    abi = cpu_type.get("name") if isinstance(cpu_type, dict) else cpu_type
    _require(_is_str(abi) and abi.strip(), "devicectl missing physical CPU architecture")

    return validate_ios_device_info({
        "deviceId": udid,
        "deviceModel": model,
        "productType": hw.get("productType"),
        "osVersion": f"{os_prefix} {os_ver_num.strip()}",
        "abi": abi,
        "isSimulator": False,
        "reality": reality,
    })


def load_pinned_app_tree(
    matrix_info: dict[str, Any],
    package_key: str,
    package_dir: Path,
) -> tuple[dict[str, Any], dict[str, bytes]]:
    """Read and SHA-256 verify every file of an unpacked frozen LBSHIP-03 package into memory."""
    _require(package_key in matrix_info["builds"], f"unsupported packageKey: {package_key}")
    build = matrix_info["builds"][package_key]
    _check_plain(package_dir)
    package_dir = package_dir.resolve()
    _check_plain(package_dir)
    _require(package_dir.is_dir(), f"missing package directory: {package_dir}")

    receipt_path = package_dir / "receipt.json"
    _check_plain(receipt_path)
    _require(receipt_path.is_file(), f"missing receipt.json in {package_dir}")
    receipt_bytes = receipt_path.read_bytes()
    _require(_sha256_bytes(receipt_bytes) == build["receipt"],
             "receipt.json digest does not match frozen LBSHIP-03 matrix")

    app_root = package_dir / "app"
    _check_plain(app_root)
    _require(app_root.is_dir(), f"missing app/ directory in {package_dir}")

    actual: dict[str, bytes] = {}
    for root, dirs, files in os.walk(app_root):
        root_p = Path(root)
        _check_plain(root_p)
        for d in dirs:
            _check_plain(root_p / d)
        for name in files:
            fp = root_p / name
            _check_plain(fp)
            rel = fp.relative_to(app_root).as_posix()
            if build["profile"] == "shipping":
                _require(not rel.endswith("sources.json"),
                         f"shipping package must not contain sources.json: {rel}")
            actual[rel] = fp.read_bytes()

    expected = build["files"]
    _require(set(actual.keys()) == set(expected.keys()),
             "unpacked app/ inventory does not match frozen LBSHIP-03 files")
    for rel, data in actual.items():
        _require(_sha256_bytes(data) == expected[rel],
                 f"byte mismatch in unpacked app/{rel}")
    return build, actual


def _normalize_request_path(raw_target: str) -> str:
    """Normalize an HTTP request path and reject directory traversal or encoded escapes."""
    raw_path = raw_target.split("#", 1)[0].split("?", 1)[0]
    low = raw_path.casefold()
    _require("\x00" not in raw_path and "\\" not in raw_path, "invalid path separator or NUL byte")
    _require("%2e" not in low and "%2f" not in low and "%5c" not in low,
             "percent-encoded path traversal rejected")
    if raw_path in ("", "/"):
        return "index.html"
    _require(raw_path.startswith("/"), "malformed request path")
    rel = raw_path[1:]
    parts = rel.split("/")
    _require(all(part not in ("", ".", "..") for part in parts), "path traversal or empty segment rejected")
    return rel


class _PinnedIosHandler(BaseHTTPRequestHandler):
    def __init__(
        self,
        *args: Any,
        store: MappingProxyType[str, bytes],
        digests: MappingProxyType[str, str],
        profile: str,
        require_ios_safari_ua: bool,
        responses: list[dict[str, Any]],
        rejected: list[dict[str, Any]],
        observed_uas: list[str],
        lock: threading.Lock,
        **kwargs: Any,
    ) -> None:
        self._store = store
        self._digests = digests
        self._profile = profile
        self._require_ios_safari_ua = require_ios_safari_ua
        self._responses = responses
        self._rejected = rejected
        self._observed_uas = observed_uas
        self._lock = lock
        super().__init__(*args, **kwargs)

    def log_message(self, format: str, *args: Any) -> None:
        return

    def _send_text(self, status: HTTPStatus, body: str, extra_headers: dict[str, str] | None = None) -> None:
        payload = body.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(payload)

    def _reject(self, status: HTTPStatus, reason: str, ua: str) -> None:
        with self._lock:
            self._rejected.append({
                "method": self.command,
                "path": self.path,
                "status": int(status),
                "userAgent": ua,
                "reason": reason,
            })
        headers = {"Allow": "GET"} if status == HTTPStatus.METHOD_NOT_ALLOWED else None
        self._send_text(status, f"{reason}\n", extra_headers=headers)

    def do_GET(self) -> None:
        ua = self.headers.get("User-Agent", "")
        if self._require_ios_safari_ua:
            try:
                validated_ua = validate_ios_safari_user_agent(ua)
            except MobileWebError as exc:
                self._reject(HTTPStatus.FORBIDDEN, str(exc), ua)
                return
            with self._lock:
                if validated_ua not in self._observed_uas:
                    self._observed_uas.append(validated_ua)

        try:
            rel = _normalize_request_path(self.path)
        except MobileWebError as exc:
            self._reject(HTTPStatus.BAD_REQUEST, str(exc), ua)
            return

        if self._profile == "shipping" and rel.endswith("sources.json"):
            self._reject(HTTPStatus.FORBIDDEN, f"shipping profile refuses sources.json: {rel}", ua)
            return

        data = self._store.get(rel)
        if data is None:
            self._reject(HTTPStatus.NOT_FOUND, f"unpinned path not found: {rel}", ua)
            return

        digest = hashlib.sha256(data).hexdigest()
        expected = self._digests.get(rel)
        if expected is None or digest != expected:
            self._reject(HTTPStatus.INTERNAL_SERVER_ERROR, f"pinned digest integrity error for {rel}", ua)
            return

        ctype = _MIME.get(Path(rel).suffix.lower(), "application/octet-stream")
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Accept-Ranges", "none")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(data)
        with self._lock:
            self._responses.append({
                "path": rel,
                "status": 200,
                "bytes": len(data),
                "sha256": digest,
            })

    def _reject_method(self) -> None:
        ua = self.headers.get("User-Agent", "")
        self._reject(HTTPStatus.METHOD_NOT_ALLOWED, f"HTTP method {self.command} rejected", ua)

    do_POST = _reject_method
    do_PUT = _reject_method
    do_DELETE = _reject_method
    do_PATCH = _reject_method
    do_HEAD = _reject_method


class PinnedIosServer:
    """Lifecycle handle for the pinned in-memory HTTP server."""

    def __init__(
        self,
        server: ThreadingHTTPServer,
        thread: threading.Thread,
        responses: list[dict[str, Any]],
        rejected: list[dict[str, Any]],
        observed_uas: list[str],
        lock: threading.Lock,
        bind_host: str,
        port: int,
    ) -> None:
        self.server = server
        self.thread = thread
        self._responses = responses
        self._rejected = rejected
        self._observed_uas = observed_uas
        self._lock = lock
        self.bind_host = bind_host
        self.port = port
        self._closed = False

    @property
    def closed(self) -> bool:
        return self._closed and not self.thread.is_alive()

    @property
    def responses(self) -> list[dict[str, Any]]:
        with self._lock:
            return [dict(item) for item in self._responses]

    @property
    def rejected_requests(self) -> list[dict[str, Any]]:
        with self._lock:
            return [dict(item) for item in self._rejected]

    @property
    def observed_user_agents(self) -> list[str]:
        with self._lock:
            return list(self._observed_uas)

    def close(self) -> None:
        if not self._closed:
            self.server.shutdown()
            self.server.server_close()
            self.thread.join(timeout=5.0)
            _require(not self.thread.is_alive(), "pinned HTTP server thread did not terminate cleanly")
            self._closed = True

    def __enter__(self) -> PinnedIosServer:
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.close()


def start_pinned_server(
    store: dict[str, bytes],
    *,
    expected_digests: dict[str, str] | None = None,
    profile: str = "development",
    bind_host: str = "127.0.0.1",
    port: int = 0,
    require_ios_safari_ua: bool = True,
) -> PinnedIosServer:
    """Start an ephemeral HTTP server backed exclusively by verified in-memory bytes."""
    _require(isinstance(store, dict) and len(store) > 0, "pinned store must be a non-empty dict")
    _require(profile in ("development", "shipping"), f"unsupported profile: {profile!r}")

    snapshot: dict[str, bytes] = {}
    digests: dict[str, str] = {}
    for rel, data in store.items():
        _require(_is_str(rel) and rel and not rel.startswith("/") and ".." not in rel.split("/"),
                 f"invalid pinned path: {rel!r}")
        _require(isinstance(data, bytes), f"store[{rel!r}] must be bytes")
        if profile == "shipping":
            _require(not rel.endswith("sources.json"),
                     f"shipping server refuses to load sources.json: {rel}")
        snapshot[rel] = bytes(data)
        digests[rel] = _sha256_bytes(snapshot[rel])

    if expected_digests is not None:
        _require(set(snapshot.keys()) == set(expected_digests.keys()),
                 "in-memory store inventory does not match expected frozen digests")
        for rel, expected in expected_digests.items():
            _require(_is_digest(expected), f"invalid expected digest for {rel}")
            _require(digests[rel] == expected, f"swapped bytes detected in store for {rel}")

    responses: list[dict[str, Any]] = []
    rejected: list[dict[str, Any]] = []
    observed_uas: list[str] = []
    lock = threading.Lock()
    handler = partial(
        _PinnedIosHandler,
        store=MappingProxyType(snapshot),
        digests=MappingProxyType(digests),
        profile=profile,
        require_ios_safari_ua=require_ios_safari_ua,
        responses=responses,
        rejected=rejected,
        observed_uas=observed_uas,
        lock=lock,
    )
    server = ThreadingHTTPServer((bind_host, port), handler)
    actual_port = int(server.server_address[1])
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return PinnedIosServer(
        server=server,
        thread=thread,
        responses=responses,
        rejected=rejected,
        observed_uas=observed_uas,
        lock=lock,
        bind_host=bind_host,
        port=actual_port,
    )


def _validate_captured_http_responses(
    responses: object,
    expected_files: dict[str, str],
    profile: str,
    *,
    require_complete: bool = False,
) -> list[dict[str, Any]]:
    _require(isinstance(responses, list), "httpResponses must be a list")
    validated: list[dict[str, Any]] = []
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
        if status == 200:
            _require(_is_digest(digest), f"httpResponses[{idx}] missing sha256")
            _require(digest == expected_files[rel],
                     f"served byte mismatch for {rel}: expected {expected_files[rel]}, got {digest}")
        validated.append({
            "path": rel,
            "status": status,
            "bytes": size,
            "sha256": digest,
        })
    if require_complete:
        _verify_http_responses(validated, expected_files, profile, no_store=True)
    return validated


def build_http_capture(
    matrix_info: dict[str, Any],
    package_key: str,
    device: dict[str, Any],
    http_responses: list[dict[str, Any]],
    *,
    server_closed: bool,
    observed_user_agents: list[str] | None = None,
    rejected_requests: list[dict[str, Any]] | None = None,
) -> dict[str, Any]:
    """Build and validate a `nova.platform.mobile_web.http_capture.v1` record."""
    _require(_is_bool(server_closed) and server_closed is True,
             "http_capture.v1 requires serverClosed=true after server shutdown")
    _require(package_key in matrix_info["builds"], f"unsupported packageKey: {package_key}")
    build = matrix_info["builds"][package_key]
    normalized_device = validate_ios_device_info(device)
    validated_responses = _validate_captured_http_responses(
        http_responses, build["files"], build["profile"], require_complete=False,
    )
    uas = []
    for ua in (observed_user_agents or []):
        uas.append(validate_ios_safari_user_agent(ua))
    return {
        "schema": HTTP_CAPTURE_SCHEMA,
        "browserTarget": BROWSER_TARGET,
        "matrixPin": matrix_info["matrixPin"],
        "packageKey": package_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "device": normalized_device,
        "serverClosed": True,
        "observedUserAgents": uas,
        "rejectedRequestCount": len(rejected_requests or []),
        "httpResponses": validated_responses,
    }


def build_session_template(
    matrix_info: dict[str, Any],
    package_key: str,
    device: dict[str, Any],
    http_responses: list[dict[str, Any]],
    *,
    server_closed: bool,
    observed_user_agents: list[str] | None = None,
    browser_version: str | None = None,
) -> dict[str, Any]:
    """Build a `nova.platform.mobile_web.session.v1` template bound to frozen LBSHIP-03.

    Runtime-only fields (`maxTouchPoints`, `webglVendor`, `webglRenderer`,
    `events`, `observation.novaInspectPresent`) remain explicitly unfilled so
    an uncompleted template can never falsely pass `verify_mobile.py`.
    """
    _require(_is_bool(server_closed) and server_closed is True,
             "session template requires serverClosed=true after server shutdown")
    _require(package_key in matrix_info["builds"], f"unsupported packageKey: {package_key}")
    build = matrix_info["builds"][package_key]
    normalized_device = validate_ios_device_info(device)
    validated_responses = _validate_captured_http_responses(
        http_responses, build["files"], build["profile"], require_complete=False,
    )

    ua = ""
    if observed_user_agents:
        ua = validate_ios_safari_user_agent(observed_user_agents[0])
        for extra_ua in observed_user_agents[1:]:
            validate_ios_safari_user_agent(extra_ua)

    if browser_version is not None:
        resolved_browser_ver = validate_ios_browser_version(browser_version)
    elif "browserVersion" in normalized_device:
        resolved_browser_ver = normalized_device["browserVersion"]
    elif ua:
        resolved_browser_ver = extract_safari_version_from_ua(ua)
    else:
        resolved_browser_ver = ""

    if ua and "ipad" in ua.casefold():
        platform_name = "iPad"
    elif "ipad" in normalized_device["deviceModel"].casefold():
        platform_name = "iPad"
    else:
        platform_name = "iPhone"

    return {
        "schema": SESSION_SCHEMA,
        "matrixPin": matrix_info["matrixPin"],
        "browserTarget": BROWSER_TARGET,
        "packageKey": package_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "serverClosed": True,
        "environment": {
            "emulated": False,
            "userAgent": ua,
            "platform": platform_name,
            "maxTouchPoints": None,
            "deviceModel": normalized_device["deviceModel"],
            "deviceId": normalized_device["deviceId"],
            "osVersion": normalized_device["osVersion"],
            "browserVersion": resolved_browser_ver,
            "webglVendor": "",
            "webglRenderer": "",
        },
        "httpResponses": validated_responses,
        "events": [],
        "observation": {
            "novaInspectPresent": None,
            "novaInspectAfterStop": None,
            "rotation": [],
        },
    }


def parse_nova_web_console_lines(text: str) -> list[dict[str, Any]]:
    """Extract and strictly parse `NOVA_WEB {...}` JSON event lines from Safari console logs."""
    _require(_is_str(text), "console log text must be a string")
    events: list[dict[str, Any]] = []
    for lineno, line in enumerate(text.splitlines(), start=1):
        match = _NOVA_WEB_LINE_RE.search(line)
        if not match:
            continue
        parsed = _loads_strict_json(match.group(1), f"console line {lineno}")
        _require(isinstance(parsed, dict), f"NOVA_WEB event on line {lineno} must be a JSON object")
        events.append(parsed)
    return events


def load_pinned_http_capture(capture_path: Path, capture_pin: str) -> dict[str, Any]:
    """Load and SHA-256 verify a `nova.platform.mobile_web.http_capture.v1` file."""
    _check_plain(capture_path)
    capture = _load_pinned_json(capture_path.resolve(), capture_pin)
    _require(capture.get("schema") == HTTP_CAPTURE_SCHEMA,
             f"unexpected http_capture schema: {capture.get('schema')!r}")
    _require(_is_bool(capture.get("serverClosed")) and capture["serverClosed"] is True,
             "http_capture must have serverClosed=true")
    return capture


def assemble_ios_safari_session(
    matrix_info: dict[str, Any],
    http_capture: dict[str, Any],
    environment: dict[str, Any],
    events: list[dict[str, Any]],
    observation: dict[str, Any],
) -> dict[str, Any]:
    """Assemble and strictly validate a `nova.platform.mobile_web.session.v1` from a capture."""
    _require(isinstance(http_capture, dict), "http_capture must be a JSON object")
    _require(http_capture.get("schema") == HTTP_CAPTURE_SCHEMA,
             f"unexpected http_capture schema: {http_capture.get('schema')!r}")
    _require(http_capture.get("browserTarget") in (None, BROWSER_TARGET),
             f"unexpected http_capture browserTarget: {http_capture.get('browserTarget')!r}")
    _require(http_capture.get("matrixPin") == matrix_info["matrixPin"],
             "http_capture matrixPin does not match frozen LBSHIP-03 matrix")
    _require(_is_bool(http_capture.get("serverClosed")) and http_capture["serverClosed"] is True,
             "http_capture must have serverClosed=true")

    pkg_key = http_capture.get("packageKey")
    _require(pkg_key in matrix_info["builds"], f"unknown packageKey in capture: {pkg_key!r}")
    build = matrix_info["builds"][pkg_key]
    _require(http_capture.get("receiptPin") == build["receipt"],
             "http_capture receiptPin does not match frozen LBSHIP-03 receipt")
    _require(http_capture.get("buildId") == build["buildId"],
             "http_capture buildId does not match frozen LBSHIP-03 buildId")

    device = validate_ios_device_info(http_capture.get("device"))
    _require(isinstance(environment, dict), "environment must be an object")
    merged_env = dict(environment)
    merged_env.setdefault("deviceId", device["deviceId"])
    merged_env.setdefault("deviceModel", device["deviceModel"])
    merged_env.setdefault("osVersion", device["osVersion"])
    _require(merged_env["deviceId"] == device["deviceId"], "environment deviceId mismatch with capture device")
    _require(merged_env["deviceModel"] == device["deviceModel"], "environment deviceModel mismatch with capture device")
    _require(merged_env["osVersion"] == device["osVersion"], "environment osVersion mismatch with capture device")

    validate_ios_safari_environment(merged_env)
    validated_responses = _validate_captured_http_responses(
        http_capture.get("httpResponses"), build["files"], build["profile"], require_complete=True,
    )
    verify_safari_downloads(matrix_info, pkg_key, validated_responses)
    _verify_events(events, build, observation)

    return {
        "schema": SESSION_SCHEMA,
        "matrixPin": matrix_info["matrixPin"],
        "browserTarget": BROWSER_TARGET,
        "packageKey": pkg_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "serverClosed": True,
        "environment": merged_env,
        "httpResponses": validated_responses,
        "events": events,
        "observation": observation,
    }


def canonical_json_bytes(payload: dict[str, Any]) -> bytes:
    return (json.dumps(payload, indent=2, sort_keys=True, allow_nan=False) + "\n").encode("utf-8")


def _write_json_new(path: Path, payload: dict[str, Any]) -> str:
    _require(not os.path.lexists(path), f"refusing to overwrite existing output: {path}")
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = canonical_json_bytes(payload)
    with path.open("xb") as stream:
        stream.write(raw)
    return _sha256_bytes(raw)


def _resolve_device_from_args(args: argparse.Namespace) -> dict[str, Any]:
    if args.ideviceinfo is not None:
        device = probe_physical_ios_ideviceinfo(args.ideviceinfo, args.udid)
        if args.browser_version is not None:
            device["browserVersion"] = validate_ios_browser_version(args.browser_version)
        return device
    if args.devicectl_json is not None:
        device = probe_physical_ios_devicectl(args.udid, devicectl_json=args.devicectl_json)
        if args.browser_version is not None:
            device["browserVersion"] = validate_ios_browser_version(args.browser_version)
        return device
    if args.xcrun is not None:
        device = probe_physical_ios_devicectl(args.udid, xcrun=args.xcrun)
        if args.browser_version is not None:
            device["browserVersion"] = validate_ios_browser_version(args.browser_version)
        return device
    _require(args.device_model is not None and args.os_version is not None,
             "provide --ideviceinfo, --devicectl-json, --xcrun, or both --device-model and --os-version")
    raw_device: dict[str, Any] = {
        "deviceId": args.udid,
        "deviceModel": args.device_model,
        "osVersion": args.os_version,
        "isSimulator": False,
        "reality": "physical",
    }
    if args.browser_version is not None:
        raw_device["browserVersion"] = args.browser_version
    return validate_ios_device_info(raw_device)


def replay_safari_session(
    info: dict[str, Any],
    capture_spec: tuple[Path, str],
    observations_spec: tuple[Path, str],
    console_spec: tuple[Path, str],
    *,
    package_key: str | None = None,
) -> dict[str, Any]:
    """Rebuild a session from independently pinned originals without serving or writing files."""
    from check_touch_rotation_lifecycle import verify_capture_log_data

    capture = load_pinned_http_capture(*capture_spec)
    observed = _load_pinned_json(*observations_spec)
    console, console_pin = console_spec
    if package_key is None:
        package_key = capture.get("packageKey")
    _require(_is_str(package_key) and package_key in info["builds"], "unknown Safari packageKey")
    _require(observed.get("schema") == SESSION_SCHEMA and observed.get("events") == [],
             "use the completed template with events left empty for the pinned console log")
    _require(capture.get("browserTarget") == BROWSER_TARGET and capture.get("packageKey") == package_key,
             "Safari capture is for a different target or package")
    _require(observed.get("serverClosed") is True, "template does not record server shutdown")
    for key in ("matrixPin", "browserTarget", "packageKey", "receiptPin", "buildId"):
        _require(observed.get(key) == capture.get(key), f"template {key} mismatch with HTTP capture")
    _require(capture.get("syntheticControlOnly", False) is False and
             observed.get("syntheticControlOnly", False) is False,
             "synthetic controls cannot supply a physical Safari session")
    env, observation = observed.get("environment"), observed.get("observation")
    _require(isinstance(env, dict) and isinstance(observation, dict) and "rotation" in observation,
             "complete environment and observation.rotation before assembly")
    _require("novaInspectAfterStop" in observation and observation["novaInspectAfterStop"] is None,
             "missing or inconsistent post-stop observation")
    uas = capture.get("observedUserAgents")
    _require(isinstance(uas, list) and uas and all(ua == env.get("userAgent") for ua in uas),
             "Safari user agent does not match the HTTP capture")
    # Re-create immutable fields with the same defaults and explicit browser version
    # used by the server. Validate observations separately as 200.0 == 200 in Python.
    expected = build_session_template(
        info, package_key, capture.get("device"), capture.get("httpResponses"),
        server_closed=True, observed_user_agents=uas,
    )
    for key, value in expected["environment"].items():
        if key not in ("maxTouchPoints", "webglVendor", "webglRenderer"):
            _require(key in env and env[key] == value, f"template environment.{key} mismatch")
    build = info["builds"][package_key]
    _validate_captured_http_responses(observed.get("httpResponses"), build["files"], build["profile"],
                                      require_complete=True)
    _require(observed["httpResponses"] == expected["httpResponses"], "template httpResponses mismatch")
    _check_plain(console)
    _require(console.is_file() and _is_digest(console_pin), "invalid console file or pin")
    raw = console.read_bytes()
    _require(_sha256_bytes(raw) == console_pin, "console digest mismatch")
    text = raw.decode("utf-8")
    events = parse_nova_web_console_lines(text)
    _require(len(events) == sum(bool(re.search(r"\bNOVA_WEB\b", line)) for line in text.splitlines()),
             "malformed NOVA_WEB entry in console log")
    session = assemble_ios_safari_session(info, capture, env, events, observation)
    verify_capture_log_data(session, matrix_info=info)
    return session


def _assemble_cli(argv: list[str]) -> int:
    """Combine independently pinned inputs from one completed Safari run, without starting a server."""
    parser = argparse.ArgumentParser(
        prog="run_ios_safari.py assemble",
        description="Replay the HTTP capture, completed observation template and raw Safari console export.",
    )
    for name in ("matrix", "capture", "observations", "console"):
        parser.add_argument("--" + name, type=Path, required=True)
        parser.add_argument("--" + name + "-pin", required=True, help="Independent SHA-256 of the input file")
    parser.add_argument("--package-key", required=True)
    parser.add_argument("--out", type=Path, required=True, help="New session.v1 file")
    args = parser.parse_args(argv)
    try:
        _require(not os.path.lexists(args.out), f"refusing to overwrite existing output: {args.out}")
        info = load_frozen_web_matrix(args.matrix, args.matrix_pin)
        session = replay_safari_session(
            info, (args.capture, args.capture_pin), (args.observations, args.observations_pin),
            (args.console, args.console_pin), package_key=args.package_key,
        )
        session_pin = _write_json_new(args.out, session)
    except (OSError, ValueError, TypeError, KeyError, RecursionError, OverflowError) as exc:
        print(f"Safari session assembly failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps({
        "written": str(args.out), "packageKey": args.package_key, "matrixPin": args.matrix_pin,
        "capturePin": args.capture_pin, "observationsPin": args.observations_pin,
        "consolePin": args.console_pin, "sessionPin": session_pin,
    }, sort_keys=True))
    return 0


def main(argv: list[str] | None = None) -> int:
    args_in = sys.argv[1:] if argv is None else argv
    if args_in[:1] == ["assemble"]:
        return _assemble_cli(args_in[1:])
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--matrix", type=Path, required=True)
    parser.add_argument("--matrix-pin", required=True)
    parser.add_argument("--package-key", required=True)
    parser.add_argument("--package-dir", type=Path, required=True)
    parser.add_argument("--udid", required=True, help="Explicit physical iPhone/iPad UDID")
    parser.add_argument("--device-model", help="Physical iPhone/iPad model (when not probing via tool)")
    parser.add_argument("--os-version", help="Physical iOS/iPadOS version, e.g. 'iOS 18.2'")
    parser.add_argument("--browser-version", help="Optional explicit Safari version, e.g. 'Safari 18.2'")
    probe_group = parser.add_mutually_exclusive_group()
    probe_group.add_argument("--ideviceinfo", type=Path, help="Path to libimobiledevice ideviceinfo")
    probe_group.add_argument("--devicectl-json", type=Path, help="Path to xcrun devicectl devices JSON")
    probe_group.add_argument("--xcrun", type=Path, help="Path to macOS xcrun binary for live devicectl probe")
    parser.add_argument("--bind-host", default="127.0.0.1", help="HTTP listen host (default: 127.0.0.1)")
    parser.add_argument("--advertise-host", help="Optional LAN host/IP to display in the serving URL")
    parser.add_argument("--port", type=int, default=0, help="HTTP listen port (default: 0 ephemeral)")
    parser.add_argument("--out", type=Path, required=True, help="Output path for http_capture.v1 JSON")
    parser.add_argument("--session-template", type=Path,
                        help="Output path for session.v1 template JSON (default: <out>.session_template.json)")
    args = parser.parse_args(argv)

    session_template_path = (
        args.session_template
        if args.session_template is not None
        else args.out.with_name(f"{args.out.stem}.session_template.json")
    )

    if os.path.lexists(args.out):
        print(f"refusing to overwrite existing output: {args.out}", file=sys.stderr)
        return 1
    if os.path.lexists(session_template_path):
        print(f"refusing to overwrite existing session template: {session_template_path}", file=sys.stderr)
        return 1
    if args.out.resolve() == session_template_path.resolve():
        print("--out and --session-template must be distinct paths", file=sys.stderr)
        return 1

    try:
        _check_plain(args.matrix)
        matrix_info = load_frozen_web_matrix(args.matrix.resolve(), args.matrix_pin)
        build, store = load_pinned_app_tree(matrix_info, args.package_key, args.package_dir)
        device = _resolve_device_from_args(args)
        srv = start_pinned_server(
            store,
            expected_digests=build["files"],
            profile=build["profile"],
            bind_host=args.bind_host,
            port=args.port,
            require_ios_safari_ua=True,
        )
    except (MobileWebError, OSError) as exc:
        print(f"preflight failed: {exc}", file=sys.stderr)
        return 1

    try:
        display_host = args.advertise_host or args.bind_host
        url = f"http://{display_host}:{srv.port}/index.html"
        print(json.dumps({
            "status": "SERVING",
            "browserTarget": BROWSER_TARGET,
            "url": url,
            "bindHost": srv.bind_host,
            "port": srv.port,
            "device": device,
            "packageKey": args.package_key,
            "buildId": build["buildId"],
            "receiptPin": build["receipt"],
            "instruction": (
                "Open URL in physical iOS Safari (not Simulator, Chrome, or Firefox), "
                "execute touch, touchcancel, rotation, hide/resume, WebGL2 context loss/recovery, "
                "post-recovery touch, and quit. Save the NOVA_WEB console export and two viewport samples "
                "before and after rotation. Press Enter, then use assemble with a completed template."
            ),
        }, indent=2, sort_keys=True), flush=True)
        input()
    except (MobileWebError, KeyboardInterrupt, EOFError) as exc:
        print(f"session aborted: {exc}", file=sys.stderr)
        return 1
    finally:
        srv.close()

    try:
        responses = srv.responses
        rejected = srv.rejected_requests
        observed_uas = srv.observed_user_agents
        capture_record = build_http_capture(
            matrix_info,
            args.package_key,
            device,
            responses,
            server_closed=srv.closed,
            observed_user_agents=observed_uas,
            rejected_requests=rejected,
        )
        template_record = build_session_template(
            matrix_info,
            args.package_key,
            device,
            responses,
            server_closed=srv.closed,
            observed_user_agents=observed_uas,
            browser_version=args.browser_version,
        )
        capture_sha = _write_json_new(args.out, capture_record)
        template_sha = _write_json_new(session_template_path, template_record)
    except (MobileWebError, OSError) as exc:
        print(f"failed to emit capture outputs: {exc}", file=sys.stderr)
        return 1

    print(json.dumps({
        "written": str(args.out),
        "captureSha256": capture_sha,
        "sessionTemplate": str(session_template_path),
        "sessionTemplateSha256": template_sha,
        "serverClosed": True,
        "responses": len(responses),
        "rejectedRequests": len(rejected),
    }, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
