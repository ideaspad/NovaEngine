"""PLROUND-02. Stage a signed Starport update while the zero-argument A player is running."""
import argparse
from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
import sys
from time import monotonic

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from flights import CANVAS, CASES, FLOW, read_flight, route, switch_prompt
from review import digest, verify_window
from scenarios import PINS, cards
from visual import ROOT, View, require

sys.path.insert(0, str(FLOW / "driver"))
import update

SCHEMA = "nova.starport.pack-update.v1"


def check_inputs(inputs, manifest_pin, trust_pin):
    update.verify_inputs(inputs)
    require(inputs["application"] == "starport" and inputs["profile"] == "pack"
            and inputs["trustPin"] == trust_pin and inputs["A"]["manifestPin"] == manifest_pin,
            "not the sealed Starport pack")


def _forced_window():
    from player_window import Window

    class InterruptedWindow(Window):
        armed = False

        def arm(self, frame):
            # Check the visible lock before stopping, then check it again
            # from the original buffered P6 in the independent replay.
            view = View(*CANVAS, frame.divisor)
            require(frame.size == view.size, "different client geometry")
            header = f"P6\n{frame.width} {frame.height}\n255\n".encode("ascii")
            view.inspect(header + frame.rgb, "en", False, "ground")
            switch_prompt(view, frame.rgb, "en", True)
            self.armed = True

        def _close(self):
            child = self._child
            if (not self.armed or "error" in self.trace or not self.trace["steps"]
                    or self.trace["steps"][-1]["name"] != "still-down"):
                return super()._close()
            # Terminate only the actual Popen child whose B health we just observed.
            if not (child is not None and child.poll() is None and self.hwnd and self._api.owned(self.hwnd, child.pid)
                    and child.pid == self.pid == self.trace["health"]["pid"]
                    and self.trace["health"]["version"] == "B" and child.args == [str(self.exe)]):
                super()._close()
                raise ValueError("could not identify interrupted player")
            self.trace.update(closeRequested=False, closeTime=monotonic(), forcedStop=True)
            child.kill()
            self.returncode = self.trace["exitCode"] = child.wait(timeout=10)
            require(self.returncode == 1, "expected a terminated Windows child")
    return InterruptedWindow


def operate(player, case, controls, stage):
    times = {}
    for event in route(case, controls):
        if event.after:
            player.until(times[event.after] + event.delay)
        elif event.delay:
            player.wait(event.delay)
        name = event.name
        if event.op == "capture":
            frame = player.read(name)
            if case == "staged" and name == "ground":
                stage()
            if case == "interrupted" and name == "still-down":
                player.arm(frame)
        elif event.op == "minimize":
            player.minimize()
        elif event.op in ("down", "up"):
            times[name] = getattr(player, event.op)(name, event.value)
        else:
            raise ValueError(event.op)


def check_process(trace, inputs, previous, ready):
    require(PureWindowsPath(trace["argv"][0]).name == "Starport.exe"
            and trace["health"]["application"] == "starport"
            and trace["exePin"] == inputs["exePin"] and trace["manifestPin"] == inputs["A"]["manifestPin"]
            and trace["modulePin"] == inputs["A"]["modulePin"], "wrong installation")
    require(all(sample["modulePins"].get("nova.desktop.dll") == inputs["hostPin"]
                for sample in trace["observations"]), "wrong loaded desktop host")
    if previous is not None:
        require(trace["start"] > previous["end"]
                and all(trace[k] == previous[k] for k in ("app", "local", "argv", "saveRoot"))
                and trace["cwd"] != previous["cwd"], "expected a fresh process on the same installation and save")
    if ready is not None:
        first, pause = trace["steps"][:2]
        require(first["name"] == "ground" and pause["op"] == "minimize"
                and first["buffered"] <= ready["beginNs"] / 1e9 <= ready["endNs"] / 1e9 <= pause["start"],
                "B must be staged during A, after the first captured frame and before suspension")


