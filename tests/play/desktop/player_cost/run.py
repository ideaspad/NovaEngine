"""Paired measurements on unchanged Windows player installations."""
import argparse
from contextlib import ExitStack
from datetime import datetime
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path
import sys
from unittest.mock import patch

DESKTOP = Path(__file__).resolve().parents[1]
for directory in ("display_timing", "runtime_counters", "metrics", "../flow/player"):
    sys.path.insert(0, str(DESKTOP / directory))

import player_window
import collect
import display_timing
from measure import Counters, summarize


def load(name, path):
    spec = spec_from_file_location(name, path)
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


routes = load("paired_inputs", DESKTOP / "updated_routes/run.py")
require, pin = routes.require, routes.digest


def save(path, data):
    with path.open("x", encoding="utf8") as stream:
        json.dump(data, stream, indent=2, allow_nan=False)


def measured(cfg, args):
    class Player(player_window.Window):
        def __enter__(self):
            super().__enter__()
            self.stack = ExitStack()
            self.display = self.meter = None
            try:
                created = datetime.fromisoformat(self.trace["health"]["startUtc"])
                self.folder = args.out / "meters" / self.work.name
                self.meter = Counters(self.pid, self.exe, created)
                self.display = display_timing.DisplayTiming(self, self.folder / "display", args.presentmon,
                                                            compositor=args.game == 'Starport')
                self.stack.enter_context(collect.attach(self.pid, self.exe, self.folder / "runtime",
                                                       dotnet=cfg["dotnet"], tool=args.reader))
                self.start_sample = self.meter.snapshot()
                return self
            except BaseException:
                self.__exit__(*sys.exc_info())
                raise

        def __exit__(self, kind, error, trace):
            if not hasattr(self, "stack"):
                return super().__exit__(kind, error, trace)
            try:
                try:
                    if kind is None:
                        end = self.meter.snapshot()
                finally:
                    try:
                        self.stack.__exit__(kind, error, trace)
                    finally:
                        try:
                            if self.display:
                                self.display.stop_sampling()
                        finally:
                            super().__exit__(kind, error, trace)
                if kind is None:
                    save(self.folder / "process.json", dict(
                        pid=self.pid, game=self.trace["health"]["application"], phase=self.work.name,
                        health=self.trace["healthPin"], ready=self.start_sample,
                        beforeClose=end, terminated=self.meter.after_exit()))
            finally:
                if self.meter:
                    self.meter.close()
                if self.display:
                    self.display.finish()

    return Player


def counters(folder, capture):
    trace = json.loads(capture.read_bytes())
    runtime = folder / "runtime"
    collect.verify(runtime, pin(runtime / "report.json"), capture, pin(capture))
    display = folder / "display"
    require(display_timing.report(display, capture) == json.loads((display / "report.json").read_bytes()),
            "display replay")
    raw = json.loads((folder / "process.json").read_bytes())
    a, b = raw["ready"], raw["beforeClose"]
    step = dict(phase=capture.parent.name, health=trace["healthPin"],
                pid=trace["pid"], version=trace["health"]["version"])
    row = summarize(raw, trace["health"]["application"], step, trace["health"])
    require(all(a["clockNs"] / 1e9 <= s["start"] <= s["time"] <= b["clockNs"] / 1e9
                for s in trace["steps"]), "incomplete workload")
    return dict(processPin=pin(folder / "process.json"), displayPin=pin(display / "report.json"),
                runtimePin=pin(runtime / "report.json"), capturePin=pin(capture), **row)


def verify_release(inputs, cfg, receipt, matrix, game):
    ref, = [row["package"] for row in receipt["entries"]
            if (row["package"]["name"], row["package"]["profile"]) == (game, "pack")]
    entry = matrix[game]["pack"]
    require(inputs["trustPin"] == cfg["trustPin"]
            and inputs["sdkPin"] == cfg["sdkPin"]
            and all(inputs[k] == ref[k] for k in ("baselinePin", "hostPin", "sdkPin"))
            and inputs["exePin"] == ref["executablePin"]
            and all(inputs["A"][k] == ref[k] for k in ("version", *routes.update.FILES))
            and inputs["A"]["manifestPin"] == entry["aManifestPin"]
            and inputs["B"]["manifestPin"] == entry["manifestPin"], "different sealed inputs")


def run(args):
    live = args.mode == "live"
    require(live == args.exclusive_desktop == bool(args.presentmon) == bool(args.reader)
            and live != bool(args.report_pin), "live needs tools and desktop, replay needs report pin")
    out = args.out = args.out.resolve()
    require(not out.is_relative_to(routes.ROOT), "separate output required")
    path = out / "report.json"
    cfg, receipt, matrix = routes.release(args.public, args.pin)
    if live:
        routes.separate(out, matrix)
        session = routes.validate(cfg, receipt, matrix, args.game, "pack")
        inputs = session.inputs
        out.mkdir()
    else:
        inputs = routes.pinned(path, args.report_pin)["inputs"]
        verify_release(inputs, cfg, receipt, matrix, args.game)
    fall = args.game == "Starfall"
    require(inputs["application"] == args.game.lower() and inputs["profile"] == "pack", "wrong game")
    suite = load("pack_pair", DESKTOP / ("fall_pack" if fall else "port_pack") / "run.py")
    if fall:
        cases = ("a8", "b8")
        suite.CASES = tuple(sorted((c for c in suite.CASES if c.name in cases), key=lambda c: c.version))
        courses = suite.battle.load_cards(args.oracle)
        exercise = lambda driver: suite.exercise(out, inputs, courses, driver)
    else:
        cases = suite.CASES = ("baseline", "staged", "cold")
        controls = suite.cards(args.oracle)[suite.CANVAS]
        exercise = lambda driver: suite.evaluate(out, inputs, controls, inputs["A"]["manifestPin"],
                                                inputs["trustPin"], driver)

    def build(driver):
        report = exercise(driver)
        require(set(report["cases"]) == set(cases), "incomplete comparison")
        base = out / "captures" if fall else out
        meters = {key: counters(out / "meters" / key, base / key / "capture.json") for key in cases}
        return dict(schema="nova.play.player-cost.v1", inputs=inputs, publicPin=args.pin,
                    game=args.game, route=report, meters=meters)

    if live:
        with patch.object(player_window, "Window", measured(cfg, args)):
            result = build(session)
        session.check()
        save(path, result)
        args.report_pin = pin(path)
    require(routes.pinned(path, args.report_pin) == build(None), "different replay")
    print(json.dumps(dict(verified=True, game=args.game, pin=args.report_pin)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("mode", choices=("live", "replay"))
    parser.add_argument("game", choices=("Starport", "Starfall"))
    parser.add_argument("--exclusive-desktop", action="store_true")
    parser.add_argument("--pin", required=True)
    parser.add_argument("--report-pin")
    for arg in ("public", "out", "oracle", "reader", "presentmon"):
        parser.add_argument("--" + arg, type=Path, required=arg in ("public", "out", "oracle"))
    run(parser.parse_args())
