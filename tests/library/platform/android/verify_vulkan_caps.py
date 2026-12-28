"""Audit NOVA_VK_CAPS for the two-launch, one-recovery Android Vulkan run.

Use the complete, UID-filtered threadtime raw.log from run_device.py. This
supplements the package/device checks. It cannot authenticate the recording,
prove a physical device was used or substitute for a run on a different tier.
"""
from __future__ import annotations

import argparse
from datetime import datetime
import hashlib
import json
from pathlib import Path
import re
import sys
from typing import NamedTuple

import verify_vulkan_log as vk


# vulkan_requirements.hpp. The library host requests Auto without validation
# layers (NOVA_GRAPHICS_TESTS is a separate target).
_LOADER13, _SURFACE, _ANDROID, _CAPS2, _SURFACE_MAINT = (1 << i for i in range(5))
_DEVICE13, _SWAP, _SWAP_MAINT, _FENCES = (1 << i for i in range(8, 12))
_DYNAMIC, _SYNC2, _TIMELINE, _QUEUE, _DEPTH = (1 << i for i in range(12, 17))
_LOADER11, _DEVICE11, _COLOR, _RGBA8, _R8 = (1 << i for i in range(17, 22))
_SURFACES = _SURFACE | _ANDROID
_MAINT = _CAPS2 | _SURFACE_MAINT
_RENDER = _DYNAMIC | _SYNC2 | _TIMELINE
_BASE = _DEVICE11 | _SWAP | _QUEUE | _DEPTH | _COLOR | _RGBA8 | _R8
_MASKS = ("instanceAvailable", "deviceAvailable", "instanceExtensions", "deviceExtensions",
          "enabledFeatures", "unqueriedFeatures", "failedFeatures", "restrictions")
_IDENTITY = ("policy", "vendor", "device", "driver")
_KEYS = {*_MASKS, *_IDENTITY, "schema", "queueFamily", "queueQuery", "surfaceQuery", "width",
         "height", "imageCount", "surfaceTransform", "format", "colorSpace", "presentMode"}
_INTEGER = re.compile(r"0x(?:0|[1-9a-f][0-9a-f]{0,7})")
_LINE = re.compile(
    r"([0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3}) +"
    r"([1-9][0-9]{0,9}) +([1-9][0-9]{0,9}) +I +(NovaGraphics|NovaAndroid) *: +"
    r"(NOVA_VULKAN|NOVA_VK_CAPS|NOVA_ANDROID) +(\{.*\})"
)
_WINDOWS = ("initial", "recovery", "cold")


class _Row(NamedTuple):
    line: int
    stamp: str
    pid: int
    tid: int
    stream: str
    data: dict

    @property
    def event(self) -> str:
        return self.data["event"] if self.stream == "NOVA_ANDROID" else self.stream


def _require(ok: bool, reason: str) -> None:
    if not ok:
        raise ValueError(reason)


def _check_masks(m: dict[str, int], version: dict, ctx: str) -> None:
    """Check selected-adapter admission and the exact enabled subset."""
    loader, device = version["loaderApiInt"], version["deviceApiInt"]
    loader13, device13 = loader >= vk.VK_API_1_3, device >= vk.VK_API_1_3
    expected_instance = vk.VK_API_1_3 if loader13 else vk.VK_API_1_1
    _require(version["instanceApiInt"] == expected_instance, f"{ctx}: wrong negotiated instanceApi")

    inst, dev = m["instanceAvailable"], m["deviceAvailable"]
    required = _LOADER11 | _SURFACES | (_LOADER13 if loader13 else 0)
    _require(inst & ~_MAINT == required, f"{ctx}: invalid instanceAvailable or loader version")
    required = _BASE | (_DEVICE13 if device13 else 0)
    _require(dev & ~(_SWAP_MAINT | _FENCES | _RENDER) == required,
             f"{ctx}: invalid deviceAvailable, device version or missing base capability")
    maintenance = loader13 and inst & _MAINT == _MAINT
    extensions = _SURFACES | (_MAINT if maintenance else 0)

    # vulkan_init.inc queries the three rendering features together. Present
    # fences additionally need both instance extensions and device maintenance.
    both13 = loader13 and device13
    fence_query = both13 and maintenance and bool(dev & _SWAP_MAINT)
    queried = (_RENDER if both13 else 0) | (_FENCES if fence_query else 0)
    skipped = (_RENDER | _FENCES) & ~queried
    # An unavailable vkGetPhysicalDeviceFeatures2 fails the whole query set.
    failed = queried if m["failedFeatures"] else 0
    _require(not dev & (skipped | failed), f"{ctx}: unqueried/failed capability reported available")

    # Startup::Record sets restrictions on the selected device, not the union
    # of rejected adapters. A failed optional query can still leave classic.
    reasons = 0 if both13 else 0x1
    if max(loader, device) > vk.VK_MAX_VERIFIED_API:
        reasons |= 0x2
    if loader13 and not maintenance:
        reasons |= 0x4
    if failed:
        reasons |= 0x400 | 0x20  # AdapterQueryFailed | FeatureQueryUnavailable

    policy, features = "classic", _DEVICE11 | _SWAP
    if both13 and dev & _RENDER == _RENDER:
        if dev & _FENCES:
            policy = "enhanced"
            features = _DEVICE13 | _SWAP | _RENDER | _SWAP_MAINT | _FENCES
        else:
            # RFC-0015 keeps classic here. Preserve the existing RFC-0017
            # experimental logs for diagnosis, never as enhanced coverage.
            reasons |= 0x8  # MissingPresentMaintenanceDevice
            if version["policy"] == "modern":
                policy, features = "modern", _DEVICE13 | _SWAP | _RENDER
    elif both13:
        reasons |= 0x10  # MissingModernRenderFeatures
    _require(version["policy"] == policy, f"{ctx}: Auto requires {policy} for these capabilities")
    expected = {
        "instanceExtensions": extensions,
        "deviceExtensions": features & (_SWAP | _SWAP_MAINT),
        "enabledFeatures": features,
        "unqueriedFeatures": skipped,
        "failedFeatures": failed,
        "restrictions": reasons,
    }
    for key, value in expected.items():
        _require(m[key] == value, f"{ctx}: {key} expected {value:#x}, got {m[key]:#x}")


