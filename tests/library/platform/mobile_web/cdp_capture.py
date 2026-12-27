"""Pure-Python 3.11+ CDP event & NOVA_WEB console collector for LBSHIP-05.

Parses Android Chrome DevTools Protocol (CDP) Console/Runtime/Log events and
WebGL2 renderer / UA / maxTouchPoints / novaInspect telemetry (either from a
live local CDP WebSocket endpoint or from pinned offline CDP traces), binds
them strictly to a frozen LBSHIP-03 matrix.json and pinned HTTP capture
(nova.platform.mobile_web.http_capture.v1), assembles a validated
nova.platform.mobile_web.session.v1 file, and pins its SHA-256 for
verify_mobile.py.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import http.client
import json
import math
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
from typing import Any, Iterable
from urllib.parse import urlparse

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_mobile as vm

CDP_CAPTURE_SCHEMA = "nova.platform.mobile_web.cdp_capture.v1"
HTTP_CAPTURE_SCHEMA = "nova.platform.mobile_web.http_capture.v1"
SESSION_SCHEMA = "nova.platform.mobile_web.session.v1"
SESSION_PIN_SCHEMA = "nova.platform.mobile_web.session_pin.v1"

_WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
_MAX_WS_MESSAGE_BYTES = 16 * 1024 * 1024
_LOOPBACK_HOSTS = frozenset({"127.0.0.1", "localhost", "::1"})

_NOVA_WEB_RE = re.compile(r"^(?:WASM: )?NOVA_WEB (.+)$")
_FATAL_CONSOLE_RE = re.compile(
    r"GL_INVALID_|GL_OUT_OF_MEMORY|uncaught (?:error|exception)",
    re.IGNORECASE,
)
_CHROME_UA_VER_RE = re.compile(r"Chrome/([0-9]+(?:\.[0-9]+)*)", re.IGNORECASE)
_CHROME_PRODUCT_RE = re.compile(r"^(Chrome)/([0-9]+(?:\.[0-9]+)*)$")
_ANDROID_UA_VER_RE = re.compile(r"Android\s+([0-9]+(?:\.[0-9]+)*)", re.IGNORECASE)

# JavaScript expression evaluated via CDP Runtime.evaluate(returnByValue=True)
# to gather physical device browser/WebGL2 telemetry and novaInspect visibility.
TELEMETRY_EXPRESSION = r"""(() => {
  const canvas = document.querySelector('#canvas') || document.createElement('canvas');
  const gl = canvas ? canvas.getContext('webgl2') : null;
  const dbg = gl ? gl.getExtension('WEBGL_debug_renderer_info') : null;
  const unmaskedVendor = (gl && dbg) ? gl.getParameter(dbg.UNMASKED_VENDOR_WEBGL) : null;
  const unmaskedRenderer = (gl && dbg) ? gl.getParameter(dbg.UNMASKED_RENDERER_WEBGL) : null;
  return {
    __novaTelemetry: true,
    userAgent: navigator.userAgent,
    platform: navigator.platform,
    maxTouchPoints: navigator.maxTouchPoints,
    webdriver: Boolean(navigator.webdriver),
    emulated: Boolean(navigator.webdriver),
    webglVendor: unmaskedVendor || (gl ? gl.getParameter(gl.VENDOR) : null),
    webglRenderer: unmaskedRenderer || (gl ? gl.getParameter(gl.RENDERER) : null),
    webglVersion: gl ? gl.getParameter(gl.VERSION) : null,
    novaInspectPresent: ('novaInspect' in globalThis) && (typeof globalThis.novaInspect === 'function'),
  };
})()"""

# JavaScript expression evaluated after the NOVA_WEB "stopped" event to confirm
# development novaInspect returns null after runtime teardown.
POST_STOP_INSPECT_EXPRESSION = r"""(() => {
  const present = ('novaInspect' in globalThis) && (typeof globalThis.novaInspect === 'function');
  return {
    __novaPostStop: true,
    novaInspectPresentAfterStop: present,
    novaInspectAfterStop: present ? globalThis.novaInspect() : null,
  };
})()"""


class CdpCaptureError(vm.MobileWebError):
    """Raised when CDP capture, parsing, telemetry, or session assembly fails."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise CdpCaptureError(message)


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_finite_number(value: object) -> bool:
    return type(value) in (int, float) and math.isfinite(value)


def _is_str(value: object) -> bool:
    return type(value) is str


def _is_digest(value: object) -> bool:
    return vm._is_digest(value)


def pin_bytes(data: bytes) -> str:
    """Return the lowercase SHA-256 hex digest of raw bytes."""
    return hashlib.sha256(data).hexdigest()


def pin_file(path: Path) -> str:
    """Verify path is a plain regular file and return its SHA-256 hex digest."""
    vm._check_plain(path)
    _require(path.is_file(), f"missing regular file: {path}")
    return pin_bytes(path.read_bytes())


def _loads_strict_json(raw: str | bytes, source: str) -> Any:
    """Decode UTF-8 JSON while rejecting duplicate keys and NaN/Infinity constants."""
    text = raw.decode("utf-8") if isinstance(raw, (bytes, bytearray)) else raw

    def unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for k, v in pairs:
            if k in obj:
                raise CdpCaptureError(f"duplicate JSON key {k!r} in {source}")
            obj[k] = v
        return obj

    def reject_constant(token: str) -> Any:
        raise CdpCaptureError(f"non-standard JSON constant {token!r} in {source}")

    try:
        return json.loads(
            text,
            object_pairs_hook=unique_pairs,
            parse_constant=reject_constant,
        )
    except CdpCaptureError:
        raise
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise CdpCaptureError(f"invalid JSON in {source}: {exc}") from exc


def _read_pinned_bytes(path: Path, pin: str) -> bytes:
    _require(_is_digest(pin), f"invalid sha256 pin for {path}")
    vm._check_plain(path)
    _require(path.is_file(), f"missing regular file: {path}")
    raw = path.read_bytes()
    actual = pin_bytes(raw)
    _require(actual == pin, f"digest mismatch for {path}: expected {pin}, got {actual}")
    return raw


def load_pinned_json(path: Path, pin: str) -> Any:
    """Read, SHA-256-verify, and strictly parse a pinned JSON file."""
    raw = _read_pinned_bytes(path, pin)
    return _loads_strict_json(raw, str(path))


