"""Synthetic fixtures only. No device access, log editing or tier acceptance."""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import test_vulkan_log as fixtures
import verify_vulkan_caps as audit


# Independent expected masks for the three Auto paths. The same enhanced
# negotiation is deliberately used with different chain observations.
_CLASSIC = {
    "instanceAvailable": "0x2000f", "deviceAvailable": "0x3d8200", "instanceExtensions": "0x6",
    "deviceExtensions": "0x200", "enabledFeatures": "0x40200", "unqueriedFeatures": "0x7800",
    "failedFeatures": "0x0", "restrictions": "0x5",
}
_MODERN = {
    **_CLASSIC, "deviceAvailable": "0x3df300", "enabledFeatures": "0x7300",
    "unqueriedFeatures": "0x800", "restrictions": "0xc",
}
_ENHANCED = {
    "instanceAvailable": "0x2001f", "deviceAvailable": "0x3dff00", "instanceExtensions": "0x1e",
    "deviceExtensions": "0x600", "enabledFeatures": "0x7f00", "unqueriedFeatures": "0x0",
    "failedFeatures": "0x0", "restrictions": "0x0",
}


def _run(policy="enhanced", *, loader="0x403000", device=None, masks=None, **options):
    original = fixtures._build_valid_run_lines(
        loader_api=loader, instance_api="0x403000" if int(loader, 16) >= 0x403000 else "0x401000",
        device_api=device or ("0x4010b1" if policy == "classic" else "0x403000"),
        enabled_api="0x401000" if policy == "classic" else "0x403000", policy=policy, **options,
    )
    events = audit.vk.parse_log_stream("\n".join(original))
    cold = [*events[:4], events[-1]]
    lines = ["--------- beginning of main"]

    def emit(marker, data):
        tag = "NovaAndroid" if marker == "NOVA_ANDROID" else "NovaGraphics"
        stamp = f"12-28 10:00:00.{len(lines):03d}"
        prefix = f"{stamp}  {pid}  {pid + 1} I {tag}: {marker} "
        lines.append(prefix + json.dumps(data, separators=(",", ":")))

    for pid, session in ((1011, events), (2222, cold)):
        for i, record in enumerate(session):
            item = record["payload"]
            emit(record["stream"], item)
            if record["stream"] == "NOVA_VULKAN":
                state = session[i + (1 if i else 2)]["payload"]
                emit("NOVA_VK_CAPS", {
                    "schema": 1, "policy": policy, "vendor": item["vendor"], "device": item["device"],
                    "driver": item["driver"], "queueFamily": 0 if not i else 3,
                    "queueQuery": 1, "surfaceQuery": 1, "width": state["width"], "height": state["height"],
                    "imageCount": 5 if i else 4, "surfaceTransform": 2 if i else 1,
                    "format": "RGBA8Unorm", "colorSpace": "SRGB_NONLINEAR", "presentMode": "FIFO",
                    **{"classic": _CLASSIC, "modern": _MODERN, "enhanced": _ENHANCED}[policy],
                    **(masks or {}),
                })
    return "\n".join(lines) + "\n"


def _indices(lines, name):
    token = f": {name} " if name.startswith("NOVA_") else f'"event":"{name}"'
    return [i for i, line in enumerate(lines) if token in line]


def _change(raw, event, index=0, **kwargs):
    lines = raw.splitlines()
    pos = _indices(lines, event)[index]
    prefix, _, data = lines[pos].partition("{")
    payload = json.loads("{" + data)
    payload.update(kwargs)
    lines[pos] = prefix + json.dumps(payload, separators=(",", ":"))
    return "\n".join(lines)