def _check_caps(caps: dict, version: dict, line: int) -> None:
    ctx = f"line {line} NOVA_VK_CAPS"
    _require(caps.keys() == _KEYS, f"{ctx}: missing or unknown fields {sorted(_KEYS ^ caps.keys())}")
    for key in _IDENTITY:
        _require(caps[key] == version[key], f"{ctx}: {key} differs from NOVA_VULKAN")
    for key in ("vendor", "device", "driver", *_MASKS):
        _require(type(caps[key]) is str and _INTEGER.fullmatch(caps[key]) is not None,
                 f"{ctx}: invalid {key} hex uint32")
    for key in ("schema", "queueFamily", "queueQuery", "surfaceQuery", "width", "height",
                "imageCount", "surfaceTransform"):
        _require(type(caps[key]) is int and 0 <= caps[key] <= 0xFFFFFFFF, f"{ctx}: invalid {key}")
    _require(caps["schema"] == 1, f"{ctx}: unsupported schema")
    # VK_QUEUE_FAMILY_FOREIGN_EXT, EXTERNAL and IGNORED are not queue indices.
    _require(caps["queueFamily"] < 0xFFFFFFFD, f"{ctx}: no graphics/present queue family")
    _require(caps["queueQuery"] == caps["surfaceQuery"] == 1, f"{ctx}: queue/surface query not Supported")
    _require(caps["width"] and caps["height"], f"{ctx}: zero surface extent")
    _require(1 <= caps["imageCount"] <= 8, f"{ctx}: imageCount outside VulkanDevice capacity")
    transform = caps["surfaceTransform"]
    _require(0 < transform <= 0x100 and transform.bit_count() == 1, f"{ctx}: invalid surfaceTransform")
    for key, value in (("format", "RGBA8Unorm"), ("colorSpace", "SRGB_NONLINEAR"), ("presentMode", "FIFO")):
        _require(caps[key] == value, f"{ctx}: invalid {key}")
    _check_masks({key: int(caps[key], 16) for key in _MASKS}, version, ctx)


def _parse(raw: str) -> list[_Row]:
    rows: list[_Row] = []
    previous = None
    year = 2000  # threadtime omits the year
    for line, text in enumerate(raw.splitlines(), 1):
        if line == 1 and text == "--------- beginning of main":
            continue
        match = _LINE.fullmatch(text)
        _require(match is not None, f"line {line}: expected intact, filtered threadtime I record")
        stamp, pid, tid, tag, stream, body = match.groups()
        expected_tag = "NovaAndroid" if stream == "NOVA_ANDROID" else "NovaGraphics"
        _require(tag == expected_tag, f"line {line}: wrong tag for {stream}")
        _require(max(int(pid), int(tid)) <= 0x7FFFFFFF, f"line {line}: invalid PID/TID")
        if previous and previous.month == 12 and previous.day == 31 and stamp.startswith("01-01 "):
            year += 1
        now = datetime.fromisoformat(f"{year}-{stamp}")
        _require(previous is None or now >= previous, f"line {line}: out-of-order threadtime")
        previous = now
        try:
            payload = vk.parse_strict_json_object(body, context=f"line {line} {stream}")
        except RecursionError as exc:
            raise ValueError(f"line {line}: excessive JSON nesting") from exc
        if stream == "NOVA_ANDROID":
            vk._validate_android_event(payload, line)
            _require(payload.get("backend", "vulkan") == "vulkan", f"line {line}: non-Vulkan backend")
        rows.append(_Row(line, stamp, int(pid), int(tid), stream, payload))
    return rows