def load_pinned_http_capture(path: Path, pin: str) -> dict[str, Any]:
    """Load and validate a pinned nova.platform.mobile_web.http_capture.v1 file."""
    data = load_pinned_json(path, pin)
    _require(isinstance(data, dict), f"expected JSON object in {path}")
    _require(
        data.get("schema") == HTTP_CAPTURE_SCHEMA,
        f"unexpected HTTP capture schema: {data.get('schema')!r}",
    )
    _require(_is_digest(data.get("matrixPin")), "http capture missing valid matrixPin")
    pkg_key = data.get("packageKey")
    _require(
        _is_str(pkg_key) and pkg_key in vm.REQUIRED_PACKAGES,
        f"http capture has invalid packageKey: {pkg_key!r}",
    )
    _require(_is_digest(data.get("receiptPin")), "http capture missing valid receiptPin")
    _require(_is_digest(data.get("buildId")), "http capture missing valid buildId")
    _require(
        _is_bool(data.get("serverClosed")) and data["serverClosed"] is True,
        "http capture must confirm serverClosed=true",
    )
    device = data.get("device")
    _require(isinstance(device, dict), "http capture missing device object")
    responses = data.get("httpResponses")
    _require(
        isinstance(responses, list) and len(responses) > 0,
        "http capture missing non-empty httpResponses",
    )
    return data


def load_pinned_cdp_messages(path: Path, pin: str) -> list[dict[str, Any]]:
    """Load a pinned CDP message stream from a JSON array, envelope dict, or NDJSON file."""
    raw = _read_pinned_bytes(path, pin)
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CdpCaptureError(f"invalid UTF-8 in CDP log {path}: {exc}") from exc

    stripped = text.strip()
    _require(bool(stripped), f"empty CDP log: {path}")

    # First try parsing as a single JSON document (array or envelope object).
    try:
        parsed = _loads_strict_json(stripped, str(path))
    except CdpCaptureError as single_err:
        # Fall back to NDJSON only if multiple lines exist; otherwise re-raise.
        lines = [line.strip() for line in stripped.splitlines() if line.strip()]
        if len(lines) <= 1:
            raise single_err
        messages: list[dict[str, Any]] = []
        for idx, line in enumerate(lines, start=1):
            item = _loads_strict_json(line, f"{path}:{idx}")
            _require(isinstance(item, dict), f"CDP NDJSON line {idx} must be a JSON object")
            messages.append(item)
        return messages

    if isinstance(parsed, list):
        _require(len(parsed) > 0, f"CDP log message list is empty: {path}")
        for idx, item in enumerate(parsed):
            _require(isinstance(item, dict), f"CDP message[{idx}] must be a JSON object")
        return parsed

    if isinstance(parsed, dict):
        if "messages" in parsed:
            msgs = parsed["messages"]
            _require(isinstance(msgs, list) and len(msgs) > 0, f"CDP envelope missing messages in {path}")
            for idx, item in enumerate(msgs):
                _require(isinstance(item, dict), f"CDP envelope messages[{idx}] must be a JSON object")
            return msgs
        return [parsed]

    raise CdpCaptureError(f"unsupported CDP log root type in {path}")


def parse_nova_web_line(text: str) -> dict[str, Any] | None:
    """Parse one console text line for a structured NOVA_WEB JSON event.

    Returns the parsed event dict, or None if the line does not carry the
    NOVA_WEB prefix. Raises CdpCaptureError if a NOVA_WEB line is malformed.
    """
    _require(_is_str(text), "console text must be a string")
    cleaned = text.rstrip("\r\n")
    match = _NOVA_WEB_RE.match(cleaned)
    if match is None:
        return None
    payload_text = match.group(1)
    row = _loads_strict_json(payload_text, "NOVA_WEB console event")
    _require(isinstance(row, dict), "NOVA_WEB payload must be a JSON object")
    event_name = row.get("event")
    _require(_is_str(event_name) and bool(event_name.strip()), "NOVA_WEB event missing event name")
    now_ms = row.get("nowMs")
    _require(_is_finite_number(now_ms) and now_ms >= 0, f"NOVA_WEB {event_name} invalid nowMs: {now_ms!r}")
    frame = row.get("frame")
    _require(_is_int(frame) and frame >= 0, f"NOVA_WEB {event_name} invalid frame: {frame!r}")
    return row


def _format_remote_object(arg: object) -> str:
    if not isinstance(arg, dict):
        raise CdpCaptureError(f"CDP Runtime.consoleAPICalled arg must be an object, got {type(arg).__name__}")
    if "value" in arg:
        val = arg["value"]
        if val is None:
            return "null"
        if _is_bool(val):
            return "true" if val else "false"
        if _is_str(val):
            return val
        if _is_finite_number(val):
            return str(val)
        return json.dumps(val, sort_keys=True, separators=(",", ":"))
    if _is_str(arg.get("unserializableValue")):
        return arg["unserializableValue"]
    if _is_str(arg.get("description")):
        return arg["description"]
    return str(arg.get("type", ""))


def _extract_console_api_text(params: dict[str, Any]) -> str:
    args = params.get("args")
    _require(isinstance(args, list), "Runtime.consoleAPICalled missing args list")
    parts = [_format_remote_object(arg) for arg in args]
    return " ".join(parts)


