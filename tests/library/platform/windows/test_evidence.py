"""Disk-only contract tests. These fixtures must never count as desktop evidence."""

import json
import tempfile
import unittest
from pathlib import Path, PureWindowsPath
from unittest.mock import Mock, patch

import evidence as ev
import verify


def write(path, data):
    path.write_text(json.dumps(data), encoding="utf-8")


def costs(frame):
    return (f"sdkCalls={8*frame} batched={3*frame} copiedBytes={24*frame} "
            f"gc0=0 gc1=0 gc2=0 managedBytes=0 batchFrequency=100 callbackFrequency=100 "
            f"emptyTicks={frame} singleTicks={frame*2} batchTicks={frame*3} "
            f"callbackTicks={max(frame-1, 0)}")


def fixture(directory, package, identity):
    lines, samples, steps = [], [], []
    managed = int(identity["mode"] == "managed")
    start = "WIN_START backend=d3d12 vendor=4318 device=9346 pid=10 id=1 runtimeGeneration=1"
    lines.append(start + f" mode={identity['mode']} profile={identity['profile']} vm={managed} "
                 f"build={identity['hostBuild']} languageBuild={identity['languageBuild']} "
                 f"abi={1 if identity['profile'] == 'development' else 3}")
    generation = frame = serial = 0
    epoch = mount = 1
    active = 0
    first_use = 1

    def draw(desired, edges):
        nonlocal frame
        frame += 1
        common = (f"frame={frame} present={frame} width={w} height={h} version={active} "
                  f"generation={generation} submission={frame} mount={mount} elapsedNs=0")
        rgb = ev.expected_color(identity, active)
        lines.append(f"WIN_PRESENT {common} desired={desired} device=1 event={i + 1} "
                     f"r={rgb[0]} g={rgb[1]} b=0 a=255 id=1 runtimeGeneration=1 "
                     f"records=1 target=1 nowNs={frame * 20} doneNs={frame * 20 + 10} "
                     f"first={first_use} effective={first_use if active == desired else 0} "
                     f"edges={edges} build={'b' * 64} revision={identity['revisions'][active]}")
        samples.append(f"WIN_SAMPLE {common} tickNs=10 cpuCycles=100 gpuNs=unavailable "
                       f"readback=1 {costs(frame)}")

    for i, (action, size, version) in enumerate(ev.STEPS):
        w, h = size
        step = {"action": action, "beginNs": 100 * i, "endNs": 100 * i + 99}
        if action in ev.INPUTS:
            serial += 1
            x, y = (w // 2, h // 2) if ev.INPUTS[action] else (0, 0)
            lines.append(f"WIN_INPUT action={action} code={ev.INPUTS[action]} serial={serial} "
                         f"status=0 x={x} y={y} generation={epoch} event={i + 1} ns={frame * 20} "
                         f"width={w} height={h} dpi=96")
            lines.append(f"WIN_RECEIPT serial={serial} frame={frame + 1} result=game "
                         "id=1 runtimeGeneration=1")
            draw(active if version is None else version, 1)
        if action == "minimize":
            epoch += 1
            lines.extend(("WIN_FOCUS focused=0 suspended=1 message=8",
                          "WIN_CANCEL pressed=1 captured=1 pressedMask=1 capturedMask=2 "
                          f"clearedPressed=0 clearedCaptured=0 generation={epoch}",
                          f"WIN_SIZE minimized=1 present={frame} submitted={frame}"))
            step["iconic"] = True
        if action in ("boot", "resize", "restore"):
            generation += 1
            lines.append(f"WIN_SIZE minimized=0 width={w} height={h} present={frame} submitted={frame}")
            if action in ("boot", "restore"):
                lines.append("WIN_FOCUS focused=1 suspended=0 message=7")
            if action != "boot":
                lines.append(f"WIN_SURFACE action=resize generation={generation} width={w} height={h} "
                             f"deviceBefore=1 deviceAfter=1 present={frame} status=0")
        if version is not None:
            if version != active:
                mount += 1
                active = version
                first_use = frame + 1
            draw(version, 0)
            path = directory / f"{i:02}.ppm"
            path.write_bytes(ev.PPM + bytes(ev.expected_color(identity, active)) * 9)
            metric = {"pid": 10, "timeNs": 100 * i + 50, "userNs": i, "kernelNs": i,
                      "workingBytes": 500, "peakWorkingBytes": 600, "privateBytes": 400}
            if action == "boot":
                metric["machine"] = metric["nativeMachine"] = 0x8664
                metric["modules"] = {"novagame.exe": str(package / "app" / "NovaGame.exe"),
                                     "dxgi.dll": "dxgi.dll", "d3d12.dll": "d3d12.dll"}
                if managed:
                    metric["modules"]["coreclr.dll"] = str(next(
                        (package / "app" / "dotnet").rglob("coreclr.dll")))
            if action in ("boot", "restore"):
                step["query"] = ([0x4E4F5601, frame, 0, 0]
                                 if identity["profile"] == "development" else [0, 0, 0, 0])
            step.update(frame=frame, present=frame, dpi=96, sha256=ev.digest(path),
                        observedNs=100 * i + 45, metric=metric)
        if action == "close":
            lines.append("WIN_FOCUS focused=0 suspended=1 message=16")
            lines.extend(samples)
            lines.append(f"WIN_STOP ok=1 released=1 {costs(frame)} sourceReferences=0 "
                         f"frames={frame} vm={managed} closed=1 open=0 run=0 stop=0 "
                         f"samples={frame} dropped=0 inputs={serial} receipts={serial} "
                         f"callbacks={frame - 1} settled={frame} cancelled=1")
        step["endLine"] = len(lines)
        steps.append(step)
    (directory / "stderr.log").write_bytes(b"")
    (directory / "stdout.log").write_text("\n".join(lines) + "\n", encoding="ascii")
    trace = {"steps": steps, "pid": 10, "hwnd": 22, "launchNs": 0, "returncode": 0,
             "package": identity, "stderr.log": ev.digest(directory / "stderr.log"),
             "stdout.log": ev.digest(directory / "stdout.log")}
    write(directory / "trace.json", trace)
    return trace


class Offline(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = Path(tmp.name)
        self.deploy("native", "development")

    def deploy(self, mode, profile):
        self.package = self.directory / f"package-{mode}-{profile}"
        self.app = self.package / "app"
        files = {}
        names = ["NovaGame.exe", "p/catalog.json", "q/catalog.json"]
        runtime = None
        if mode == "managed":
            runtime = {"mode": "app-local-jit", "version": "10.0.1",
                       "hostfxr": "dotnet/host/fxr/10.0.1/hostfxr.dll"}
            names += ["Game.dll", "Game.deps.json", "Game.runtimeconfig.json", runtime["hostfxr"],
                      "dotnet/shared/Microsoft.NETCore.App/10.0.1/coreclr.dll"]
        for name in names:
            path = self.app / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(name.encode("ascii"))
            files[name] = ev.digest(path)
        for name in ("p", "q"):
            key = f"{name}/delivery.json"
            revision = files[f"{name}/catalog.json"]
            delivery = {"target": "windows", "profile": profile, "catalog": {"sha256": revision},
                        "contentRevision": revision, "buildId": "b" * 64}
            if profile == "development":
                source = f"{name}/sources.json"
                write(self.app / source, {"buildId": "b" * 64, "contentRevision": revision})
                files[source] = ev.digest(self.app / source)
                delivery["sourceMap"] = {"file": "sources.json", "sha256": files[source]}
            write(self.app / key, delivery)
            files[key] = ev.digest(self.app / key)
        self.receipt = self.package / "receipt.json"
        write(self.receipt, {"target": "windows", "entry": "NovaGame.exe",
                             "profile": profile, "language": mode, "buildId": "a" * 64,
                             "runtime": runtime, "linked": True, "backend": "d3d12",
                             "languageBuildId": "c" * 64, "sdkBuildId": "c" * 64, "files": files})
        self.pin = ev.digest(self.receipt)
        self.identity = ev.unpack(self.package, self.pin)
        self.trace = fixture(self.directory, self.package, self.identity)

    def review(self):
        return ev.review(self.directory, self.package, self.identity)

    def test_complete(self):
        report = self.review()
        self.assertEqual(report["timing"]["gpuNs"]["status"], "unavailable")
        self.assertEqual(report["sdkTiming"]["emptyNs"]["p50"], 10_000_000)
        self.assertEqual(report["sdkTiming"]["batchNs"]["p95"], 30_000_000)
        self.assertEqual(report["sdkTiming"]["callbackNs"]["samples"], report["frameCount"] - 1)
        self.assertEqual(report["observed"][-1]["version"], 0)
        self.assertEqual(report["observed"][-1]["width"], 640)
        self.assertEqual(report["observed"][4]["width"], 800)

    def test_single_revision_receipt_is_not_a_switching_run(self):
        for item in (self.app / "q").iterdir():
            item.unlink()
        (self.app / "q").rmdir()
        data = ev.load(self.receipt)
        base = self.app / "p"
        delivery = ev.load(base / "delivery.json")
        startup = base / "startup.pack"
        startup.write_bytes(b"fixture")
        packs = {"startup": {"file": startup.name, "size": startup.stat().st_size, "sha256": ev.digest(startup)}}
        write(base / "catalog.json", {"packs": packs})
        revision = ev.digest(base / "catalog.json")
        delivery.update(packs=packs, compatibility="d" * 64, contentRevision=revision, catalog={"sha256": revision})
        write(base / "sources.json", {"buildId": delivery["buildId"], "contentRevision": revision})
        delivery["sourceMap"]["sha256"] = ev.digest(base / "sources.json")
        write(base / "delivery.json", delivery)
        data["content"] = {"p": dict(delivery=ev.digest(base / "delivery.json"),
                                     buildId=delivery["buildId"], contentRevision=revision,
                                     compatibility=delivery["compatibility"])}
        data["inputs"] = {"content": data["content"]}

        def repin():
            data["files"] = {f.relative_to(self.app).as_posix(): ev.digest(f)
                             for f in self.app.rglob("*") if f.is_file()}
            write(self.receipt, data)
            return ev.digest(self.receipt)

        pin = repin()
        identity = ev.unpack(self.package, pin)
        self.assertEqual(identity["revisions"], [revision])
        self.assertEqual(identity["purpose"], "single-revision")
        options = Mock(package=self.package, pin=pin, out=self.directory / "live", replay=None,
                       captured_package=None, report_pin=None, variant_half=False)
        with patch.object(verify, "Desktop") as desktop, self.assertRaisesRegex(ValueError, "two revisions"):
            verify.run(options)
        desktop.assert_not_called()
        self.assertFalse(options.out.exists())

        data["inputs"]["content"] = {}
        with self.assertRaisesRegex(ValueError, "content"):
            ev.unpack(self.package, repin())
        data["inputs"]["content"] = data["content"]
        (self.app / "q").mkdir()
        with self.assertRaisesRegex(ValueError, "content"):
            ev.unpack(self.package, repin())
        (self.app / "q").rmdir()
        (base / "onDemand.pack").touch()
        with self.assertRaisesRegex(ValueError, "pack"):
            ev.unpack(self.package, repin())
        (base / "onDemand.pack").unlink()
        startup.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "pack"):
            ev.unpack(self.package, repin())
        startup.unlink()
        with self.assertRaisesRegex(ValueError, "pack"):
            ev.unpack(self.package, repin())

    def test_managed_profiles(self):
        for profile in ("development", "shipping"):
            with self.subTest(profile=profile):
                self.deploy("managed", profile)
                self.review()

    def test_separate_half_opacity_diagnostic(self):
        with self.assertRaisesRegex(ValueError, "managed development"):
            ev.unpack(self.package, self.pin, True)
        self.deploy("managed", "shipping")
        with self.assertRaisesRegex(ValueError, "managed development"):
            ev.unpack(self.package, self.pin, True)
        self.deploy("managed", "development")
        full = self.identity
        self.identity = ev.unpack(self.package, self.pin, True)
        self.assertEqual(self.identity["purpose"], "half-opacity-diagnostic")
        self.assertEqual(ev.expected_color(self.identity, 0), (128, 0, 0))
        self.assertEqual(ev.expected_color(self.identity, 1), (0, 128, 0))
        with self.assertRaisesRegex(ValueError, "wrong/failed process"):
            self.review()
        fixture(self.directory, self.package, self.identity)
        self.review()
        with self.assertRaisesRegex(ValueError, "wrong/failed process"):
            ev.review(self.directory, self.package, full)

    def test_shipping_isolation(self):
        self.deploy("native", "shipping")
        self.review()
        self.trace["steps"][9]["query"][1] = 100
        write(self.directory / "trace.json", self.trace)
        with self.assertRaisesRegex(ValueError, "shipping"):
            self.review()

    def test_stale_development_reply(self):
        self.trace["steps"][9]["query"] = self.trace["steps"][0]["query"]
        write(self.directory / "trace.json", self.trace)
        with self.assertRaisesRegex(ValueError, "development"):
            self.review()

    def test_bad_package(self):
        with self.assertRaises(ValueError):
            ev.unpack(self.package, self.pin.upper())
        (self.app / "p/catalog.json").write_bytes(b"broken")
        with self.assertRaisesRegex(ValueError, "deployed"):
            ev.unpack(self.package, self.pin)

    def test_extra_file(self):
        (self.app / "coreclr.dll").touch()
        with self.assertRaisesRegex(ValueError, "deployed"):
            ev.unpack(self.package, self.pin)

    def test_intermediate_frame_is_not_feedback(self):
        self.assertIsNone(ev.ready([ev.parse("WIN_PRESENT width=640 height=360 "
                                              "version=0 desired=1")], "resize", ev.INITIAL, 1))

    def test_misleading_desktop_pixel(self):
        patch = self.directory / "01.ppm"
        patch.write_bytes(ev.PPM + b"\xff\x00\x00" * 9)
        self.trace["steps"][1]["sha256"] = ev.digest(patch)
        write(self.directory / "trace.json", self.trace)
        with self.assertRaisesRegex(ValueError, "desktop center"):
            self.review()

    def test_corruption_with_recomputed_log_hash(self):
        path = self.directory / "stdout.log"
        original = path.read_text(encoding="ascii")
        for before, after in (
            ("pressed=1", "pressed=0"), ("focused=0", "focused=1"), ("result=game", "result=ui"),
            ("status=0", "status=1"), ("generation=2", "generation=1"),
            ("r=0 g=255", "r=255 g=0"), ("x=400", "x=399"), ("submitted=12", "submitted=13"),
            ("released=1", "released=0"), ("sdkCalls=8", "sdkCalls=0"),
            ("vendor=4318 device=9346", "vendor=5140 device=140"),
            ("WIN_SAMPLE frame=1", "WIN_SAMPLE frame=2"), ("clearedCaptured=0", "clearedCaptured=1"),
            ("abi=1", "abi=3"), ("runtimeGeneration=1", "runtimeGeneration=9"),
            ("first=3", "first=1"), ("effective=3", "effective=2"),
            ("message=8", "message=5"), ("message=16", "message=5"), ("deviceBefore=1", "deviceBefore=2"),
            ("edges=1", "edges=0"), ("dropped=0", "dropped=1"), ("vm=0", "vm=1"),
            ("sourceReferences=0", "sourceReferences=1"), ("revision=", "revision=2"),
            ("cancelled=1", "cancelled=2"), ("callbackTicks=0", "callbackTicks=9"),
            ("emptyTicks=1", "emptyTicks=4"), ("singleTicks=2", "singleTicks=8"),
            ("batchFrequency=100", "batchFrequency=99"), ("copiedBytes=24", "copiedBytes=25"),
        ):
            with self.subTest(before=before):
                self.assertIn(before, original)
                path.write_text(original.replace(before, after, 1), encoding="ascii")
                self.trace["stdout.log"] = ev.digest(path)
                write(self.directory / "trace.json", self.trace)
                with self.assertRaises(ValueError):
                    self.review()

    def test_module_identity(self):
        modules = self.trace["steps"][0]["metric"]["modules"]
        with self.assertRaisesRegex(ValueError, "CoreCLR"):
            ev.check_modules(self.app, "managed", modules)
        modules["coreclr.dll"] = str(self.directory / "coreclr.dll")
        for mode in ("native", "managed"):
            with self.assertRaisesRegex(ValueError, "runtime source"):
                ev.check_modules(self.app, mode, modules)

    def test_relocated_offline_package_replays_without_accessing_original_paths(self):
        self.deploy("managed", "shipping")
        old = PureWindowsPath("W:/已移除 目录/production")
        modules = self.trace["steps"][0]["metric"]["modules"]
        for name in ("novagame.exe", "coreclr.dll"):
            modules[name] = str(old / Path(modules[name]).relative_to(self.package))
        write(self.directory / "trace.json", self.trace)
        with self.assertRaisesRegex(ValueError, "wrong running image"):
            self.review()
        result = ev.review(self.directory, self.package, self.identity, captured_package=old)
        self.assertEqual(result["trace"], ev.digest(self.directory / "trace.json"))
        for path in (old / "app" / "dotnet" / ".." / "coreclr.dll",
                     old / "app" / "dotnet" / "shared" / "Microsoft.NETCore.App" / "10.0.2" / "coreclr.dll",
                     self.app / "dotnet" / "shared" / "Microsoft.NETCore.App" / "10.0.1" / "coreclr.dll"):
            modules["coreclr.dll"] = str(path)
            write(self.directory / "trace.json", self.trace)
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, "runtime"):
                ev.review(self.directory, self.package, self.identity, captured_package=old)

    def test_relocation_binds_report_to_capture_environment_and_command(self):
        old = PureWindowsPath("W:/历史 目录/game")
        report = self.directory / "report.json"
        environment = self.directory / "environment.json"
        argv = ["verify.py", "--package", str(old), "--pin", self.pin, "--out", "W:/test"]
        write(environment, {"argv": argv})
        write(report, {"environment": ev.digest(environment)})
        frozen = ev.digest(report)
        verify.check_relocation(self.directory, old, frozen, self.pin, False)
        for original, digest, pin, half in (
            (old / "other", frozen, self.pin, False), (old / "..", frozen, self.pin, False),
            (PureWindowsPath("game"), frozen, self.pin, False), (old, "0" * 64, self.pin, False),
            (old, frozen, "1" * 64, False), (old, frozen, self.pin, True),
        ):
            with self.subTest(original=original, digest=digest, pin=pin, half=half), self.assertRaises(ValueError):
                verify.check_relocation(self.directory, original, digest, pin, half)
        write(environment, {"argv": argv + ["--package", str(old)]})
        with self.assertRaisesRegex(ValueError, "environment"):
            verify.check_relocation(self.directory, old, frozen, self.pin, False)
        write(report, {"environment": ev.digest(environment)})
        with self.assertRaisesRegex(ValueError, "capture option"):
            verify.check_relocation(self.directory, old, ev.digest(report), self.pin, False)

    def test_timer_resolution_is_not_missing_data(self):
        rows = [ev.parse(line) for line in (self.directory / "stdout.log").read_text().splitlines()]
        samples, stop = ev.select(rows, "SAMPLE"), ev.one(rows, "STOP")
        for sample in samples + [stop]:
            sample["callbackTicks"] = "0"
        timing = ev.sdk_costs(samples, stop)["callbackNs"]
        self.assertEqual(timing["zeros"], len(samples) - 1)
        self.assertEqual(timing["samples"], len(samples) - 1)

    def test_controlled_message_target(self):
        api = verify.Desktop.__new__(verify.Desktop)
        api.owned = Mock(return_value=False)
        api.focused = Mock(return_value=True)
        api.size = Mock(return_value=ev.LARGE)
        api.post = Mock(return_value=True)
        with self.assertRaisesRegex(ValueError, "gone"):
            api.action(1, 2, "capture", ev.LARGE)
        api.owned.return_value = True
        api.focused.return_value = False
        with self.assertRaisesRegex(ValueError, "foreground"):
            api.action(1, 2, "capture", ev.LARGE)
        api.post.assert_not_called()
        api.focused.return_value = True
        api.action(1, 2, "capture", ev.LARGE)
        api.post.assert_called_once_with(1, 0x0201, 1, (225 << 16) | 400)

    def test_occlusion_releases_dc(self):
        api = verify.Desktop.__new__(verify.Desktop)
        api.focused = Mock(return_value=True)
        api.size = Mock(return_value=ev.INITIAL)
        api.screen = Mock(return_value=True)
        api.flush = Mock(return_value=0)
        api.window = Mock(side_effect=[1, 1, 99])
        api.dc = Mock(return_value=5)
        api.release = Mock()
        api.pixel = Mock(return_value=255)
        self.assertIsNone(api.capture(1, 2, ev.INITIAL))
        self.assertEqual(api.pixel.call_count, 2)
        api.release.assert_called_once_with(None, 5)

    def test_capture_and_replay_files(self):
        # Feed the observer exactly one flushed log segment per input. No OS
        # entry point or package program may be used by this contract test.
        child = Mock(pid=10, returncode=None)
        child.poll.side_effect = lambda: child.returncode
        api = Mock()
        api.lookup.return_value = 22
        source = (self.directory / "stdout.log").read_bytes().splitlines(keepends=True)
        steps = self.trace["steps"]
        output = self.directory / "offline"

        def supply(i):
            begin = 0 if not i else steps[i-1]["endLine"]
            current = steps[i]
            child.stream.writelines(source[begin:current["endLine"]])
            child.stream.flush()
            if "metric" in current:
                observed = (self.directory / f"{i:02}.ppm").read_bytes()
                api.capture.return_value = observed[len(ev.PPM):], [400, 225], 96
                api.query.return_value = current.get("query")
                api.measure.side_effect = lambda *args, **kwargs: {
                    **current["metric"], "timeNs": verify.perf_counter_ns()}
            if current["action"] == "close":
                child.returncode = 0

        def launch(argv, **kwargs):
            self.assertEqual(argv, [str(self.app / "NovaGame.exe")])
            self.assertFalse(list(kwargs["cwd"].iterdir()))
            child.stream = kwargs["stdout"]
            child.returncode = None
            sequence = iter(range(1, len(steps)))
            api.action.side_effect = lambda *args: supply(next(sequence))
            supply(0)
            return child

        with patch.object(verify.subprocess, "Popen", side_effect=launch), \
                patch.object(verify.subprocess, "CREATE_NO_WINDOW", 0, create=True):
            verify.exercise(api, output, self.package, self.identity)
        expected = self.review()
        actual = ev.review(output, self.package, self.identity)
        for key in ("observed", "sdkTiming", "timing", "game", "session"):
            self.assertEqual(actual[key], expected[key])
        with (output / "stdout.log").open("ab") as log:
            log.write(b"extra")
        with self.assertRaisesRegex(ValueError, "changed stdout"):
            ev.review(output, self.package, self.identity)

    def test_sdk_mismatch_before_launch(self):
        original = ev.load(self.receipt)
        original["sdkBuildId"] = "e" * 64
        write(self.receipt, original)
        with self.assertRaisesRegex(ValueError, "SDK build"):
            ev.unpack(self.package, ev.digest(self.receipt))

    def test_map_disagrees_with_content(self):
        delivery = self.app / "q/delivery.json"
        changed = ev.load(delivery)
        changed["sourceMap"]["sha256"] = "c" * 64
        write(delivery, changed)
        receipt = ev.load(self.receipt)
        receipt["files"]["q/delivery.json"] = ev.digest(delivery)
        write(self.receipt, receipt)
        with self.assertRaisesRegex(ValueError, "source map hash"):
            ev.unpack(self.package, ev.digest(self.receipt))

    def test_duplicate_keys(self):
        with self.assertRaisesRegex(ValueError, "duplicate"):
            ev.parse("WIN_STOP ok=1 ok=0")
        self.receipt.write_text('{"entry": "one", "entry": "two"}', encoding="ascii")
        with self.assertRaisesRegex(ValueError, "duplicate"):
            ev.unpack(self.package, ev.digest(self.receipt))


if __name__ == "__main__":
    unittest.main()