def evaluate(out, inputs, controls, manifest_pin, trust_pin, live=None):
    """Drive when live, then independently compute each result from its recorded files."""
    check_inputs(inputs, manifest_pin, trust_pin)
    if live:
        from player_window import Window

    result = dict(ok=True, schema=SCHEMA, task="PLROUND-02", inputs=inputs, oracle=PINS, cases={},
                  manifestPin=manifest_pin, trustPin=trust_pin)
    local = out / "player-data"
    saves = local / "Nova/starport/pack" if live else None
    previous = ready = None
    for case in CASES:
        version = "A" if case in ("baseline", "staged") else "B"
        first = case == "cold"
        expected = update.expected(inputs, version)
        folder = out / case
        journal = out / "records" / case
        if live:
            print(case, file=sys.stderr, flush=True)
            journal.mkdir(parents=True)
            live.check()
        if version == "B":
            before = update.snapshot(inputs, saves, journal, "before", live)
        if live:
            def stage():
                nonlocal ready
                ready = update.publish(inputs, saves, journal, live)

            cls = _forced_window() if case == "interrupted" else Window
            with cls(live.app, folder, CANVAS, local=local, expected_business=expected) as player:
                require(player.save_root == saves, "unexpected local game folder")
                operate(player, case, controls, stage)
            live.check()
        elif case == "staged":
            ready = update.publish(inputs, None, journal, None)
        if version == "B":
            after = update.snapshot(inputs, saves, journal, "after", live)
            update.verify_chain(inputs, ready, before, after, first=first)
            prior = ready if first else result["cases"]["cold"]["after"]
            require(prior["pin"] == before["pin"], "selection changed between processes")
        check = verify_window(folder, live.app if live else None, expected_business=expected,
                              expected_forced_stop=case == "interrupted")
        trace = json.loads((folder / "capture.json").read_bytes())
        check_process(trace, inputs, previous, ready if case == "staged" else None)
        health = update.health(inputs, folder, version, first=first)
        require(trace["health"] == health, "health readback differs")
        data = read_flight(folder, trace, controls, case)
        require(digest(folder / "capture.json") == check["pin"], "capture changed")
        row = dict(capturePin=check["pin"], healthPin=trace["healthPin"], pid=trace["pid"],
                   version=version, generation=health["generation"], edges=check["edges"],
                   samples=len(trace["observations"]), forced=trace.get("forcedStop", False), **data)
        if version == "B":
            row.update(before=before, after=after)
        result["cases"][case] = row
        previous = trace
    result["stage"] = ready
    return result


def drive(args, controls):
    out = args.out.resolve()
    sources = [args.app.resolve(strict=True), args.candidate.resolve(strict=True)]
    require(not out.exists() and not out.is_relative_to(ROOT)
            and all(not p.is_relative_to(ROOT) and not out.is_relative_to(p) for p in sources),
            "use separate external installations, candidate and fresh output")
    live = update.Live(*sources, args.dotnet.resolve(strict=True), args.issuer.resolve(strict=True),
                       args.trust, args.sdk_pin)
    out.mkdir(parents=True)
    (out / "inputs.json").write_text(json.dumps(live.inputs, sort_keys=True, indent=2), encoding="utf-8")
    try:
        report = evaluate(out, live.inputs, controls, args.manifest_pin, args.trust_pin, live)
        with (out / "report.json").open("x", encoding="utf-8", newline="\n") as f:
            json.dump(report, f, allow_nan=False, ensure_ascii=False, sort_keys=True, indent=2)
            f.write("\n")
    except Exception as error:
        (out / "failure.txt").write_text(str(error), encoding="utf-8")
        raise
    return out, digest(out / "report.json")


def replay(out, pin, controls, manifest_pin=None, trust_pin=None):
    path = out / "report.json"
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pin, "report hash mismatch")
    report = json.loads(raw)
    require(json.loads((out / "inputs.json").read_bytes()) == report["inputs"], "different input inventory")
    manifest_pin = report["manifestPin"] if manifest_pin is None else manifest_pin
    trust_pin = report["trustPin"] if trust_pin is None else trust_pin
    require(report == evaluate(out, report["inputs"], controls, manifest_pin, trust_pin), "replay result changed")
    return sum(len(row["frames"]) for row in report["cases"].values())


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--app", type=Path)
    mode.add_argument("--verify", type=Path)
    parser.add_argument("--pin")
    parser.add_argument("--oracle", type=Path)
    for key in ("issuer", "dotnet", "candidate", "out"):
        parser.add_argument("--" + key, type=Path)
    parser.add_argument("--trust")
    parser.add_argument("--sdk-pin")
    parser.add_argument("--manifest-pin", help="independent SHA-256 of the signed A manifest")
    parser.add_argument("--trust-pin", help="independent SHA-256 of the public SPKI bytes")
    args = parser.parse_args()
    extra = (args.issuer, args.dotnet, args.candidate, args.out, args.trust, args.sdk_pin)
    controls = cards(args.oracle)[CANVAS]
    if args.app:
        if args.pin or not all(extra) or not args.manifest_pin or not args.trust_pin:
            parser.error("--app requires --issuer --dotnet --candidate --out --trust --sdk-pin --manifest-pin --trust-pin")
        out, pin = drive(args, controls)
    else:
        if not args.pin or any(extra):
            parser.error("--verify takes --pin and optional --oracle --manifest-pin --trust-pin")
        out, pin = args.verify.resolve(strict=True), args.pin
    count = replay(out, pin, controls, args.manifest_pin, args.trust_pin)
    print(json.dumps(dict(ok=True, pin=pin, windows=len(CASES), pictures=count)))


if __name__ == "__main__":
    main()