def _audit_window(name: str, rows: list[_Row], policy: str | None) -> dict:
    first = rows[0]
    ctx = f"{name} (line {first.line})"
    _require(len(rows) >= 4 and rows[1].event == "NOVA_VK_CAPS",
             f"{ctx}: NOVA_VULKAN must be immediately followed by NOVA_VK_CAPS")
    _require(all((r.pid, r.tid) == (first.pid, first.tid) for r in rows), f"{ctx}: PID/TID changed")
    version = vk.validate_vulkan_event(first.data, line=first.line, expected_policy=policy)
    _require(version["ready"], f"{ctx}: NOVA_VULKAN startup failed")
    caps = rows[1].data
    _check_caps(caps, version, rows[1].line)

    start = 2
    if name != "recovery":
        _require(rows[start].event == "application", f"{ctx}: missing application after capabilities")
        app = rows[start].data
        _require(app["runtime"] and app["generation"] and not app["status"], f"{ctx}: application failed")
        start += 1
    end = len(rows)
    if name != "initial":
        _require(rows[-1].event == "release", f"{ctx}: missing final release")
        end -= 1
    _require(start < end and rows[start].event == "state", f"{ctx}: missing first state")
    state = rows[start].data
    generation = state["device"]
    if name != "recovery":
        _require(state["frame"] == 0 and state["targetGeneration"] == generation == 1,
                 f"{ctx}: expected a fresh initial state")
    _require(generation > 0 and state["targetGeneration"] > 0 and state["gpuState"] == vk.GPU_STATE_READY
             and not state["flags"] & vk.FLAG_LOST, f"{ctx}: first state is not ready")
    extent = caps["width"], caps["height"]
    _require((state["width"], state["height"]) == extent, f"{ctx}: capabilities disagree with first state")
    active = lost = False
    first_present = last_present = None
    first_frame = state["frame"] + 1
    for row in rows[start:end]:
        data = row.data
        where = f"line {row.line} {name}"
        if row.event == "state":
            _require(data["device"] == generation, f"{where}: unpaired device generation change")
            _require(data["targetGeneration"] >= state["targetGeneration"], f"{where}: stale target")
            if data["gpuState"] == vk.GPU_STATE_READY:
                _require(data["vendor"] == caps["vendor"] and data["adapter"] == caps["device"],
                         f"{where}: state adapter mismatch")
            lost |= bool(data["flags"] & vk.FLAG_LOST)
            active = data["active"]
            _require(not active or (not lost and data["gpuState"] == vk.GPU_STATE_READY),
                     f"{where}: active without a ready negotiation")
            state = data
        elif row.event == "present":
            _require(active and not lost, f"{where}: present without an active surface")
            _require(all(data[k] == state[k] for k in ("device", "targetGeneration", "width", "height")),
                     f"{where}: present does not match current state")
            if first_present is None:
                _require((data["width"], data["height"]) == extent, f"{where}: first present extent mismatch")
                _require(data["frame"] == first_frame, f"{where}: missing first frame after negotiation")
                if name != "recovery":
                    _require(data["present"] == data["targetGeneration"] == data["mount"] == 1
                             and data["outfit"] == 0, f"{where}: expected initial P present")
                first_present = row
            if last_present:
                _require(data["frame"] > last_present["frame"] and data["present"] > last_present["present"],
                         f"{where}: repeated present")
            last_present = data
        else:
            _require(name != "cold" and row.event in ("input", "receipt"), f"{where}: unexpected {row.event}")
    _require(first_present is not None, f"{ctx}: no present")
    if name == "initial":
        _require(lost, f"{ctx}: missing surface loss before recovery")
    else:
        release = rows[-1].data
        _require(not any(release[k] for k in ("status", "runtime", "display", "state", "sourceReferences"))
                 and min(release["frame"], release["gameFrames"]) >= last_present["frame"]
                 and all(release[k] >= last_present[k] for k in ("callbacks", "settled")),
                 f"{ctx}: invalid release")
    return {
        "window": name, "pid": first.pid, "tid": first.tid, "deviceGeneration": generation,
        "vulkanLine": first.line, "capsLine": rows[1].line, "stateLine": rows[start].line,
        "firstPresentLine": first_present.line, "vulkanTime": first.stamp, "capsTime": rows[1].stamp,
        "vulkan": first.data, "caps": caps,
    }