class CdpEventCollector:
    """Stateful collector for CDP Console/Runtime/Log events and telemetry responses."""

    def __init__(self) -> None:
        self.events: list[dict[str, Any]] = []
        self.console_logs: list[dict[str, Any]] = []
        self.errors: list[str] = []
        self.telemetry: dict[str, Any] = {}
        self.browser_version_info: dict[str, Any] = {}
        self.observation: dict[str, Any] = {}
        self._last_now_ms: float | None = None
        self._last_frame: int | None = None
        self._last_domain_event: tuple[str, str] | None = None

    def _record_console_line(self, domain: str, level: str, text: str) -> dict[str, Any] | None:
        cleaned = text.rstrip("\r\n")
        self.console_logs.append({"domain": domain, "level": level, "text": cleaned})

        if level in ("error", "assert"):
            self.errors.append(f"{domain} {level}: {cleaned}")
        elif _FATAL_CONSOLE_RE.search(cleaned):
            self.errors.append(f"fatal browser diagnostic in {domain}: {cleaned}")

        parsed = parse_nova_web_line(cleaned)
        if parsed is None:
            return None

        # Avoid double-counting when both Runtime.enable and Console.enable echo
        # the exact same console-api line across the two domains, while never
        # suppressing genuine duplicate events within the same domain.
        if self._last_domain_event is not None:
            prev_domain, prev_text = self._last_domain_event
            if prev_domain != domain and prev_text == cleaned:
                self._last_domain_event = None
                return None

        self._last_domain_event = (domain, cleaned)

        now_ms = float(parsed["nowMs"])
        frame = parsed["frame"]
        if self._last_now_ms is not None and now_ms + 0.001 < self._last_now_ms:
            raise CdpCaptureError(
                f"non-monotonic NOVA_WEB nowMs on {parsed['event']}: {now_ms} < {self._last_now_ms}"
            )
        if self._last_frame is not None and frame < self._last_frame:
            raise CdpCaptureError(
                f"regressing NOVA_WEB frame on {parsed['event']}: {frame} < {self._last_frame}"
            )
        self._last_now_ms = now_ms
        self._last_frame = frame

        if parsed["event"] == "error":
            self.errors.append(f"NOVA_WEB error event: {parsed.get('message')!r}")

        self.events.append(parsed)
        return parsed

    def _ingest_telemetry_payload(self, payload: dict[str, Any]) -> None:
        if payload.get("__novaPostStop") is True or "novaInspectAfterStop" in payload:
            if "novaInspectAfterStop" in payload:
                self.observation["novaInspectAfterStop"] = payload["novaInspectAfterStop"]
            if "novaInspectPresentAfterStop" in payload:
                _require(
                    _is_bool(payload["novaInspectPresentAfterStop"]),
                    "novaInspectPresentAfterStop must be boolean",
                )
                self.observation["novaInspectPresentAfterStop"] = payload["novaInspectPresentAfterStop"]
        if payload.get("__novaTelemetry") is True or any(
            k in payload for k in ("userAgent", "webglRenderer", "webglVendor", "maxTouchPoints", "platform")
        ):
            for key in (
                "userAgent",
                "platform",
                "maxTouchPoints",
                "webglVendor",
                "webglRenderer",
                "webglVersion",
                "webdriver",
                "emulated",
                "deviceModel",
                "deviceId",
                "osVersion",
                "browserVersion",
            ):
                if key in payload and payload[key] is not None:
                    self.telemetry[key] = payload[key]
            if "novaInspectPresent" in payload:
                _require(
                    _is_bool(payload["novaInspectPresent"]),
                    "telemetry.novaInspectPresent must be boolean",
                )
                self.observation["novaInspectPresent"] = payload["novaInspectPresent"]

    def _ingest_cdp_result(self, result: dict[str, Any]) -> None:
        # Browser.getVersion response shape
        if _is_str(result.get("product")) and ("protocolVersion" in result or _is_str(result.get("userAgent"))):
            self.browser_version_info.update(result)
            return
        # HTTP /json/version response shape (capitalized/hyphenated keys)
        if _is_str(result.get("Browser")) and ("Protocol-Version" in result or _is_str(result.get("User-Agent"))):
            normalized = dict(result)
            normalized["product"] = result["Browser"]
            if _is_str(result.get("User-Agent")):
                normalized["userAgent"] = result["User-Agent"]
            if _is_str(result.get("Protocol-Version")):
                normalized["protocolVersion"] = result["Protocol-Version"]
            self.browser_version_info.update(normalized)
            return

        # Runtime.evaluate response shape
        if "exceptionDetails" in result and result["exceptionDetails"] is not None:
            details = result["exceptionDetails"]
            desc = details.get("text", "Runtime.evaluate exception") if isinstance(details, dict) else str(details)
            self.errors.append(f"Runtime.evaluate exception: {desc}")
            return

        remote = result.get("result")
        if not isinstance(remote, dict):
            return
        val = remote.get("value")
        if isinstance(val, dict):
            self._ingest_telemetry_payload(val)
        elif _is_str(val):
            stripped = val.strip()
            if stripped.startswith("{") and stripped.endswith("}"):
                decoded = _loads_strict_json(stripped, "Runtime.evaluate string JSON")
                if isinstance(decoded, dict):
                    self._ingest_telemetry_payload(decoded)

    def feed(self, message: dict[str, Any]) -> dict[str, Any] | None:
        """Process one decoded CDP JSON-RPC message (event or command response).

        Returns the parsed NOVA_WEB event dict if this message produced one,
        otherwise None.
        """
        _require(isinstance(message, dict), "CDP message must be a JSON object")

        if "error" in message and message["error"] is not None:
            err = message["error"]
            detail = err.get("message", str(err)) if isinstance(err, dict) else str(err)
            self.errors.append(f"CDP protocol error: {detail}")
            return None

        method = message.get("method")
        if method is None:
            result = message.get("result")
            if isinstance(result, dict):
                self._ingest_cdp_result(result)
            return None

        _require(_is_str(method) and bool(method), f"invalid CDP method: {method!r}")
        params = message.get("params")
        if params is None:
            params = {}
        _require(isinstance(params, dict), f"CDP params for {method} must be an object")

        if method == "Runtime.consoleAPICalled":
            call_type = params.get("type", "log")
            _require(_is_str(call_type), "Runtime.consoleAPICalled type must be a string")
            text = _extract_console_api_text(params)
            return self._record_console_line("Runtime.consoleAPICalled", call_type, text)

        if method == "Console.messageAdded":
            msg = params.get("message")
            _require(isinstance(msg, dict), "Console.messageAdded missing message object")
            level = msg.get("level", "log")
            text = msg.get("text", "")
            _require(_is_str(level) and _is_str(text), "Console.messageAdded invalid level/text")
            return self._record_console_line("Console.messageAdded", level, text)

        if method == "Runtime.exceptionThrown":
            details = params.get("exceptionDetails")
            desc = "uncaught runtime exception"
            if isinstance(details, dict):
                exc_obj = details.get("exception")
                if isinstance(exc_obj, dict) and _is_str(exc_obj.get("description")):
                    desc = exc_obj["description"]
                elif _is_str(details.get("text")):
                    desc = details["text"]
            self.errors.append(f"Runtime.exceptionThrown: {desc}")
            return None

        if method == "Log.entryAdded":
            entry = params.get("entry")
            _require(isinstance(entry, dict), "Log.entryAdded missing entry object")
            level = entry.get("level", "info")
            text = entry.get("text", "")
            _require(_is_str(level) and _is_str(text), "Log.entryAdded invalid level/text")
            if level == "error" or _FATAL_CONSOLE_RE.search(text):
                self.errors.append(f"Log.entryAdded ({level}): {text}")
            return None

        if method in ("Inspector.targetCrashed", "Target.targetCrashed"):
            self.errors.append(f"browser target crashed: {method}")
            return None

        return None

    def feed_all(self, messages: Iterable[dict[str, Any]]) -> list[dict[str, Any]]:
        """Process an iterable of CDP messages and return all collected NOVA_WEB events."""
        for message in messages:
            self.feed(message)
        return list(self.events)

    def has_stopped(self) -> bool:
        """Return True once a NOVA_WEB stopped event has been observed."""
        return any(evt.get("event") == "stopped" for evt in self.events)


