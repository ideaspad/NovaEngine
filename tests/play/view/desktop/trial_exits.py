"""Check loss of capture and exit while holding the primary button in the unpacked trials."""
from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from trial_live import Trial, LABELS, ROOT, pinned, require, save, digest, disjoint, extract, launch, port

# Directed Win32 messages. Only the minimize case requests a real OS window state change.
NORMAL = ("minimized", "WM_KILLFOCUS", "deactivated", "lost foreground", "hidden or minimized",
          "WM_CANCELMODE", "WM_CAPTURECHANGED", "lost mouse capture")
CASES = {
    "escape": (0x100, 27, ("Escape",)),
    "minimize": (None, 6, NORMAL),
    "cancel": (0x1F, 0, ("WM_CANCELMODE",)),
    "capture": (0x215, 0, ("WM_CAPTURECHANGED",)),
    "focus": (0x08, 0, ("WM_KILLFOCUS",)),
    "duplicate": (0x201, 1, ()),  # A second down must still report a bad event stream.
}


class ExitTrial(Trial):
    def end_held(self, game, case):
        picture = self.read("before")
        if game == "Starfall":
            launch(picture)
            x, y = 480, 490
        else:
            port(picture, "ground_en", False)
            x, y = 324, 612
        pos = x | y << 16
        with self._step("hold", x=x, y=y):
            self._send(0x201, 1, pos)
        self.wait(.15)
        self.read("pressed")
        message, key, self.accept = CASES[case]
        with self._step("interrupt", kind=case, message=message, key=key):
            if case == "minimize":
                # A borderless window may ignore SC_MINIMIZE. Ask the system to minimize this child.
                show = ctypes.WinDLL("user32", use_last_error=True).ShowWindowAsync
                show.argtypes, show.restype = [wintypes.HWND, ctypes.c_int], wintypes.BOOL
                require(show(self.hwnd, key), "minimize failed")
            else:
                require(self._api.post(self.hwnd, message, key, pos if case == "duplicate" else 0), "post failed")
        self._child.wait(timeout=10)
        require(self._api.input_stamp() == self.stamp, "external input")

    def _close(self):
        if not self._child or self._child.poll() is None or not hasattr(self, "accept"):
            super()._close()
            return
        self.returncode = self._child.returncode
        lines = [json.loads(line) for line in (self.work / "stdout.log").read_bytes().splitlines()]
        require(lines[0] == self._trace["start"] and not (self.work / "stderr.log").stat().st_size, "unexpected log")
        self._trace["end"] = end = lines[1]
        if self.accept:
            require(self.returncode == 0 and len(lines) == 3 and lines[-1]["closed"] and end["ok"] and
                    end["stopReason"] in self.accept and end["lastTicket"] >= end["frames"] > 0, end)
        else:
            require(self.returncode == 2 and len(lines) == 2 and end["ok"] is False
                    and "duplicate mouse down" in end["reason"], "bad input silently ignored")


def run(args):
    disjoint(ROOT, args.trials, args.out)
    record = pinned(args.trials / "trials.json", args.pin)
    args.out.mkdir(parents=True, exist_ok=False)
    checks, failures = {}, []
    for game in LABELS:
        folder, _, _ = extract(args.trials, record[game], game, args.out / (LABELS[game] + " 退出"))
        for case in CASES:
            name = game + "-" + case
            win = ExitTrial(folder, game, args.out / name)
            try:
                with win:
                    win.end_held(game, case)
            except ValueError:
                if win._trace.get("error") or "end" not in win._trace:
                    raise
                failures.append(name)
            checks[name] = dict(exit=win.returncode, result=win._trace["end"], trace=digest(win.work / "trace.json"))
    summary = args.out / "exits.json"
    save(summary, dict(trials=args.pin, checks=checks, failures=failures))
    return dict(ok=not failures, count=len(checks), failures=failures, pin=digest(summary))


if __name__ == "__main__":
    from proof_args import Pin
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("trials", "out"):
        parser.add_argument("--" + key, type=lambda s: Path(s).resolve(), required=True)
    parser.add_argument("--pin", required=True, action=Pin)
    result = run(parser.parse_args())
    print(json.dumps(result))
    sys.exit(0 if result["ok"] else 1)