def verify_vulkan_caps(
    raw: str, *, expected_policy: str | None = None, expected_build_id: str | None = None,
    expected_profile: str | None = None, expected_language: str | None = None,
) -> dict:
    """Require complete paired startup evidence or raise ValueError. Never infer missing fields."""
    _require(isinstance(raw, str) and "NOVA_VK_CAPS" in raw, "missing NOVA_VK_CAPS evidence")
    rows = _parse(raw)
    starts = [i for i, row in enumerate(rows) if row.event == "NOVA_VULKAN"]
    _require(len(starts) == 3 and starts[0] == 0 and sum(r.event == "NOVA_VK_CAPS" for r in rows) == 3,
             "expected exactly three NOVA_VULKAN / NOVA_VK_CAPS pairs (initial, recovery, cold)")
    groups = [rows[i:j] for i, j in zip(starts, starts[1:] + [len(rows)])]
    windows = [_audit_window(name, group, expected_policy) for name, group in zip(_WINDOWS, groups)]
    initial, recovery, cold = groups
    _require((initial[0].pid, initial[0].tid) == (recovery[0].pid, recovery[0].tid)
             and cold[0].pid != initial[0].pid, "expected same PID/TID through recovery and new PID on cold launch")
    _require(initial[0].data == recovery[0].data == cold[0].data,
             "NOVA_VULKAN identity or negotiation changed across windows")
    before, after = initial[-1].data, recovery[2].data
    _require(initial[-1].event == "state" and after["frame"] == before["frame"]
             and after["device"] > before["device"] and after["targetGeneration"] > before["targetGeneration"],
             "recovery did not retain the paused frame and renew the device and target generations")
    app = initial[2].data
    for key in ("appBuildId", "abi", "managed", "development"):
        _require(app[key] == cold[2].data[key], f"cold application {key} mismatch")
    # Keep the original strict first-launch gate, including post-recovery input.
    vk.verify_vulkan_log(
        "\n".join(raw.splitlines()[:cold[0].line - 1]), expected_policy=expected_policy,
        expected_build_id=expected_build_id, expected_profile=expected_profile, expected_language=expected_language,
    )
    for session in (initial, recovery):
        inputs = {r.data["serial"] for r in session if r.event == "input"}
        receipts = {r.data["serial"] for r in session if r.event == "receipt"}
        _require(inputs == receipts, "missing input receipt or receipt crossed recovery")
    first = next(r.data for r in initial if r.event == "present")
    last = next(r.data for r in reversed(initial) if r.event == "present")
    resumed = next(r.data for r in recovery if r.event == "present")
    for key in ("mount", "revision", "build", "outfit"):
        _require(last[key] == resumed[key], f"recovery changed active {key}")
    for row in cold:
        if row.event == "present":
            _require(all(row.data[k] == first[k] for k in ("managed", "build", "revision", "mount", "outfit")),
                     f"line {row.line}: cold launch content mismatch")
    # RENDERING_ACCEPTANCE.md excludes the RFC-0017 candidate path. An
    # enabled API of 1.1 alone does not prove a physical 1.1 device either.
    policy = initial[0].data["policy"]
    device_api = int(initial[0].data["deviceApi"], 16)
    coverage = {"modern": "experimental-modern", "enhanced": "enhanced-1.3",
                "classic": "classic-1.1" if device_api < 0x402000 else "other-classic"}
    return {
        "schema": 1, "policy": policy, "coverage": coverage[policy], "appBuildId": app["appBuildId"],
        "profile": "development" if app["development"] else "shipping",
        "language": "managed" if app["managed"] else "native", "windows": windows,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True, type=Path, help="Complete two-launch raw.log")
    parser.add_argument("--expected-sha256", help="Pin the original raw.log bytes")
    parser.add_argument("--expected-policy", choices=vk.VALID_READY_POLICIES)
    parser.add_argument("--expected-profile", choices=("development", "shipping"))
    parser.add_argument("--expected-language", choices=("native", "managed"))
    parser.add_argument("--expected-build-id")
    parser.add_argument("--out", type=Path, help="Optional new JSON file")
    args = parser.parse_args(argv)
    try:
        vk._check_plain(args.log)
        data = args.log.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        _require(args.expected_sha256 in (None, digest), "raw.log SHA-256 mismatch")
        verdict = verify_vulkan_caps(
            data.decode("utf-8"), expected_policy=args.expected_policy, expected_build_id=args.expected_build_id,
            expected_profile=args.expected_profile, expected_language=args.expected_language,
        )
        rendered = json.dumps({"rawSha256": digest, **verdict}, indent=2, sort_keys=True) + "\n"
        if args.out:
            with args.out.open("x", encoding="utf-8", newline="\n") as output:
                output.write(rendered)
        print(rendered, end="")
        return 0
    except (ValueError, OSError, RecursionError) as exc:
        print(f"Android Vulkan capabilities verification failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