def _derive_browser_version(
    telemetry: dict[str, Any],
    browser_version_info: dict[str, Any],
    user_agent: str,
    target: str,
) -> str:
    explicit = telemetry.get("browserVersion")
    ua_match = _CHROME_UA_VER_RE.search(user_agent)

    cdp_ua = browser_version_info.get("userAgent")
    if cdp_ua is not None:
        _require(_is_str(cdp_ua) and bool(cdp_ua.strip()), "invalid CDP Browser.getVersion userAgent")
        cdp_ua_low = cdp_ua.casefold()
        _require(
            "headless" not in cdp_ua_low,
            f"headless browser detected in CDP Browser.getVersion userAgent: {cdp_ua!r}",
        )
        for bad in vm._DESKTOP_UA_TOKENS:
            _require(
                bad not in cdp_ua_low,
                f"desktop or headless browser detected in CDP Browser.getVersion userAgent ({bad}): {cdp_ua!r}",
            )

    product = browser_version_info.get("product")
    if product is not None:
        _require(_is_str(product) and bool(product.strip()), "invalid CDP Browser.getVersion product")
        if target == "android-chrome":
            prod_match = _CHROME_PRODUCT_RE.fullmatch(product.strip())
            _require(
                prod_match is not None,
                f"CDP Browser.getVersion product must be Chrome/<ver>, got: {product!r}",
            )
            prod_ver = prod_match.group(2)
            _require(
                ua_match is not None,
                f"android-chrome userAgent missing Chrome/<version>: {user_agent!r}",
            )
            prod_major = prod_ver.split(".", 1)[0]
            ua_major = ua_match.group(1).split(".", 1)[0]
            _require(
                prod_major == ua_major,
                f"CDP Chrome version ({prod_ver}) mismatches userAgent ({ua_match.group(1)}) - possible UA spoof",
            )
            if _is_str(explicit) and explicit.strip():
                _require(
                    prod_major in explicit,
                    f"explicit browserVersion ({explicit!r}) mismatches CDP product ({product!r})",
                )
                return explicit.strip()
            return f"Chrome {prod_ver}"

    if _is_str(explicit) and explicit.strip():
        return explicit.strip()

    if target == "android-chrome" and ua_match is not None:
        return f"Chrome {ua_match.group(1)}"

    raise CdpCaptureError("unable to determine browserVersion from telemetry, CDP product, or userAgent")


def _build_environment(
    target: str,
    http_device: dict[str, Any],
    telemetry: dict[str, Any],
    browser_version_info: dict[str, Any],
) -> dict[str, Any]:
    _require(target in vm.REQUIRED_TARGETS, f"unsupported mobile target: {target!r}")
    _require(isinstance(telemetry, dict) and bool(telemetry), "missing browser/WebGL telemetry")

    webdriver = telemetry.get("webdriver")
    if webdriver is not None:
        _require(_is_bool(webdriver), "telemetry.webdriver must be boolean")
        _require(webdriver is False, "automated/webdriver browser session rejected (navigator.webdriver=true)")

    emulated = telemetry.get("emulated", False)
    _require(_is_bool(emulated), "telemetry.emulated must be boolean")
    _require(emulated is False, "emulated mobile environment rejected")

    webgl_ver = telemetry.get("webglVersion")
    if webgl_ver is not None:
        _require(
            _is_str(webgl_ver) and webgl_ver.startswith("WebGL 2.0"),
            f"NovaEngine Web requires WebGL 2.0 context, got: {webgl_ver!r}",
        )

    user_agent = telemetry.get("userAgent")
    _require(_is_str(user_agent) and bool(user_agent.strip()), "telemetry missing userAgent")

    platform = telemetry.get("platform")
    _require(_is_str(platform) and bool(platform.strip()), "telemetry missing platform")

    touch_points = telemetry.get("maxTouchPoints")
    _require(_is_int(touch_points) and touch_points >= 1, f"invalid telemetry maxTouchPoints: {touch_points!r}")

    webgl_vendor = telemetry.get("webglVendor")
    webgl_renderer = telemetry.get("webglRenderer")
    _require(_is_str(webgl_vendor) and bool(webgl_vendor.strip()), "telemetry missing webglVendor")
    _require(_is_str(webgl_renderer) and bool(webgl_renderer.strip()), "telemetry missing webglRenderer")

    device_model = http_device.get("deviceModel") or telemetry.get("deviceModel")
    _require(_is_str(device_model) and bool(device_model.strip()), "missing physical deviceModel")

    device_id = http_device.get("deviceId") or telemetry.get("deviceId")
    if target == "android-chrome":
        _require(_is_str(device_id) and bool(device_id.strip()), "missing physical Android deviceId")

    os_version = http_device.get("osVersion") or telemetry.get("osVersion")
    if not (_is_str(os_version) and os_version.strip()):
        ua_os = _ANDROID_UA_VER_RE.search(user_agent)
        if target == "android-chrome" and ua_os is not None:
            os_version = f"Android {ua_os.group(1)}"
    _require(_is_str(os_version) and bool(os_version.strip()), "missing osVersion")

    browser_version = _derive_browser_version(telemetry, browser_version_info, user_agent, target)

    env: dict[str, Any] = {
        "emulated": False,
        "userAgent": user_agent,
        "platform": platform,
        "maxTouchPoints": touch_points,
        "deviceModel": device_model,
        "osVersion": os_version,
        "browserVersion": browser_version,
        "webglVendor": webgl_vendor,
        "webglRenderer": webgl_renderer,
    }
    if _is_str(device_id) and device_id.strip():
        env["deviceId"] = device_id

    # Validate immediately against verify_mobile's strict device rules.
    vm._verify_device_environment(target, env)
    return env


def _build_observation(profile: str, collector_obs: dict[str, Any], telemetry: dict[str, Any]) -> dict[str, Any]:
    merged: dict[str, Any] = {}
    if "novaInspectPresent" in telemetry:
        merged["novaInspectPresent"] = telemetry["novaInspectPresent"]
    if "novaInspectAfterStop" in telemetry:
        merged["novaInspectAfterStop"] = telemetry["novaInspectAfterStop"]
    merged.update(collector_obs)

    _require(
        "novaInspectPresent" in merged and _is_bool(merged["novaInspectPresent"]),
        "missing boolean observation.novaInspectPresent from telemetry/CDP",
    )
    after_stop = merged.get("novaInspectAfterStop")
    if profile == "development":
        _require(
            "novaInspectAfterStop" in merged and after_stop is None,
            "development session must verify novaInspectAfterStop is null after stop",
        )
    else:
        _require(
            after_stop is None,
            "shipping session must not return non-null novaInspectAfterStop",
        )

    return {
        "novaInspectPresent": merged["novaInspectPresent"],
        "novaInspectAfterStop": after_stop,
    }


