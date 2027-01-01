"""Small, synthetic CPU-only records. These do not stand in for a driver replay."""
from datetime import datetime, timedelta, timezone
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from copy import deepcopy

import aggregate as a


def save(path, obj):
    path.parent.mkdir(exist_ok=True, parents=True)
    data = a.encode(obj)
    path.write_bytes(data)
    return a.pin(data)


def stream(ms):
    return dict(samples=2, intervals=1, observedMs=17, uncoveredMs=ms-17, edgeMs=ms-17,
                breakMs=0, maxUncoveredMs=ms-17, p50Ms=17, p95Ms=17, p99Ms=17, maxMs=17,
                excludedPairs=0, fps=2000/ms, dropped=0)


class Trial(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.index, self.out = self.root / "index.json", self.root / "summary"
        self.items = []
        self.matrix = {g.capitalize(): {p: dict(aManifestPin=a.pin(a.encode({})), manifestPin="b", app=g)
                                      for p in ("pack", "preview")} for g in ("starfall", "starport")}
        self.receipt = dict(entries=[dict(package=dict(name="Starport", profile=p), build=dict(pin=p))
                                     for p in ("preview", "pack")])
        self.public = dict(sdkPin="sdk", trustPin="trust", matrixPin=a.pin(a.encode(self.matrix)),
                           receiptPin=a.pin(a.encode(self.receipt)))

    def generate(self, route="fall_pack", version="A", window="budget", tweak=None, scaled=False):
        game, profile = a.ROUTES[route]
        seq = len(self.items)
        out = self.root / str(seq)
        inv = {}

        def store(name, obj):
            inv[name] = save(out / name, obj)
            return inv[name]

        pub = store("public.json", self.public)
        store("matrix.json", self.matrix)
        store("receipt.json", self.receipt)
        inputs = dict(application=game, profile=profile, sdkPin="sdk", trustPin="trust", baselinePin="baseline",
                      A=dict(modulePin="a", manifestPin=store("manifest.json", {})),
                      B=dict(modulePin="b", manifestPin="b"), exePin="exe", hostPin="host")
        plan = dict(app=game, route=route, version=version, oracle={}, publicPin=pub, inputs=inputs)

        def capture(folder, i, life):
            pid = seq*100 + i
            t = datetime(2027, 1, 1, tzinfo=timezone.utc) + timedelta(hours=pid)
            end = t + timedelta(seconds=life)
            h = dict(application=game, profile=profile, version=version, pid=pid,
                     manifestSha256=inputs[version]["manifestPin"], moduleSha256=version.lower(),
                     generation=0 if version == "A" else 3 if folder.isdigit() else 2,
                     recovery=None, startUtc=t.isoformat())
            trace = dict(start=i*10, end=i*10+life, ready=1, closeTime=life, app=game, pid=pid, health=h,
                         startedUtc=t.isoformat(), endedUtc=end.isoformat(), ok=True, exitCode=0,
                         canvas=[1, 1], size=[1, 1], divisor=1, dpi=120, clock="clock", input="input",
                         capture="window", focusMode="restore",
                         steps=[dict(start=2, time=2, op="down", name="go"),
                                dict(start=life-1, time=life-1, op="up", name="end")])
            store(folder + "/health.json", h)
            digest = store(folder + "/capture.json", trace)
            return trace, dict(capturePin=digest, birth=h["startUtc"], pid=pid, local="local",
                               start=trace["start"], end=trace["end"], visible=dict(feedback=i*10+1),
                               timing=dict(coldStartMs=1000, inputToFeedbackMs=1, firstCorrectMs=1),
                               counters=dict(peakWorkingSetBytes=1, peakCommitBytes=1))

        if window == "boot":
            if version == "B":
                plan["confirmation"] = capture("confirm", 0, 3)[1]
            rows = [capture(f"{i:02}", i, 3)[1] for i in range(1, 21)]
            metrics = {k: dict.fromkeys(("min", "max", "mean", "p50", "p95", "p99"), v)
                       for k, v in (rows[0]["timing"] | rows[0]["counters"]).items()}
            data = dict(plan, schema="nova.play.desktop.boot.v1", ok=True, runs=20, rows=rows,
                        summary=dict(complete=True, requested=20, observed=20, slowest=1, metrics=metrics),
                        cache="uncontrolled")
        else:
            warm, length = (30, 120) if window == "budget" else (0, 1800)
            begin, end = 2+warm, 2+warm+length
            trace, _ = capture("play", 0, end+1)
            plan.update(schema="nova.play.desktop.soak.v1", kind="release", original=inputs,
                        probePin=None, output=False, window=window)
            store("plan.json", plan)
            ms = length*1000
            scope = dict(durationMs=ms, presentCall=stream(ms), osDisplay=None, output=None,
                         process=stream(ms), gpu=stream(ms), runtime=stream(ms))
            perf = dict(schema="nova.soak.metrics.v1", wall=scope, foreground=scope,
                        physicalDisplay=None, pins={"play/capture.json": inv["play/capture.json"]},
                        windowNs=[begin*10**9, end*10**9], foregroundNs=[[begin*10**9, end*10**9]],
                        nonForegroundMs=0, suspensionMs=0, board={}, outputObserver=None,
                        presentMonError=None, game=game, profile=profile, version=version, divisor=1, pid=trace["pid"])
            if scaled:
                modules = {"starport.exe": "exe", "nova.desktop.dll": "host", "novasurface.dll": "surface"}
                trace.update(canvas=[1080, 1800], size=[540, 900], divisor=2, profile=profile,
                             schema="nova.play.player.v1", argv=["starport\\Starport.exe"],
                             exePin="exe", modulePin="a", manifestPin=inputs["A"]["manifestPin"],
                             observations=[dict(modulePins=modules)])
                trace["health"]["baselineSha256"] = "baseline"
                plan["visible"] = dict(buildPin=profile, pixelsPin="pixels")
                binding = dict(**plan["visible"], hostPin="host", baselinePin="baseline", surfacePin="surface",
                               business=dict(version=version, **inputs[version]),
                               pixels=dict(pin="pixels", frames=3, checked=3*540*900, differences=0,
                                           **{profile: profile}))
                screen = dict(visible=binding, pid=trace["pid"], version=version)
                if profile == "preview":
                    trace.update(schema="nova.play.realtime-preview.v1")
                    screen.update(profile=profile, playerSchema=trace["schema"])
                    modules["novadirectpreview.dll"] = binding["directPreviewPin"] = "direct"
                    binding["pixels"].update(surface="surface", directPreview="direct")
                store("plan.json", plan)
                store("play/health.json", trace["health"])
                perf["pins"]["play/capture.json"] = store("play/capture.json", trace)
                perf["pins"]["display/report.json"] = store("display/report.json", screen)
                perf.update(divisor=2, visible=binding)
                scope["osDisplay"] = stream(ms)
            result = dict(plan=plan, performance=perf, period=dict(start=2, end=end, warmup=warm, duration=length),
                          workload=dict(cycles=1, rounds=[{}], restores=1, captures=1, taps=1, pauses=[{}],
                                        foreground=[dict(start=begin, end=end)]),
                          health=trace["health"], detailed=None,
                          processExit=dict(exitCode=0, pid=trace["pid"], peakCommitBytes=2, peakWorkingSetBytes=1))
            data = dict(result=result)
        if tweak:
            tweak(data)
        path = out / "report.json"
        self.items.append(dict(report=path.relative_to(self.root).as_posix(), pin=save(path, dict(data, inventory=inv))))

    def run_index(self, partial=True, verify=None):
        save(self.index, dict(publicPin=a.pin(a.encode(self.public)), reports=self.items))
        return a.run(self.index, self.out, partial, verify)

    def test_complete_and_replay(self):
        for route in a.ROUTES:
            for version in ("A", "B"):
                for k, n in a.NEED.items():
                    for _ in range(n):
                        self.generate(route, version, k)
        receipt = self.run_index(False)
        self.assertTrue(receipt["completeMatrix"])
        self.assertEqual(receipt, self.run_index(False, receipt["comparisonPin"]))
        groups = a.parse((self.out / "comparison.json").read_bytes())["matrix"]
        self.assertEqual(len(groups), 8)
        self.assertEqual(groups[0]["budgetRange"]["presentCall.p99Ms"]["median"], 17)
        self.assertNotIn("osDisplay.p99Ms", groups[0]["budgetRange"])
        (self.out / "comparison.md").write_bytes(b"altered")
        with self.assertRaisesRegex(ValueError, "comparison mismatch"):
            self.run_index(False, receipt["comparisonPin"])

    def test_missing(self):
        self.generate()
        with self.assertRaisesRegex(ValueError, "incomplete 40"):
            self.run_index(False)
        self.assertFalse(self.run_index()["completeMatrix"])

    def test_replay_pinned_index_before_writing(self):
        self.generate(window="boot")
        self.generate(route="port_play", version="B", scaled=True)
        digest = save(self.index, dict(publicPin=a.pin(a.encode(self.public)), reports=self.items))
        seen = []

        def record(path, row):
            seen.append((path.name, row["window"], row["reportPin"]))

        with self.assertRaisesRegex(ValueError, "index pin"):
            a.run(self.index, self.out, True, index_pin="0"*64, replay=record)
        self.assertFalse(self.out.exists())
        self.assertEqual(seen, [])
        got = a.run(self.index, self.out, True, index_pin=digest, replay=record)
        self.assertEqual(seen, [("report.json", kind, item["pin"])
                                for kind, item in zip(("boot", "budget"), self.items)])
        self.assertEqual(got, a.run(self.index, self.out, True, got["comparisonPin"]))

    def test_original_replay_drivers_and_profile(self):
        folders = {name: [self.root / (name + suffix) for suffix in ("-build", "-pixels")]
                   for name in ("pack", "preview")}
        for paths in folders.values():
            for path in paths:
                path.mkdir()
        for route, window, profile in (("port_play", "boot", None), ("fall_pack", "soak", None),
                                       ("port_pack", "budget", "pack"), ("port_play", "soak", "preview")):
            with self.subTest(route=route, window=window), patch.object(a.subprocess, "run") as proc:
                row = dict(route=route, version="A", window=window, reportPin="1"*64)
                if profile:
                    row["visibleProof"] = dict(buildPin="2"*64, pixelsPin="3"*64)
                boot = window == "boot"
                reply = dict(route=route, version="A", pin=row["reportPin"])
                reply["ok" if boot else "verified"] = True
                proc.return_value.returncode = 0
                proc.return_value.stdout = a.encode(reply)
                a.replay_report(self.root / "report.json", row, self.root, folders)
                cmd = proc.call_args.args[0]
                self.assertEqual(Path(cmd[cmd.index("replay")-1]).parent.name, "boot_times" if boot else "soak")
                self.assertNotIn("live", cmd)
                self.assertEqual("--oracle" in cmd, not boot)
                self.assertEqual("--visible-build" in cmd, bool(profile))
                if profile:
                    self.assertEqual(cmd[-8:], ["--visible-build", str(folders[profile][0]),
                                                "--build-pin", "2"*64, "--pixels", str(folders[profile][1]),
                                                "--pixels-pin", "3"*64])

    def test_driver_failure_and_wrong_receipt(self):
        self.generate()
        save(self.index, dict(publicPin=a.pin(a.encode(self.public)), reports=self.items))

        def replay(path, row):
            a.replay_report(path, row, self.root, {})

        with patch.object(a.subprocess, "run") as proc:
            proc.return_value.returncode = 5
            with self.assertRaisesRegex(ValueError, "replay exited"):
                a.run(self.index, self.out, True, replay=replay)
            proc.return_value.returncode = 0
            proc.return_value.stdout = a.encode(dict(verified=True, route="fall_pack", version="A", pin="0"*64))
            with self.assertRaisesRegex(ValueError, "did not verify"):
                a.run(self.index, self.out, True, replay=replay)
        self.assertFalse(self.out.exists())

    def test_missing_replay_inputs(self):
        row = dict(route="port_play", version="B", window="budget", reportPin="1"*64,
                   visibleProof=dict(buildPin="2"*64, pixelsPin="3"*64))
        with self.assertRaisesRegex(ValueError, "--oracle"):
            a.replay_report(self.index, row, None, {})
        with self.assertRaisesRegex(ValueError, "--visible-preview"):
            a.replay_report(self.index, row, self.root, dict(pack=[self.root, self.root]))

    def test_mixed_inputs(self):
        self.generate()
        self.items[0]["pin"] = "0"*64
        with self.assertRaisesRegex(ValueError, "pin"):
            self.run_index()

    def test_mixed_public(self):
        self.generate()
        self.public["sdkPin"] = "different"
        with self.assertRaisesRegex(ValueError, "batch"):
            self.run_index()

    def test_diagnostic(self):
        self.generate(tweak=lambda d: d["result"]["plan"].update(kind="diagnostic"))
        with self.assertRaises(ValueError):
            self.run_index()

    def test_short_boot(self):
        self.generate(window="boot", tweak=lambda d: d["rows"].pop())
        with self.assertRaisesRegex(ValueError, "incomplete boot"):
            self.run_index()

    def test_overlap_under_new_pin(self):
        self.generate()
        original = self.root / self.items[0]["report"]
        copy = self.root / "copy"
        from shutil import copytree
        copytree(original.parent, copy)
        changed = a.parse(original.read_bytes()) | dict(comment="same process")
        self.items.append(dict(report="copy/report.json", pin=save(copy / "report.json", changed)))
        with self.assertRaisesRegex(ValueError, "overlapping"):
            self.run_index()

    def test_duplicate(self):
        self.generate()
        self.items.append(self.items[0])
        with self.assertRaisesRegex(ValueError, "repeated"):
            self.run_index()

    def test_changed_raw(self):
        self.generate()
        save(self.root / "0/plan.json", {})
        with self.assertRaisesRegex(ValueError, "changed evidence"):
            self.run_index()

    def test_warmup(self):
        self.generate(tweak=lambda d: d["result"]["period"].update(warmup=0))
        with self.assertRaisesRegex(ValueError, "window"):
            self.run_index()

    def test_coverage(self):
        self.generate(tweak=lambda d: d["result"]["performance"]["wall"]["gpu"].update(edgeMs=0))
        with self.assertRaisesRegex(ValueError, "coverage"):
            self.run_index()

    def test_boot_wrong_business(self):
        self.generate(window="boot", tweak=lambda d: d.update(version="B", confirmation=d["rows"][0]))
        with self.assertRaises(ValueError):
            self.run_index()

    def test_different_load(self):
        self.generate()
        self.generate()
        self.generate(tweak=lambda d: d["result"]["workload"].update(taps=2))
        self.run_index()
        group = a.parse((self.out / "comparison.json").read_bytes())["matrix"][0]
        self.assertEqual(group["budgetDifferences"], ["workload"])
        self.assertFalse(group["budgetRange"])

    def test_scaled_pack_and_zero_argument_preview(self):
        for route in ("port_pack", "port_play"):
            for version in ("A", "B"):
                for _ in range(3):
                    self.generate(route, version, scaled=True)
        receipt = self.run_index()
        self.assertEqual(receipt, self.run_index(verify=receipt["comparisonPin"]))
        rows = a.parse((self.out / "comparison.json").read_bytes())["matrix"]
        for row in rows:
            if row["route"].startswith("port"):
                self.assertEqual(row["abDifferences"]["budget"], [])
                self.assertEqual(row["budgetRange"]["osDisplay.p99Ms"]["median"], 17)
        self.assertFalse(receipt["completeMatrix"])

    def test_mismatched_scaled_evidence(self):
        self.generate("port_play", "B", scaled=True)
        data = a.parse((self.root / "0/report.json").read_bytes())["result"]
        capture = a.parse((self.root / "0/play/capture.json").read_bytes())
        for field, change in (
                ("schema", lambda t, b: t.update(schema="nova.play.player.v1")),
                ("arguments", lambda t, b: t["argv"].append("--session")),
                ("A manifest", lambda t, b: t.update(manifestPin="b")),
                ("B manifest", lambda t, b: b["business"].update(manifestPin="a")),
                ("wrong pack", lambda t, b: b["pixels"].update(pack="pack")),
                ("missing preview", lambda t, b: b.pop("directPreviewPin")),
                ("surface", lambda t, b: b["pixels"].update(surface="different")),
                ("module", lambda t, b: t["observations"][0]["modulePins"].pop("novadirectpreview.dll")),
                ("pixel error", lambda t, b: b["pixels"].update(differences=1))):
            with self.subTest(field=field), self.assertRaises(ValueError):
                trace, perf = deepcopy(capture), deepcopy(data["performance"])
                change(trace, perf["visible"])

                def read(name):
                    value = a.parse((self.root / "0" / name).read_bytes())
                    if name == "display/report.json":
                        value["visible"] = perf["visible"]
                    return value

                a.scaled_binding(data["plan"], perf, trace, read)

    def test_unproven_scaled_display(self):
        self.generate("port_play", "A", scaled=True)
        path = self.root / self.items[0]["report"]
        data = a.parse(path.read_bytes())
        result = data["result"]
        result["plan"].pop("visible")
        result["performance"].pop("visible")
        data["inventory"]["plan.json"] = save(path.parent / "plan.json", result["plan"])
        self.items[0]["pin"] = save(path, data)
        with self.assertRaisesRegex(ValueError, "unverified display path"):
            self.run_index()
        # Historical scaled observations can still report calls without claiming OS display.
        for region in ("wall", "foreground"):
            result["performance"][region]["osDisplay"] = None
        screen = self.root / "0/display/report.json"
        original = a.parse(screen.read_bytes())
        original.pop("visible")
        stamp = save(screen, original)
        result["performance"]["pins"]["display/report.json"] = data["inventory"]["display/report.json"] = stamp
        self.items[0]["pin"] = save(path, data)
        self.run_index()
        groups = a.parse((self.out / "comparison.json").read_bytes())["matrix"]
        row, = [g for g in groups if g["route"] == "port_play" and g["version"] == "A"]
        self.assertIn("budget1/osDisplay", row["missingForegroundStreams"])
        self.assertIsNone(row["trials"]["budget"][0]["foreground"]["osDisplay"])
