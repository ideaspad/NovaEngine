"""Synthetic iOS matrices exercise the replay verifier, never a device."""
from __future__ import annotations

import copy
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_device_matrix as check
import test_ios_matrix as builds
import test_run_device as logs


def _write(path, data):
    data = data if isinstance(data, bytes) else check.matrix._canonical(data)
    path.write_bytes(data)
    return {"path": path.name, "sha256": hashlib.sha256(data).hexdigest()}


def _sample_log(receipt, os, gpu, cycles=5):
    lines = []
    for launch in (1, 2):
        raw = logs._build_valid_launch_logs(receipt, launch_num=launch, os_version=os, gpu_family=gpu,
                                           device_name=f"Test {gpu} GPU")
        parsed = check.device.parse_ios_logs(raw)
        lines.append("NOVA_METAL " + json.dumps(parsed["metalEvents"][0]))
        events = parsed["iosEvents"]
        if launch == 1:
            start = next(i for i, e in enumerate(events) if e.get("generation") == 6)
            end = next(i for i, e in enumerate(events) if e["event"] == "interrupted")
            repeated = []
            for index in range(cycles):
                for e in copy.deepcopy(events[start:end]):
                    for k in ("frame", "deliveredFrame", "serial"):
                        if k in e:
                            e[k] += 2 * index
                    for k in ("generation", "device", "targetGeneration"):
                        if k in e:
                            e[k] += index
                    if index % 2 and e["event"] == "present":
                        e["outfit"] = e["desired"] = 1 - e["outfit"]
                        e["r"], e["g"] = e["g"], e["r"]
                        e["revision"] = receipt["content"]["pq"[e["outfit"]]]["contentRevision"]
                    repeated.append(e)
            for e in events[end:]:
                e["frame"] += 2 * (cycles - 1)
                for k in ("generation", "device", "targetGeneration"):
                    if k in e:
                        e[k] += cycles - 1
            events[start:end] = repeated
        for e in events:
            if e["event"] == "present":
                f = e["frame"]
                e.update(build=receipt["content"]["p"]["buildId"], sdkCalls=8*f, batched=3*f, copiedBytes=24*f,
                         callbacks=f-1, settled=f-1, submission=f, present=f)
            if e["event"] == "release":
                e.update(callbacks=e["frame"]-1, settled=e["frame"], cancelled=1, gameFrames=e["frame"])
            lines.append("NOVA_IOS " + json.dumps(e))
    return ("\r\n".join(lines) + "\r\n").encode()


class IosDeviceMatrixTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.data = root / "inputs"
        self.data.mkdir()
        self.manifest = self.data / "runs.json"
        self.out = root / "report.json"
        project, digests = builds._write_project(root / "project")
        kit_path, _, kit = builds._write_kit(root / "kit")
        for key, rel in check.matrix._IOS_TEMPLATE_FILES:
            path = kit_path / key
            path.parent.mkdir(parents=True, exist_ok=True)
            kit["files"][key] = _write(path, (check.matrix._ROOT / rel).read_bytes())["sha256"]
        kit_pin = _write(kit_path / "kit.json", kit)["sha256"]
        packages = [builds._make_ios_cell(root / "apps", kit_dir=kit_path, kit_pin=kit_pin, kit=kit,
                                          project_dir=project, project_digests=digests, profile=p, language=l)
                    for p in check.matrix.PROFILES for l in check.matrix.LANGUAGES]
        self.args = kit_path, kit_pin, packages, project, self.manifest
        self.rows = []
        for i, (os, gpu, product) in enumerate((("15.8.3", "Apple3", "iPhone8,1"),
                                                ("16.7", "Apple5", "iPad8,1"),
                                                ("18.2", "Apple9", "iPhone16,1"))):
            udid = f"00008130-001A2B3C4D5E6F{i:02d}"
            meta = logs._device_record(udid=udid, product_type=product, marketing_name=product, gpu_family=gpu,
                                       platform_name="iPadOS" if i == 1 else "iOS", os_version=os)
            device = _write(self.data / f"device{i}.json", meta)
            for pkg, pin in packages:
                receipt = json.loads((pkg / "receipt.json").read_bytes())
                row = len(self.rows)
                log = _write(self.data / f"log{row}", _sample_log(receipt, os, gpu))
                samples = {
                    "schema": check.SAMPLE_SCHEMA, "receiptPin": pin, "deviceSha256": device["sha256"],
                    "logSha256": log["sha256"], "packageSha256": receipt["files"]["NovaGame.ipa"],
                    "configuration": dict(quality="base", cache="warm", workload="test", power="battery",
                                          seed="1", refreshHz=60, scaleMilli=3000),
                    "safeArea": [
                        dict(frame=1, targetGeneration=1, windowPx=[1179, 2666], insetsPx=[70, 0, 40, 0],
                             drawablePx=[0, 70, 1179, 2556]),
                        dict(frame=3, targetGeneration=2, windowPx=[2666, 1179], insetsPx=[0, 70, 0, 40],
                             drawablePx=[70, 0, 2556, 1179]),
                    ],
                    "metrics": dict(coldStartNs=[30, 25, 10], warmStartNs=[5], downloadBytes=[42], peakMemoryBytes=[93],
                                    cpuFrameNs=[dict(frame=3, submission=3, ns=6)],
                                    gpuFrameNs=[dict(frame=3, submission=3, ns=5)]),
                }
                self.rows.append(dict(udid=udid, channel="devicectl" if i == 2 else "signed_distribution",
                                      receiptPin=pin, device=device, log=log,
                                      measurements=_write(self.data / f"sample{row}.json", samples)))

    def write_manifest(self):
        return _write(self.manifest, {"schema": check.INPUT_SCHEMA, "runs": self.rows})["sha256"]

    def test_later_cycle_must_replace_its_own_metal_layer(self):
        data = self.data / self.rows[0]["log"]["path"]
        events = check.device.parse_ios_logs(data.read_text(encoding="utf-8"))["iosEvents"]
        first = events[:next(i for i, e in enumerate(events) if e["event"] == "release") + 1]
        self.assertEqual(len(check._resume_cycles(first)), 5)
        detached = [i for i, e in enumerate(first) if e.get("lost")]
        for cycle in (1, 4):
            bad = first.copy()
            del bad[detached[cycle]]
            with self.subTest(cycle=cycle), self.assertRaisesRegex(
                    check.device.IosDeviceRunError, "did not replace"):
                check._resume_cycles(bad)
        self.assertEqual(len(check._resume_cycles(first)), 5)

    def cli(self):
        kit, pin, packages, project, manifest = self.args
        cmd = [sys.executable, "-B", str(_HERE / "check_device_matrix.py"),
               "--kit", str(kit), pin, "--project", str(project), "--out", str(self.out),
               "--manifest", str(manifest), self.write_manifest()]
        for folder, digest in packages:
            cmd.extend(["--app", str(folder), digest])
        return subprocess.run(cmd, check=False, capture_output=True, text=True)

    def test_three_os_tiers_four_pinned_packages_and_comparisons(self):
        ok = self.cli()
        self.assertEqual(ok.returncode, 0, ok.stderr)
        report = json.loads(self.out.read_bytes())
        self.assertEqual(report["status"], "REPLAYED_OFFLINE_ONLY")
        self.assertEqual(report["deviceExecution"], "not_run")
        self.assertFalse(report["releaseApproved"])
        self.assertTrue(report["openGates"])
        self.assertEqual((len(report["runs"]), len(report["comparisons"])), (12, 6))
        run = report["runs"][0]
        self.assertEqual(run["metrics"]["coldStartNs"], {"n": 3, "max": 30, "p50": 25, "p95": 30, "p99": 30})
        self.assertEqual(len(run["resumeCycles"]), 5)
        self.assertEqual(run["launchCounters"][1]["cumulative"]["batched"], 3)
        self.assertEqual(check.audit(*self.args, self.write_manifest()), report)
        self.assertEqual(self.cli().returncode, 1)  # exclusive output

    def test_missing_evidence_is_reported_and_not_compared(self):
        self.rows = self.rows[:4]
        sample = self.data / "sample0.json"
        data = json.loads(sample.read_bytes())
        data["metrics"]["gpuFrameNs"] = {"missingReason": "no GPU time query"}
        data["safeArea"].pop()
        data["configuration"]["refreshHz"] = 120
        self.rows[0]["measurements"] = _write(sample, data)
        partial = self.cli()
        self.assertEqual(partial.returncode, 2, partial.stderr)
        report = json.loads(self.out.read_bytes())
        self.assertIn("iOS 16 missing receipt", str(report["missing"]))
        self.assertIn("incomparable configuration", str(report["missing"]))
        self.assertEqual(len(report["comparisons"]), 1)
        self.assertIn("safeArea", report["runs"][0]["missing"])
        self.assertEqual(report["runs"][0]["missing"]["gpuFrameNs"], "no GPU time query")
        self.assertNotIn("gpuFrameNs", report["runs"][0]["metrics"])

    def test_simulator_gpu_mismatch_and_short_recovery_sequence(self):
        self.rows = self.rows[:1]
        row = self.rows[0]
        metadata = self.data / row["device"]["path"]
        original = metadata.read_bytes()
        for field, value, reason in (("isSimulator", True, "simulator rejected"),
                                     ("appleGpuFamily", "Apple6", "GPU family disagree")):
            data = json.loads(original)
            data["hardwareProperties"][field] = value
            row["device"] = _write(metadata, data)
            with self.assertRaisesRegex(ValueError, reason):
                check.audit(*self.args, self.write_manifest())
        row["device"] = _write(metadata, original)
        folder = self.args[2][0][0]
        receipt = json.loads((folder / "receipt.json").read_bytes())
        raw = _sample_log(receipt, "15.8.3", "Apple3", cycles=1)
        samples = self.data / row["measurements"]["path"]
        data = json.loads(samples.read_bytes())
        for content, reason in ((raw.replace(b'"cancelled": 1', b'"cancelled": 0'), "settlement mismatch"),
                                (raw.replace(b'"managedBytes": 0', b'"managedBytes": 1'), "native VM counters"),
                                (raw, None)):
            row["log"] = _write(self.data / row["log"]["path"], content)
            row["measurements"] = _write(samples, dict(data, logSha256=row["log"]["sha256"]))
            if reason:
                with self.assertRaisesRegex(ValueError, reason):
                    check.audit(*self.args, self.write_manifest())
            else:
                report = check.audit(*self.args, self.write_manifest())
                self.assertIn("verified 1", report["runs"][0]["missing"]["resumeCycles"])

    def test_reject_stale_pins_wrong_device_and_path_traversal(self):
        pin = self.write_manifest()
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            check.audit(*self.args, "0" * 64)
        original = self.rows[0]
        for patch, error in (
            ({"channel": "devicectl"}, "iOS 15/16"),
            ({"device": self.rows[4]["device"]}, "UDID mismatch"),
            ({"receiptPin": self.rows[1]["receiptPin"]}, "appBuildId"),
            ({"measurements": self.rows[1]["measurements"]}, "measurements receiptPin"),
            ({"log": dict(original["log"], path="../log0")}, "traversal"),
            ({"log": dict(original["log"], path="C:log0")}, "unsafe"),
            ({"log": dict(original["log"], sha256="0"*64)}, "log digest mismatch"),
        ):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                self.rows[0] = dict(original, **patch)
                check.audit(*self.args, self.write_manifest())
        self.rows[0] = original
        self.assertEqual(self.write_manifest(), pin)
        self.rows.insert(1, original)
        with self.assertRaisesRegex(ValueError, "same captured log"):
            check.audit(*self.args, self.write_manifest())

    def test_reject_repinned_bad_geometry_costs_and_stale_submissions(self):
        row = self.rows[0]
        sample = self.data / row["measurements"]["path"]
        clean = sample.read_bytes()
        for section, field, value, error in (
            ("safeArea", "drawablePx", [0, 69, 1179, 2556], "outside safe area"),
            ("safeArea", "targetGeneration", 2, "stale safe-area"),
            ("safeArea", "frame", True, "invalid frame"),
            ("metrics", "coldStartNs", [False], "invalid coldStartNs"),
            ("metrics", "cpuFrameNs", [], "empty cpuFrameNs"),
            ("metrics", "gpuFrameNs", [dict(frame=3, submission=2, ns=1)], "submission mismatch"),
            ("metrics", "gpuFrameNs", {"missingReason": " "}, "empty gpuFrameNs"),
        ):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, error):
                data = json.loads(clean)
                section_data = data[section]
                (section_data[0] if section == "safeArea" else section_data)[field] = value
                row["measurements"] = _write(sample, data)
                check.audit(*self.args, self.write_manifest())
        log = self.data / row["log"]["path"]
        raw = log.read_bytes().replace(b'"sdkCalls": 8,', b'"sdkCalls": 7,', 1)
        row["log"] = _write(log, raw)
        row["measurements"] = _write(sample, dict(json.loads(clean), logSha256=row["log"]["sha256"]))
        with self.assertRaisesRegex(ValueError, "sdkCalls"):
            check.audit(*self.args, self.write_manifest())


if __name__ == "__main__":
    unittest.main()
