"""Use a new local account and keep receipt polling off the capture and timer paths."""
from concurrent.futures import ThreadPoolExecutor
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timezone
import os
from pathlib import Path
from runpy import run_path
from threading import Event
from time import monotonic, sleep

HERE = Path(__file__).resolve().parent
timing = run_path(str(HERE / "timing.py"))
original = run_path(str(HERE.parent / "first_frame/hold.py"))
boot = run_path(str(HERE.parent / "boot_times/run.py"))
import player_window as player

frame = original["frame"]
drive, update, require = boot["drive"], boot["update"], frame["require"]


def absent(path):
    try:
        path.stat(follow_symlinks=False)
    except FileNotFoundError:
        return True
    return False


class Early(boot["Pack"]):
    """Keep the player's checks and placement. Defer the health copy until the lock closes."""

    def _boot(self, previous):
        api = self._api
        deadline = monotonic() + 20
        while self.hwnd is None:
            self._alive()
            self.hwnd = self._lookup()
            if self.hwnd:
                break
            require(monotonic() < deadline, "no player window")
            sleep(.015)
        window_at = monotonic()
        self.trace.update(hwnd=self.hwnd, windowAt=window_at)
        self.state.update(pid=self.pid, hwnd=self.hwnd, windowAt=window_at)
        self.visible.set()
        player.Window._activate(self, previous, deadline, startup=True)
        # Let the child initialize its D3D12 surface. This is a fixed wait, not a test of the image.
        while monotonic() < window_at + .35:
            self._focused()
            sleep(.01)
        self._focused()
        origin, self.size = api.geometry(self.hwnd)
        area = w.RECT()
        player._ok(api.area(0x30, 0, c.byref(area), 0))
        available = area.right - area.left, area.bottom - area.top
        self.divisor = player._scale(self.canvas, available, self.size)
        self._origin = api.placement(self.hwnd, area, self.size)
        if self._origin != origin:
            self._focused()
            player._ok(api.move(self.hwnd, None, *self._origin, 0, 0, 0x0015))
            require(api.flush() == 0, "failed to place child window")
        self.trace.update(size=self.size, divisor=self.divisor, origin=self._origin, available=available,
                          dpi=player._ok(api.dpi(self.hwnd)), ready=monotonic(), readyKind="foreground-geometry")
        self.wait(.15)
        self.scope()

    def read(self, name):
        image = super().read(name)
        if name.startswith("response-"):
            self._visible()
            require(self._lookup() == self.hwnd, "changed foreground player")
            path = self.save_root / "business" / f"health-{self.state['slot']:02}.json"
            empty = absent(path) and absent(path.with_suffix(".next"))
            self.state["witnesses"].append(dict(name=name, absent=empty, foreground=self._api.foreground(),
                                                pid=self.pid, checked=monotonic()))
        return image

    def down(self, name, point):
        if name in ("zh-down", "launch-down"):
            require(monotonic() < self.state["windowAt"] + timing["RELEASE"], "missed input window")
        return super().down(name, point)


def hold_and_poll(window, path, acquired):
    state = window.state
    with original["hold"](path) as error:
        state.update(error=error, acquired=monotonic())
        acquired.set()
        require(window.visible.wait(22) and "windowAt" in state, "no visible player")
        deadline = state["windowAt"] + timing["RELEASE"]
        # Never wait for a successful pixel, activation or any disk access before releasing.
        sleep(max(0, deadline - monotonic()))
        state["releaseUtc"] = datetime.now(timezone.utc).isoformat()
        state["releaseBegin"] = monotonic()
    state["releaseEnd"] = monotonic()
    state["pollBegin"] = monotonic()
    while True:
        try:
            result = player.probe.health(window._child, window.save_root, window.work,
                                         expected_business=window.expected_business)
        except FileNotFoundError:
            require(monotonic() < deadline + 20, "no matching receipt after release")
            sleep(.02)
        else:
            state["healthObserved"] = monotonic()
            return result


def locked(window, game, out, slot):
    guard = window.save_root / "business/health.lock"
    guard.parent.mkdir(parents=True, exist_ok=True)
    if slot == 0:
        guard.touch(exist_ok=False)
    require(guard.resolve(strict=True) == guard and guard.read_bytes() == (b"" if slot == 0 else b"\0")
            and not list(guard.parent.glob("health-*.next"))
            and sorted(p.name for p in guard.parent.glob("health-*.json")) == ["health-00.json"][:slot],
            "not a pristine trial slot")
    window.state = dict(slot=slot, witnesses=[])
    window.visible, acquired = Event(), Event()
    try:
        with ThreadPoolExecutor(max_workers=1) as pool:
            task = pool.submit(hold_and_poll, window, guard, acquired)
            try:
                if not acquired.wait(5):
                    if task.done():
                        task.result()
                    raise TimeoutError("health guard unavailable")
                with window:
                    drive(window, game, False)
                    while not task.done():
                        window.wait(.02)
                    window.trace.update(task.result())
                    window.wait(.9)
            finally:
                window.visible.set()
    finally:
        boot["save"](out / "lock.json", window.state)


def capture(out, live, canvas, version):
    require(not out.exists(), "fresh output required")
    out.mkdir()
    os.environ["NOVA_TEST_PLAYER_FOCUS"] = "restore"
    inputs = live.inputs
    game = inputs["application"].capitalize()
    boot["prepare"](game, canvas)
    local = out / "local"
    window = Early(live.app, out / "record", canvas, local=local, expected_business=update.expected(inputs, version))
    if version == "B":
        ready = update.publish(inputs, window.save_root, out / "stage", live)
        before = update.snapshot(inputs, window.save_root, out / "confirm-state", "before", live)
        with boot["Pack"](live.app, out / "confirm", canvas, local=local,
                          expected_business=window.expected_business) as first:
            drive(first, game, True)
            first.wait(1.05)
        after = update.snapshot(inputs, window.save_root, out / "confirm-state", "after", live)
        update.verify_chain(inputs, ready, before, after)
        update.health(inputs, out / "confirm", "B", first=True)
        before = update.snapshot(inputs, window.save_root, out / "record-state", "before", live)
        require(before == after, "selection changed before locked run")
    live.check()
    locked(window, game, out, int(version == "B"))
    if version == "B":
        update.snapshot(inputs, window.save_root, out / "record-state", "after", live)
    live.check()