class VulkanCapsTests(unittest.TestCase):
    def test_full_windows_and_pins(self):
        result = audit.verify_vulkan_caps(
            _run("classic", managed=True, development=False), expected_policy="classic",
            expected_profile="shipping", expected_language="managed", expected_build_id=fixtures.APP_BUILD_ID,
        )
        self.assertEqual((result["profile"], result["language"]), ("shipping", "managed"))
        self.assertEqual(result["coverage"], "classic-1.1")
        windows = result["windows"]
        self.assertEqual([w["window"] for w in windows], ["initial", "recovery", "cold"])
        self.assertEqual([w["pid"] for w in windows], [1011, 1011, 2222])
        self.assertEqual([w["deviceGeneration"] for w in windows], [1, 2, 1])
        self.assertEqual([w["caps"]["queueFamily"] for w in windows], [0, 3, 0])
        self.assertEqual([w["caps"]["imageCount"] for w in windows], [4, 5, 4])
        for w in windows:
            self.assertEqual(w["vulkanLine"] + 1, w["capsLine"])
            self.assertLess(w["capsLine"], w["stateLine"])
            self.assertLess(w["stateLine"], w["firstPresentLine"])
        for key, value in (("expected_policy", "classic"), ("expected_language", "managed"),
                           ("expected_profile", "shipping"), ("expected_build_id", "a" * 64)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                audit.verify_vulkan_caps(_run(), **{key: value})

    def test_version_and_feature_selection(self):
        cases = [
            ("classic", dict(loader="0x401000", masks={"instanceAvailable": "0x20006", "restrictions": "0x1"})),
            ("classic", dict(device="0x402012", masks={"deviceAvailable": "0x3d8600"})),
            ("classic", dict(loader="0x402001", device="0x403000",
                             masks={"instanceAvailable": "0x2001e", "deviceAvailable": "0x3d8300",
                                    "restrictions": "0x1"})),
            ("classic", dict(device="0x403000", masks={"deviceAvailable": "0x3d9300",
                                                       "unqueriedFeatures": "0x800", "restrictions": "0x14"})),
            ("classic", dict(device="0x403000", masks={"deviceAvailable": "0x3d8300",
                                                       "unqueriedFeatures": "0x800", "failedFeatures": "0x7000",
                                                       "restrictions": "0x434"})),
            ("modern", {}),
            ("modern", dict(masks={"instanceAvailable": "0x2001f", "instanceExtensions": "0x1e",
                                   "deviceAvailable": "0x3df700", "restrictions": "0x8",
                                   "unqueriedFeatures": "0x0"})),
            ("enhanced", {}),
            ("enhanced", dict(loader="0x404000", device="0x403001", masks={"restrictions": "0x2"})),
        ]
        for policy, options in cases:
            with self.subTest(policy=policy, options=options):
                run = _run(policy, **options)
                self.assertEqual(audit.verify_vulkan_caps(run, expected_policy=policy)["policy"], policy)

    def test_rfc0015_maintenance_shortfalls_and_experimental_logs(self):
        for available, extensions, device, unqueried, reason in [
            ("0x2001f", "0x1e", "0x3df300", "0x800", "0x8"),  # no swapchain maintenance extension
            ("0x2001f", "0x1e", "0x3df700", "0x0", "0x8"),    # present fences queried, unsupported
            ("0x2000f", "0x6", "0x3df700", "0x800", "0xc"),   # no surface maintenance extension
        ]:
            masks = {"instanceAvailable": available, "instanceExtensions": extensions,
                     "deviceAvailable": device, "unqueriedFeatures": unqueried, "restrictions": reason}
            for policy, coverage in (("classic", "other-classic"), ("modern", "experimental-modern")):
                with self.subTest(policy=policy, masks=masks):
                    raw = _run(policy, device="0x403000", masks=masks)
                    self.assertEqual(audit.verify_vulkan_caps(raw)["coverage"], coverage)
                    with self.assertRaises(ValueError):
                        audit.verify_vulkan_caps(raw, expected_policy="enhanced")
            with self.assertRaises(ValueError):
                audit.verify_vulkan_caps(_run("enhanced", masks=masks))

    def test_unknown_missing_and_inconsistent_bits(self):
        for field, known in _ENHANCED.items():
            for wrong in (hex(int(known, 16) | (1 << 31)), "0x100000000", "0x00", True):
                with self.subTest(field=field, wrong=wrong), self.assertRaises(ValueError):
                    audit.verify_vulkan_caps(_change(_run(), "NOVA_VK_CAPS", 1, **{field: wrong}))
        for bit in (9, 15, 16, 18, 19, 20, 21):
            with self.subTest(missing_device_bit=bit), self.assertRaises(ValueError):
                audit.verify_vulkan_caps(_run(masks={"deviceAvailable": hex(0x3dff00 ^ (1 << bit))}))
        for mask in ("0x20019", "0x2001e", "0x1f", "0x200ff"):
            with self.subTest(instance=mask), self.assertRaises(ValueError):
                audit.verify_vulkan_caps(_run(masks={"instanceAvailable": mask}))
        for policy, masks in [
            ("classic", {"deviceAvailable": "0x3df300"}), ("classic", {"deviceAvailable": "0x3d9200"}),
            ("classic", {"instanceExtensions": "0xe"}), ("classic", {"deviceExtensions": "0x600"}),
            ("classic", {"unqueriedFeatures": "0x0"}), ("classic", {"failedFeatures": "0x7800"}),
            ("modern", {"failedFeatures": "0x1000"}), ("modern", {"instanceExtensions": "0x1e"}),
            ("modern", {"unqueriedFeatures": "0x0"}), ("modern", {"enabledFeatures": "0x7f00"}),
            ("enhanced", {"deviceAvailable": "0x3dfb00"}), ("enhanced", {"instanceAvailable": "0x2000f"}),
            ("enhanced", {"restrictions": "0x40"}), ("enhanced", {"deviceExtensions": "0x200"}),
        ]:
            with self.subTest(policy=policy, masks=masks), self.assertRaises(ValueError):
                audit.verify_vulkan_caps(_run(policy, masks=masks))
        with self.assertRaisesRegex(ValueError, "Auto requires enhanced"):
            audit.verify_vulkan_caps(_run("classic", device="0x403000", masks=_ENHANCED))

    def test_strict_schema_and_surface_contract(self):
        raw = _run()
        invalid = {
            "schema": (True, 2), "queueFamily": (False, -1, 0xFFFFFFFD, 0xFFFFFFFE, 0xFFFFFFFF, 3.0),
            "imageCount": (0, True, 9),
            "queueQuery": (0, 3), "surfaceQuery": (2, 3), "surfaceTransform": (0, 3, 0x200),
            "width": (0, 777), "height": (-1, 22), "format": ("BGRA8Unorm",), "presentMode": ("MAILBOX",),
            "colorSpace": ("LINEAR",), "unknown": (None,), "vendor": ("0x1",), "device": ("0x2",),
            "driver": ("0x3",), "policy": ("classic",),
        }
        for key, values in invalid.items():
            for value in values:
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    audit.verify_vulkan_caps(_change(raw, "NOVA_VK_CAPS", 2, **{key: value}))
        for sub in ("", '"schema":1,"schema":1,', '"schema":NaN,', '"schema":Infinity,'):
            with self.subTest(sub=sub), self.assertRaises(ValueError):
                audit.verify_vulkan_caps(raw.replace('"schema":1,', sub, 1))
        for extra in ({"extra": 1}, {"ready": False}, {"stage": True}, {"deviceApi": "0x400000"},
                      {"loaderApi": "0x20403000"}, {"enabledApi": "0x401000"}):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                audit.verify_vulkan_caps(_change(raw, "NOVA_VULKAN", 1, **extra))
        with self.assertRaisesRegex(ValueError, "software Vulkan"):
            audit.verify_vulkan_caps(_run(vendor="0x1ae0", device_id="0xc0de"))

    def test_exact_stream_and_order(self):
        raw = _run()
        lines = raw.splitlines()
        positions = _indices(lines, "NOVA_VK_CAPS")
        with self.assertRaisesRegex(ValueError, "missing NOVA_VK_CAPS"):
            audit.verify_vulkan_caps("\n".join(s for s in lines if "NOVA_VK_CAPS" not in s))
        for pos in positions:
            for label, segment in [
                ("missing", []), ("duplicate", [lines[pos]] * 2), ("malformed", [lines[pos][:-1]]),
                ("wrong tag", [lines[pos].replace("NovaGraphics", "NovaAndroid")]),
                ("wrong TID", [lines[pos].replace(" 1012 ", " 1111 ").replace(" 2223 ", " 3333 ")]),
                ("wrong level", [lines[pos].replace(" I ", " E ")]),
                ("hidden marker", [lines[pos] + " NOVA_VULKAN {}"]),
                ("nonadjacent", ["--------- beginning of main", lines[pos]]),
                ("backward timestamp", [lines[pos].replace("10:00", "09:00")]),
            ]:
                with self.subTest(position=pos, label=label), self.assertRaises(ValueError):
                    audit.verify_vulkan_caps("\n".join(lines[:pos] + segment + lines[pos + 1:]))
            with self.subTest(drop_pair=pos), self.assertRaises(ValueError):
                audit.verify_vulkan_caps("\n".join(lines[:pos - 1] + lines[pos + 1:]))
        for record in ("application", "release", "NOVA_VULKAN"):
            for pos in _indices(lines, record):
                with self.subTest(missing=record, position=pos), self.assertRaises(ValueError):
                    audit.verify_vulkan_caps("\n".join(lines[:pos] + lines[pos + 1:]))
        with self.assertRaisesRegex(ValueError, "new PID"):
            audit.verify_vulkan_caps(raw.replace(" 2222 ", " 1011 "))
        for target in (0, 1):
            mutated = lines.copy()
            src, dest = positions[2], positions[target]
            mutated[src], mutated[dest] = mutated[dest], mutated[src]
            with self.assertRaises(ValueError):
                audit.verify_vulkan_caps("\n".join(mutated))

    def test_launch_identity_and_recovery(self):
        raw = _run()
        for name, index, changes in [
            ("application", 1, {"appBuildId": "a" * 64}), ("application", 1, {"backend": "gles3"}),
            ("application", 1, {"managed": True}), ("application", 1, {"development": False, "abi": 3}),
            ("application", 1, {"status": 1}), ("release", 1, {"sourceReferences": 1}),
            ("state", -1, {"adapter": "0x123"}), ("state", -1, {"device": 2}),
            ("present", -1, {"revision": "a" * 64}), ("present", -1, {"managed": True}),
            ("present", -1, {"width": 9}), ("present", -1, {"targetGeneration": 3}),
            ("present", -1, {"device": 0}), ("state", 3, {"flags": 0}),
            ("state", -1, {"frame": 42}), ("present", -1, {"frame": 2, "present": 2}),
            ("present", -1, {"present": 2}), ("present", 0, {"mount": 2}),
            ("state", 4, {"frame": 3}), ("present", 3, {"frame": 6}),
        ]:
            with self.subTest(name=name, changes=changes), self.assertRaises(ValueError):
                audit.verify_vulkan_caps(_change(raw, name, index, **changes))
        changed = _change(_change(raw, "NOVA_VULKAN", 2, driver="0x1"), "NOVA_VK_CAPS", 2, driver="0x1")
        with self.assertRaisesRegex(ValueError, "changed across windows"):
            audit.verify_vulkan_caps(changed)
        for opts in ({"include_post_recovery_touch": False}, {"recovery_device_gen": 1},
                     {"include_rotation": False}, {"include_cancel": False}):
            with self.subTest(opts=opts), self.assertRaises(ValueError):
                audit.verify_vulkan_caps(_run(**opts))
        lines = raw.splitlines()
        for pos in _indices(lines, "receipt"):
            with self.subTest(missing_receipt=pos), self.assertRaises(ValueError):
                audit.verify_vulkan_caps("\n".join(lines[:pos] + lines[pos + 1:]))

    def test_cli_raw_bytes_pin_and_exclusive_output(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out, \
                contextlib.redirect_stderr(io.StringIO()):
            source = Path(d) / "raw.log"
            report = Path(d) / "caps.json"
            data = _run().replace("\n", "\r\n").encode()
            source.write_bytes(data)
            digest = hashlib.sha256(data).hexdigest()
            args = ["--log", str(source), "--out", str(report), "--expected-sha256"]
            self.assertEqual(audit.main(args + ["0" * 64]), 1)
            self.assertFalse(report.exists())
            self.assertEqual(audit.main(args + [digest]), 0)
            self.assertEqual(json.loads(out.getvalue())["rawSha256"], digest)
            self.assertEqual(json.loads(report.read_text()), json.loads(out.getvalue()))
            report.write_text("retained")
            self.assertEqual(audit.main(args + [digest]), 1)
            self.assertEqual(report.read_text(), "retained")
            self.assertEqual(source.read_bytes(), data)


if __name__ == "__main__":
    unittest.main()