def assemble_session(
    matrix_info: dict[str, Any],
    http_capture: dict[str, Any],
    collector: CdpEventCollector,
    *,
    telemetry_override: dict[str, Any] | None = None,
    observation_override: dict[str, Any] | None = None,
    browser_target: str = "android-chrome",
    expected_package_key: str | None = None,
) -> dict[str, Any]:
    """Assemble and strictly validate a nova.platform.mobile_web.session.v1 object."""
    _require(not collector.errors, f"CDP capture recorded browser/runtime errors: {'; '.join(collector.errors)}")

    pkg_key = http_capture.get("packageKey")
    if expected_package_key is not None:
        _require(
            pkg_key == expected_package_key,
            f"http capture packageKey ({pkg_key!r}) != expected ({expected_package_key!r})",
        )
    _require(pkg_key in matrix_info["builds"], f"unknown packageKey: {pkg_key!r}")
    build = matrix_info["builds"][pkg_key]

    _require(
        http_capture.get("matrixPin") == matrix_info["matrixPin"],
        "http capture matrixPin does not match frozen LBSHIP-03 matrix",
    )
    _require(
        http_capture.get("receiptPin") == build["receipt"],
        f"{pkg_key}: http capture receiptPin does not match frozen LBSHIP-03 receipt",
    )
    _require(
        http_capture.get("buildId") == build["buildId"],
        f"{pkg_key}: http capture buildId does not match frozen LBSHIP-03 buildId",
    )
    _require(
        _is_bool(http_capture.get("serverClosed")) and http_capture["serverClosed"] is True,
        "http capture serverClosed must be true",
    )

    merged_telemetry = dict(collector.telemetry)
    if telemetry_override is not None:
        _require(isinstance(telemetry_override, dict), "telemetry_override must be an object")
        merged_telemetry.update(telemetry_override)

    merged_obs = dict(collector.observation)
    if observation_override is not None:
        _require(isinstance(observation_override, dict), "observation_override must be an object")
        merged_obs.update(observation_override)

    environment = _build_environment(
        browser_target,
        http_capture.get("device", {}),
        merged_telemetry,
        collector.browser_version_info,
    )
    observation = _build_observation(build["profile"], merged_obs, merged_telemetry)

    # Cross-check HTTP responses and NOVA_WEB events against verify_mobile before returning.
    vm._verify_http_responses(http_capture["httpResponses"], build["files"], build["profile"])
    vm._verify_events(collector.events, build, observation)

    return {
        "schema": SESSION_SCHEMA,
        "matrixPin": matrix_info["matrixPin"],
        "browserTarget": browser_target,
        "packageKey": pkg_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "serverClosed": True,
        "environment": environment,
        "httpResponses": http_capture["httpResponses"],
        "events": list(collector.events),
        "observation": observation,
    }


def write_pinned_session(
    session: dict[str, Any],
    out_path: Path,
    matrix_info: dict[str, Any],
    *,
    pin_out: Path | None = None,
) -> dict[str, Any]:
    """Write a deterministic session.json, SHA-256-pin it, and re-verify via verify_mobile."""
    _require(not os.path.lexists(out_path), f"refusing to overwrite existing session output: {out_path}")
    out_path = out_path.resolve()
    _require(not os.path.lexists(out_path), f"refusing to overwrite existing session output: {out_path}")
    if pin_out is not None:
        _require(not os.path.lexists(pin_out), f"refusing to overwrite existing pin output: {pin_out}")
        pin_out = pin_out.resolve()
        _require(not os.path.lexists(pin_out), f"refusing to overwrite existing pin output: {pin_out}")

    raw_bytes = (json.dumps(session, indent=2, sort_keys=True) + "\n").encode("utf-8")
    session_pin = pin_bytes(raw_bytes)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "xb") as fh:
        fh.write(raw_bytes)

    verdict = vm.verify_session(matrix_info, out_path, session_pin)
    summary = {
        "schema": SESSION_PIN_SCHEMA,
        "status": "OK",
        "sessionPath": str(out_path),
        "sessionPin": session_pin,
        "sessionArg": f"{out_path}={session_pin}",
        "verdict": verdict,
    }
    if pin_out is not None:
        pin_out.parent.mkdir(parents=True, exist_ok=True)
        pin_bytes_out = (json.dumps(summary, indent=2, sort_keys=True) + "\n").encode("utf-8")
        with open(pin_out, "xb") as fh:
            fh.write(pin_bytes_out)
    return summary


# ---------------------------------------------------------------------------
# Pure-Python RFC 6455 WebSocket client & CDP JSON-RPC transport (stdlib only)
# ---------------------------------------------------------------------------


def _validate_loopback_host(host: str, allow_remote: bool) -> None:
    _require(bool(host), "missing CDP host")
    if not allow_remote:
        _require(
            host.casefold() in _LOOPBACK_HOSTS,
            f"refusing non-loopback CDP host without allow_remote=True: {host!r}",
        )


def fetch_cdp_json(host: str, port: int, endpoint: str, *, timeout: float = 5.0, allow_remote: bool = False) -> Any:
    """Query a Chrome DevTools HTTP JSON endpoint (e.g. /json/version or /json/list)."""
    _validate_loopback_host(host, allow_remote)
    _require(_is_int(port) and 1 <= port <= 65535, f"invalid CDP port: {port!r}")
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        conn.request("GET", endpoint, headers={"Host": f"{host}:{port}"})
        resp = conn.getresponse()
        body = resp.read()
        _require(resp.status == 200, f"CDP HTTP {endpoint} returned status {resp.status}")
        return _loads_strict_json(body, f"http://{host}:{port}{endpoint}")
    except (OSError, http.client.HTTPException) as exc:
        raise CdpCaptureError(f"CDP HTTP request to {host}:{port}{endpoint} failed: {exc}") from exc
    finally:
        conn.close()


def discover_cdp_page_target(
    host: str,
    port: int,
    *,
    url_substring: str | None = None,
    timeout: float = 5.0,
    allow_remote: bool = False,
) -> dict[str, Any]:
    """Find an inspectable Chrome page target with a webSocketDebuggerUrl."""
    targets = fetch_cdp_json(host, port, "/json/list", timeout=timeout, allow_remote=allow_remote)
    _require(isinstance(targets, list), "CDP /json/list did not return a JSON array")
    pages = [
        t for t in targets
        if isinstance(t, dict)
        and t.get("type") == "page"
        and _is_str(t.get("webSocketDebuggerUrl"))
        and bool(t["webSocketDebuggerUrl"])
    ]
    if url_substring is not None:
        pages = [t for t in pages if _is_str(t.get("url")) and url_substring in t["url"]]
    _require(len(pages) > 0, f"no matching CDP page target found on {host}:{port}")
    return pages[0]


class _SimpleWebSocketClient:
    """Minimal RFC 6455 text WebSocket client for local Chrome DevTools Protocol."""

    def __init__(self, ws_url: str, *, timeout: float = 10.0, allow_remote: bool = False) -> None:
        parsed = urlparse(ws_url)
        _require(parsed.scheme == "ws", f"unsupported WebSocket scheme (expected ws://): {ws_url!r}")
        host = parsed.hostname or ""
        _validate_loopback_host(host, allow_remote)
        port = parsed.port or 80
        _require(1 <= port <= 65535, f"invalid WebSocket port in {ws_url!r}")
        path = parsed.path or "/"
        if parsed.query:
            path = f"{path}?{parsed.query}"

        self._sock = socket.create_connection((host, port), timeout=timeout)
        self._sock.settimeout(timeout)
        self._buf = bytearray()
        self._closed = False
        try:
            self._handshake(host, port, path)
        except Exception:
            self.close()
            raise

    def _handshake(self, host: str, port: int, path: str) -> None:
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        expected_accept = base64.b64encode(
            hashlib.sha1((key + _WS_GUID).encode("ascii")).digest()
        ).decode("ascii")
        host_header = f"[{host}]:{port}" if ":" in host else f"{host}:{port}"
        request = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host_header}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n"
            f"\r\n"
        ).encode("ascii")
        self._sock.sendall(request)

        while b"\r\n\r\n" not in self._buf:
            chunk = self._sock.recv(4096)
            if not chunk:
                raise CdpCaptureError("WebSocket server closed connection during handshake")
            self._buf.extend(chunk)
            _require(len(self._buf) <= 65536, "WebSocket handshake response headers too large")

        header_end = self._buf.index(b"\r\n\r\n")
        header_bytes = bytes(self._buf[:header_end])
        del self._buf[: header_end + 4]

        lines = header_bytes.decode("iso-8859-1").split("\r\n")
        _require(len(lines) >= 1 and lines[0].startswith("HTTP/1.1 101"), f"WebSocket upgrade failed: {lines[0]!r}")
        headers: dict[str, str] = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        _require(
            headers.get("upgrade", "").lower() == "websocket",
            "WebSocket handshake missing Upgrade: websocket",
        )
        _require(
            headers.get("sec-websocket-accept") == expected_accept,
            "WebSocket handshake Sec-WebSocket-Accept mismatch",
        )

    def _read_exact(self, count: int) -> bytes:
        while len(self._buf) < count:
            chunk = self._sock.recv(max(4096, count - len(self._buf)))
            if not chunk:
                raise CdpCaptureError("unexpected EOF on WebSocket stream")
            self._buf.extend(chunk)
        out = bytes(self._buf[:count])
        del self._buf[:count]
        return out

    def _send_frame(self, opcode: int, payload: bytes) -> None:
        header = bytearray()
        header.append(0x80 | (opcode & 0x0F))
        length = len(payload)
        if length < 126:
            header.append(0x80 | length)
        elif length <= 0xFFFF:
            header.append(0x80 | 126)
            header.extend(struct.pack("!H", length))
        else:
            header.append(0x80 | 127)
            header.extend(struct.pack("!Q", length))
        mask = os.urandom(4)
        header.extend(mask)
        masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        self._sock.sendall(bytes(header) + masked)

    def send_text(self, text: str) -> None:
        _require(not self._closed, "cannot send on closed WebSocket")
        self._send_frame(0x1, text.encode("utf-8"))

    def recv_text(self, timeout: float | None = None) -> str | None:
        """Receive one complete UTF-8 text message, or None on socket timeout."""
        _require(not self._closed, "WebSocket already closed")
        prev_timeout = self._sock.gettimeout()
        if timeout is not None:
            self._sock.settimeout(timeout)
        fragments: list[bytes] = []
        total_len = 0
        try:
            while True:
                try:
                    head = self._read_exact(2)
                except socket.timeout:
                    if fragments:
                        raise CdpCaptureError("timed out mid-fragment on WebSocket message")
                    return None
                b0, b1 = head[0], head[1]
                fin = bool(b0 & 0x80)
                rsv = b0 & 0x70
                opcode = b0 & 0x0F
                masked = bool(b1 & 0x80)
                length = b1 & 0x7F
                _require(rsv == 0, f"unexpected WebSocket RSV bits: {rsv}")
                _require(not masked, "RFC 6455 violation: server sent masked WebSocket frame")
                if length == 126:
                    length = struct.unpack("!H", self._read_exact(2))[0]
                elif length == 127:
                    length = struct.unpack("!Q", self._read_exact(8))[0]
                _require(length <= _MAX_WS_MESSAGE_BYTES, f"WebSocket frame exceeds limit: {length}")
                payload = self._read_exact(length) if length else b""

                if opcode == 0x8:  # Close
                    self._closed = True
                    raise CdpCaptureError("CDP WebSocket closed by remote peer")
                if opcode == 0x9:  # Ping
                    self._send_frame(0xA, payload)
                    continue
                if opcode == 0xA:  # Pong
                    continue
                if opcode == 0x1:  # Text
                    _require(not fragments, "unexpected WebSocket text frame during fragmented message")
                    total_len += len(payload)
                    _require(total_len <= _MAX_WS_MESSAGE_BYTES, "WebSocket message exceeds size limit")
                    fragments.append(payload)
                    if fin:
                        return b"".join(fragments).decode("utf-8")
                elif opcode == 0x0:  # Continuation
                    _require(bool(fragments), "unexpected WebSocket continuation frame")
                    total_len += len(payload)
                    _require(total_len <= _MAX_WS_MESSAGE_BYTES, "WebSocket message exceeds size limit")
                    fragments.append(payload)
                    if fin:
                        return b"".join(fragments).decode("utf-8")
                else:
                    raise CdpCaptureError(f"unsupported WebSocket opcode: {opcode}")
        finally:
            if timeout is not None:
                self._sock.settimeout(prev_timeout)

    def close(self) -> None:
        if not self._closed:
            try:
                self._send_frame(0x8, b"")
            except OSError:
                pass
            self._closed = True
        try:
            self._sock.close()
        except OSError:
            pass


class CdpSessionClient:
    """Synchronous pure-Python CDP JSON-RPC client over RFC 6455 WebSocket."""

    def __init__(self, ws_url: str, *, timeout: float = 10.0, allow_remote: bool = False) -> None:
        self._ws = _SimpleWebSocketClient(ws_url, timeout=timeout, allow_remote=allow_remote)
        self._next_id = 0
        self._pending_events: list[dict[str, Any]] = []
        self.raw_messages: list[dict[str, Any]] = []

    def __enter__(self) -> CdpSessionClient:
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def close(self) -> None:
        self._ws.close()

    def _recv_json(self, timeout: float) -> dict[str, Any] | None:
        text = self._ws.recv_text(timeout=timeout)
        if text is None:
            return None
        msg = _loads_strict_json(text, "CDP WebSocket frame")
        _require(isinstance(msg, dict), "CDP WebSocket message must be a JSON object")
        self.raw_messages.append(msg)
        return msg

    def send_command(
        self,
        method: str,
        params: dict[str, Any] | None = None,
        *,
        timeout: float = 10.0,
    ) -> dict[str, Any]:
        """Send a CDP command and wait for its matching response, buffering interleaved events."""
        self._next_id += 1
        cmd_id = self._next_id
        payload: dict[str, Any] = {"id": cmd_id, "method": method}
        if params is not None:
            payload["params"] = params
        self._ws.send_text(json.dumps(payload, separators=(",", ":")))

        while True:
            msg = self._recv_json(timeout=timeout)
            _require(msg is not None, f"timed out waiting for CDP response to {method} (id={cmd_id})")
            if msg.get("id") == cmd_id:
                if "error" in msg and msg["error"] is not None:
                    raise CdpCaptureError(f"CDP command {method} failed: {msg['error']}")
                res = msg.get("result", {})
                _require(isinstance(res, dict), f"CDP response result for {method} must be an object")
                return res
            self._pending_events.append(msg)

    def recv_event(self, *, timeout: float = 1.0) -> dict[str, Any] | None:
        """Return the next buffered or live CDP event message, or None on timeout."""
        if self._pending_events:
            return self._pending_events.pop(0)
        return self._recv_json(timeout=timeout)

    def evaluate_json(self, expression: str, *, timeout: float = 10.0) -> dict[str, Any]:
        """Evaluate a JS expression with returnByValue=True and return its dict result."""
        res = self.send_command(
            "Runtime.evaluate",
            {"expression": expression, "returnByValue": True, "awaitPromise": False},
            timeout=timeout,
        )
        if "exceptionDetails" in res and res["exceptionDetails"] is not None:
            raise CdpCaptureError(f"CDP Runtime.evaluate threw exception: {res['exceptionDetails']}")
        remote = res.get("result")
        _require(isinstance(remote, dict), "CDP Runtime.evaluate missing result object")
        val = remote.get("value")
        _require(isinstance(val, dict), f"expected object value from Runtime.evaluate, got {type(val).__name__}")
        return val


def capture_live_cdp(
    ws_url: str,
    *,
    timeout_seconds: float = 120.0,
    command_timeout: float = 10.0,
    enable_console_domain: bool = False,
    allow_remote: bool = False,
) -> tuple[CdpEventCollector, list[dict[str, Any]]]:
    """Attach to a live Chrome CDP page target and collect telemetry + NOVA_WEB events until stopped."""
    import time

    collector = CdpEventCollector()
    deadline = time.monotonic() + timeout_seconds

    with CdpSessionClient(ws_url, timeout=command_timeout, allow_remote=allow_remote) as client:
        client.send_command("Runtime.enable", timeout=command_timeout)
        client.send_command("Log.enable", timeout=command_timeout)
        if enable_console_domain:
            client.send_command("Console.enable", timeout=command_timeout)

        try:
            ver = client.send_command("Browser.getVersion", timeout=command_timeout)
            collector.feed({"id": 0, "result": ver})
        except CdpCaptureError:
            # Some target-level WebSockets do not expose Browser.getVersion;
            # callers can also supply /json/version separately.
            pass

        telemetry_val = client.evaluate_json(TELEMETRY_EXPRESSION, timeout=command_timeout)
        collector.feed({"id": 0, "result": {"result": {"type": "object", "value": telemetry_val}}})

        while not collector.has_stopped() and not collector.errors:
            remaining = deadline - time.monotonic()
            _require(remaining > 0, f"timed out after {timeout_seconds}s waiting for NOVA_WEB stopped event")
            ev = client.recv_event(timeout=min(0.5, remaining))
            if ev is not None:
                collector.feed(ev)

        if not collector.errors:
            post_stop = client.evaluate_json(POST_STOP_INSPECT_EXPRESSION, timeout=command_timeout)
            collector.feed({"id": 0, "result": {"result": {"type": "object", "value": post_stop}}})

        return collector, list(client.raw_messages)


def _adb_forward_cdp(adb: Path, serial: str, local_port: int, adb_port: int | None = None) -> list[str]:
    _require(bool(serial) and not serial.startswith("emulator-"), f"emulator or empty serial rejected: {serial!r}")
    base = [str(adb)]
    if adb_port is not None:
        base += ["-P", str(adb_port)]
    cmd_prefix = base + ["-s", serial]
    proc = subprocess.run(
        cmd_prefix + ["forward", f"tcp:{local_port}", "localabstract:chrome_devtools_remote"],
        capture_output=True,
        text=True,
        check=False,
    )
    _require(proc.returncode == 0, f"adb forward failed ({proc.returncode}): {proc.stderr.strip()}")
    return cmd_prefix


def _write_ndjson_exclusive(path: Path, messages: list[dict[str, Any]]) -> str:
    _require(not os.path.lexists(path), f"refusing to overwrite existing CDP log: {path}")
    path = path.resolve()
    _require(not os.path.lexists(path), f"refusing to overwrite existing CDP log: {path}")
    raw = "".join(json.dumps(m, sort_keys=True, separators=(",", ":")) + "\n" for m in messages).encode("utf-8")
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "xb") as fh:
        fh.write(raw)
    return pin_bytes(raw)


def _cmd_parse_log(args: argparse.Namespace) -> int:
    messages = load_pinned_cdp_messages(args.cdp_log, args.cdp_pin)
    collector = CdpEventCollector()
    collector.feed_all(messages)
    summary = {
        "schema": CDP_CAPTURE_SCHEMA,
        "status": "OK" if not collector.errors else "ERROR",
        "cdpPin": args.cdp_pin,
        "messageCount": len(messages),
        "eventCount": len(collector.events),
        "consoleLogCount": len(collector.console_logs),
        "hasStopped": collector.has_stopped(),
        "telemetry": collector.telemetry,
        "browserVersionInfo": collector.browser_version_info,
        "observation": collector.observation,
        "errors": collector.errors,
    }
    print(json.dumps(summary, indent=2, sort_keys=True))
    return 0 if not collector.errors else 1


def _cmd_assemble(args: argparse.Namespace) -> int:
    matrix_info = vm.load_frozen_web_matrix(args.matrix, args.matrix_pin)
    http_capture = load_pinned_http_capture(args.http_capture, args.http_pin)
    messages = load_pinned_cdp_messages(args.cdp_log, args.cdp_pin)

    telemetry_override = None
    if args.telemetry is not None:
        _require(args.telemetry_pin is not None, "--telemetry requires --telemetry-pin")
        telemetry_override = load_pinned_json(args.telemetry, args.telemetry_pin)
        _require(isinstance(telemetry_override, dict), "telemetry file must contain a JSON object")

    collector = CdpEventCollector()
    collector.feed_all(messages)

    session = assemble_session(
        matrix_info,
        http_capture,
        collector,
        telemetry_override=telemetry_override,
        browser_target=args.browser_target,
        expected_package_key=args.package_key,
    )
    result = write_pinned_session(session, args.out, matrix_info, pin_out=args.pin_out)
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


def _cmd_capture(args: argparse.Namespace) -> int:
    assemble_requested = args.out is not None
    if assemble_requested:
        _require(
            args.matrix is not None and args.matrix_pin is not None
            and args.http_capture is not None and args.http_pin is not None,
            "--out requires --matrix, --matrix-pin, --http-capture, and --http-pin",
        )
    else:
        _require(args.raw_cdp_out is not None, "specify --out (full assembly) and/or --raw-cdp-out")

    adb_prefix: list[str] | None = None
    forwarded_port: int | None = None
    try:
        if args.adb is not None:
            _require(args.serial is not None, "--adb requires --serial")
            _require(args.cdp_port is not None, "--adb requires --cdp-port")
            adb_prefix = _adb_forward_cdp(args.adb.resolve(), args.serial, args.cdp_port, args.adb_port)
            forwarded_port = args.cdp_port

        ws_url = args.ws_url
        version_info: dict[str, Any] | None = None
        if ws_url is None:
            _require(args.cdp_port is not None, "specify either --ws-url or --cdp-port")
            try:
                ver = fetch_cdp_json(args.cdp_host, args.cdp_port, "/json/version")
                if isinstance(ver, dict):
                    version_info = ver
            except CdpCaptureError:
                version_info = None
            target = discover_cdp_page_target(
                args.cdp_host,
                args.cdp_port,
                url_substring=args.url_match,
            )
            ws_url = target["webSocketDebuggerUrl"]

        collector, raw_messages = capture_live_cdp(
            ws_url,
            timeout_seconds=args.timeout,
            enable_console_domain=args.enable_console,
        )
        if version_info is not None and not collector.browser_version_info:
            collector.feed({"id": 0, "result": version_info})
            raw_messages.insert(0, {"id": 0, "result": version_info})
    finally:
        if adb_prefix is not None and forwarded_port is not None:
            subprocess.run(
                adb_prefix + ["forward", "--remove", f"tcp:{forwarded_port}"],
                capture_output=True,
                text=True,
                check=False,
            )

    raw_pin = None
    if args.raw_cdp_out is not None:
        raw_pin = _write_ndjson_exclusive(args.raw_cdp_out, raw_messages)

    if assemble_requested:
        matrix_info = vm.load_frozen_web_matrix(args.matrix, args.matrix_pin)
        http_capture = load_pinned_http_capture(args.http_capture, args.http_pin)
        session = assemble_session(
            matrix_info,
            http_capture,
            collector,
            browser_target=args.browser_target,
            expected_package_key=args.package_key,
        )
        result = write_pinned_session(session, args.out, matrix_info, pin_out=args.pin_out)
        if raw_pin is not None:
            result["rawCdpPath"] = str(args.raw_cdp_out.resolve())
            result["rawCdpPin"] = raw_pin
        print(json.dumps(result, indent=2, sort_keys=True))
        return 0

    _require(not collector.errors, f"CDP capture recorded errors: {'; '.join(collector.errors)}")
    print(
        json.dumps(
            {
                "schema": CDP_CAPTURE_SCHEMA,
                "status": "OK",
                "rawCdpPath": str(args.raw_cdp_out.resolve()),
                "rawCdpPin": raw_pin,
                "eventCount": len(collector.events),
                "hasStopped": collector.has_stopped(),
            },
            indent=2,
            sort_keys=True,
        )
    )
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_parse = sub.add_parser("parse-log", help="Parse and inspect a pinned CDP trace offline")
    p_parse.add_argument("--cdp-log", type=Path, required=True)
    p_parse.add_argument("--cdp-pin", required=True)

    p_asm = sub.add_parser("assemble", help="Assemble and SHA-256-pin a validated session.json from offline captures")
    p_asm.add_argument("--matrix", type=Path, required=True)
    p_asm.add_argument("--matrix-pin", required=True)
    p_asm.add_argument("--http-capture", type=Path, required=True)
    p_asm.add_argument("--http-pin", required=True)
    p_asm.add_argument("--cdp-log", type=Path, required=True)
    p_asm.add_argument("--cdp-pin", required=True)
    p_asm.add_argument("--telemetry", type=Path)
    p_asm.add_argument("--telemetry-pin")
    p_asm.add_argument("--package-key")
    p_asm.add_argument("--browser-target", default="android-chrome")
    p_asm.add_argument("--out", type=Path, required=True)
    p_asm.add_argument("--pin-out", type=Path)

    p_cap = sub.add_parser("capture", help="Capture live CDP telemetry and NOVA_WEB events over WebSocket")
    p_cap.add_argument("--cdp-host", default="127.0.0.1")
    p_cap.add_argument("--cdp-port", type=int)
    p_cap.add_argument("--ws-url")
    p_cap.add_argument("--url-match")
    p_cap.add_argument("--adb", type=Path)
    p_cap.add_argument("--adb-port", type=int)
    p_cap.add_argument("--serial")
    p_cap.add_argument("--timeout", type=float, default=120.0)
    p_cap.add_argument("--enable-console", action="store_true")
    p_cap.add_argument("--raw-cdp-out", type=Path)
    p_cap.add_argument("--matrix", type=Path)
    p_cap.add_argument("--matrix-pin")
    p_cap.add_argument("--http-capture", type=Path)
    p_cap.add_argument("--http-pin")
    p_cap.add_argument("--package-key")
    p_cap.add_argument("--browser-target", default="android-chrome")
    p_cap.add_argument("--out", type=Path)
    p_cap.add_argument("--pin-out", type=Path)

    args = parser.parse_args(argv)
    try:
        if args.command == "parse-log":
            return _cmd_parse_log(args)
        if args.command == "assemble":
            return _cmd_assemble(args)
        return _cmd_capture(args)
    except vm.MobileWebError as exc:
        print(f"LBSHIP-05 CDP capture failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
