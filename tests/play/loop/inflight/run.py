"""PLLOOP-04. Run the resource probe or D3D12 comparison, or verify archived facts offline."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
ORIGINALS = {
    "Starfall": ("c89203194ff69129dd951f0f87af1715916d99ea6ecb02fdcbc93d7fb7b59df1", 960, 540),
    "Starport": ("b0a6baed0edd934b67264624b2aa0fb6172d271d032a0a54ed9552d3e7e2782c", 540, 900),
}
ROUTES = ("native", "direct", "managed", "mixed")
LIMITS = dict(frames=10, payloadBytes=51200, leases=160)
ROW = struct.Struct("<10I")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as f:
        json.dump(value, f, sort_keys=True, ensure_ascii=False, allow_nan=False, indent=2)
        f.write("\n")


def load(path):
    return json.loads(path.read_bytes())


def inventory(folder):
    return {p.relative_to(folder).as_posix(): sha(p) for p in folder.rglob("*") if p.is_file()}


def check_art(game, folder):
    manifest = load(ROOT / "games" / game / "nova.project.json")
    slots = manifest["textures"]["slots"]
    first = int(manifest["textures"]["firstGuid"], 16)
    entries = load(folder / "catalog.json")["assets"]
    delivery = load(folder / "delivery.json")
    require(len(slots) == 16 and delivery["abi"] == 3, "unexpected original art")
    for i, name in enumerate(slots):
        require(entries[f"{first+i:016x}"]["key"] == manifest["namespace"] + ":art/" + name, name)
    return f"{first:016x}", delivery["compatibility"], sha(folder / "delivery.json")


def read_rows(path):
    data = path.read_bytes()
    result = []
    pos = 0
    for tick in range(1, 241):
        count, = struct.unpack_from("<I", data, pos)
        pos += 4
        require(1 <= count <= 128, (path, tick, count))
        slots = []
        for _ in range(count):
            row = ROW.unpack_from(data, pos)
            pos += ROW.size
            require(row[8] < 16 and all(w & 0x7f800000 != 0x7f800000 for w in row[:6]), (path, tick, row))
            slots.append(row[8])
        result.append(slots)
    require(pos == len(data), f"trailing bytes {path}")
    return result


def run_game(args, game, exe):
    receipt, width, height = ORIGINALS[game]
    source = args.original / (game + "-Original")
    work = args.out / game
    work.mkdir()
    require(sha(source / "receipt.json") == receipt, "unexpected original")
    shutil.copyfile(source / "receipt.json", work / "receipt.json")
    pins = {p[2:]: pin for p, pin in load(work / "receipt.json")["files"].items() if p.startswith("p/")}
    shutil.copytree(source / "app/p", work / "art")
    require(inventory(work / "art") == pins, "mixed original texture files")
    first, compatibility, delivery = check_art(game, work / "art")
    modes = ["cpu"] if args.mode == "cpu" else ["pressure", *ROUTES]
    for mode in modes:
        frames = args.frames / game
        src = frames / mode / "frames.bin" if mode in ROUTES else frames / "input.bin"
        dst = work / (mode + ".bin")
        shutil.copyfile(src, dst)
        require(sha(src) == sha(dst), "frame copy changed")
        read_rows(dst)
        cmd = [str(exe), "capture" if mode in ROUTES else mode, str(width), str(height), first,
               "art", "windows", "shipping", "3", compatibility, delivery, dst.name]
        save(work / (mode + ".command.json"), cmd)
        env = dict(os.environ, TMP=str(work), TEMP=str(work))
        with (work / (mode + ".log")).open("xb") as out, (work / (mode + ".err")).open("xb") as err:
            result = subprocess.run(cmd, stdout=out, stderr=err, cwd=work, timeout=120, env=env)
        print(game, mode, result.returncode, flush=True)
        require(result.returncode == 0, (game, mode, (work / (mode + ".err")).read_text("ascii", "replace")))
        require(sha(src) == sha(dst) and inventory(work / "art") == pins, "input drift")


def counts(frames):
    return dict(frames=len(frames), payloadBytes=sum(map(len, frames.values())) * ROW.size,
                leases=sum(len(set(slots)) for slots in frames.values()))


def verify_log(work, mode):
    """Consume the events in protocol order. Never infer fence progress from the receipt."""
    path = work / (mode + ".log")
    binary = work / (mode + ".bin")
    rows = read_rows(binary)
    lines = iter(path.read_text("ascii").splitlines())
    pressure = mode in ("cpu", "pressure")
    gpu = mode != "cpu"
    end = 240 if not pressure else 20 if gpu else 12
    _, width, height = ORIGINALS[work.name]
    require((work / (mode + ".err")).stat().st_size == 0, (path, "stderr"))

    def event(name, raw=False):
        line = next(lines, "")
        require(line.startswith(name + " "), (path, name, line))
        return line.split()[1:] if raw else list(map(int, line.split()[1:]))

    def match(name, *fields):
        line = event(name)
        require(line == list(fields), (path, name, fields, line))

    opened, w, h, runtime, generation, size, sprites, frequency = event("open")
    require((opened, w, h) == (int(gpu), width, height) and runtime > 0 and generation > 0 and frequency > 0,
            (path, "runtime"))
    require(51200 <= size <= 96 * 1024 and sprites == 18432, (path, "queue memory"))
    # Reconstruct current and peak counts from the packets, not from reported totals.
    live, tickets, fences, indices, observed, rgba = {}, {}, {}, {}, set(), {}
    peak = counts(live)
    last_serial = last_token = probes = max_wait = unready = delayed = 0
    peak_readers = service_peak = retired_peak = 0
    scope = None
    last_readers = 16
    # This workload has a separate GUID per slot. The redraw packet retains
    # one reader for each physical image of the last accepted frame.
    graphics_readers = 0

    def retire(tick, source):
        if source == 2 and pressure:
            match("returned", tick, tickets[source], 7, 5)
        before = counts(live)
        del live[source], indices[source]
        after = counts(live)
        at, serial, readers, left, *q = event("retire")
        require((at, serial) == (tick, tickets[source]) and q == list(after.values())
                and readers == 16 + graphics_readers + before["leases"]
                and left == 16 + graphics_readers + after["leases"], (path, tick, source, "retire"))

    def probe(tick, source, due):
        nonlocal probes, max_wait, unready, delayed
        tries = 0
        elapsed = 0
        while True:
            at, submitted, serial, fence, done, poll, ticks = event("probe")
            require((at, submitted, serial, fence) == (tick, source, tickets[source], fences[source]),
                    (path, tick, source, "completion identity"))
            require(done in (0, 1) and (done or source not in observed) and elapsed <= ticks and poll == tries,
                    (path, tick, source, "completion regression"))
            probes += 1
            max_wait = max(max_wait, ticks)
            elapsed = ticks
            if done:
                observed.add(source)
                if not due:
                    delayed += 1
                break
            unready += 1
            if not due:
                return
            tries += 1
            require(tries < 5000, (path, "completion timeout"))
        if due:
            match("notify", tick, source, tickets[source], 1 if source < 5 else 2, 1 if tick < 5 else 2)
            retire(tick, source)

    for tick in range(1, end + 1):
        slots = rows[tick - 1]
        if tick == 5:
            at, scene, old, between, new, kept = event("scene")
            require((at, scene, old, between, new, kept) ==
                    (tick, 2, last_readers, old - 16, old, counts(live)["leases"]), (path, "scene"))
        at, n, scene, result, index, serial, before, after, f, b, l, bad = event("stage")
        rejection = {11: 6, 12: 5}.get(tick, 0) if pressure else 0
        require((at, n, scene, result) == (tick, len(slots), 1 if tick < 5 else 2, rejection), (path, tick, "stage"))
        require(before == last_readers == 16 + graphics_readers + counts(live)["leases"],
                (path, tick, "missing readers"))
        require((bad in range(16) and bad not in slots[:-1]) if result == 5 else bad == 16,
                (path, tick, "last-item injection"))
        if rejection:
            require(after == before and index == serial == 0, (path, tick, "partial stage"))
            require(len(live) == (10 if rejection == 6 else 9), (path, tick, "wrong refusal reason"))
        else:
            require(after == before + len(set(slots)) and 0 <= index < 10 and index not in indices.values()
                    and serial == last_serial + 1, (path, tick, "lease or slot reuse"))
            live[tick], tickets[tick], indices[tick] = slots, serial, index
            last_serial = serial
        require([f, b, l] == list(counts(live).values()), (path, tick, "retained packet"))
        for key, value in counts(live).items():
            peak[key] = max(peak[key], value)
            require(peak[key] <= LIMITS[key], (path, tick, key))
        peak_readers = max(peak_readers, after)
        if pressure and tick == 2:
            match("borrow", serial, len(slots))
        if gpu:
            fault = pressure and tick == 13
            if fault:
                post_tick, accepted, retry = event("post")
                require((post_tick, retry) == (tick, 7), (path, "accepted packet retried"))
            values = event("frame")
            (at, frame, status, reported, device, epoch, token, vendor, adapter, records,
             calls, readback, present, mount, rt, gen) = values
            require(values[:4] == [tick, tick, 9 if fault else rejection, int(not fault and not rejection)],
                    (path, tick, "host acknowledgement"))
            if rejection:
                require(values[4:] == [0] * 7 + [3, 3, 0, 0, 0], (path, tick, "partial submission"))
            else:
                capture = not pressure or tick > 12
                identity = (device, epoch, vendor, adapter, mount, rt, gen)
                if scope is None:
                    scope = identity
                require(scope == identity and min(scope) > 0 and (rt, gen) == (runtime, generation)
                        and (vendor, adapter) == (0x10de, 0x24c9), (path, tick, "device scope", scope))
                require(token > last_token and records == len(slots) and 0 < calls <= records and present == 0
                        and readback == (0 if capture else 3) and (not fault or accepted == token),
                        (path, tick, "receipt"))
                last_token = fences[tick] = token
                graphics_readers = len(set(slots))
                if tick == 1:
                    for kind in ("empty", "mismatch", "runtime", "device", "epoch", "future"):
                        expected = "4" if kind == "empty" else "5"
                        require(event("invalid", True) == [kind, expected, expected], (path, kind))
                if capture:
                    number, digest = event("rgba", True)
                    require(number == str(tick) and re.fullmatch("[0-9a-f]{64}", digest) and int(digest, 16),
                            (path, tick, "readback"))
                    rgba[tick] = digest
                    probe(tick, tick, True)
        if pressure:
            for source in range(max(1, tick - 10), min(10, tick) + 1):
                due = tick - source == 10
                if gpu:
                    probe(tick, source, due)
                elif due or tick == end:
                    retire(tick, source)
        at, f, b, l, last_readers, active, retired, service, tables = event("live")
        require(at == tick and [f, b, l] == list(counts(live).values()) and last_readers == 16 + graphics_readers + l
                and service >= active + retired and service >= service_peak and active > 0 and tables > 0,
                (path, tick, "live resources"))
        last_memory = [active, retired, service, tables]
        service_peak = service
        peak_readers = max(peak_readers, last_readers)
        retired_peak = max(retired_peak, retired)
    if not gpu:
        match("limits", *LIMITS.values())
    f, b, l, prior, active, retired, service, tables = event("drain")
    require([f, b, l] == list((peak if gpu else LIMITS).values()) and not live and not indices
            and prior == graphics_readers == last_readers - 16 and [active, retired, service, tables] == last_memory,
            (path, "drain"))
    refs, retains, releases = event("closed")
    require(refs == 0 and retains == releases > 0 and next(lines, None) is None, (path, "shutdown"))
    require(not gpu or (observed == set(tickets) and (not pressure or delayed > 0)), (path, "missing completions"))
    return dict(framesSha256=sha(binary), logSha256=sha(path), peak=peak, final=counts(live),
                adapter=dict(vendor=scope[2], device=scope[3]) if gpu else None,
                pixels=rgba, queueBytes=size, spriteBytes=sprites, readbackBytes=width * height * 4 if gpu else 0,
                completionChecks=probes, pendingChecks=unready, withheldCompleteChecks=delayed,
                rejectedCompletionChecks=12 if gpu else 0, maxProbeTicks=max_wait, clockHz=frequency,
                readersObservedPeak=peak_readers, priorReadersAtStop=prior, servicePayloadPeak=service_peak,
                retiredPayloadObservedPeak=retired_peak, serviceTableBytes=tables, sourceRefs=refs)


def summarize_game(root, game, gpu):
    work = root / game
    require(sha(work / "receipt.json") == ORIGINALS[game][0], "original receipt")
    pins = {p[2:]: pin for p, pin in load(work / "receipt.json")["files"].items() if p.startswith("p/")}
    require(inventory(work / "art") == pins, "texture provenance")
    first, compatibility, delivery = check_art(game, work / "art")
    _, width, height = ORIGINALS[game]
    for mode in (["pressure", *ROUTES] if gpu else ["cpu"]):
        command = load(work / (mode + ".command.json"))
        require(command[1:] == ["capture" if mode in ROUTES else mode, str(width), str(height), first,
                                "art", "windows", "shipping", "3", compatibility, delivery, mode + ".bin"],
                (game, mode, "command"))
    result = verify_log(work, "pressure" if gpu else "cpu")
    recovered = result.pop("pixels")
    result.update(inputSha256=result.pop("framesSha256"), limits=LIMITS,
                  sceneChange={"frame": 5, "from": 1, "to": 2},
                  rejected={"full": "Capacity", "last": "Stale"})
    if not gpu:
        result["saturated"] = LIMITS
        return result
    routes = {}
    for mode in ROUTES:
        route = verify_log(work, mode)
        images = route.pop("pixels")
        require(route["adapter"] == result["adapter"] and route["framesSha256"] == result["inputSha256"],
                (game, mode, "different workload or device"))
        require(set(images) == set(range(1, 241)) and len(set(images.values())) > 1, (game, mode, "flat sequence"))
        routes[mode] = dict(route, rgbaSha256=list(images.values()))
    first = None
    for tick, expected in enumerate(routes["native"]["rgbaSha256"], 1):
        candidates = {mode: routes[mode]["rgbaSha256"][tick - 1] for mode in ROUTES[1:]}
        if tick in recovered:
            candidates["pressure"] = recovered[tick]
        for mode, actual in candidates.items():
            if expected != actual and first is None:
                first = dict(frame=tick, mode=mode, expected=expected, actual=actual)
    result.update(heldFrames=10, routes=routes, matchedPixels=first is None, firstDifference=first,
                  capturedFrames=list(range(1, 241)), recoveryFrames=list(recovered),
                  recoverySha256=list(recovered.values()), postSubmitFailure=13)
    return result


def summarize(root):
    machine = load(root / "machine.json")
    require(machine["mode"] in ("cpu", "gpu"), "unknown campaign")
    gpu = machine["mode"] == "gpu"
    build = load(root / "build.json")
    require(build["inputs"] == sha(root / "inputs.json") and build["linkErrors"] == [], "unverified build")
    inputs = load(root / "inputs.json")
    for name in ("main.cpp", "flight_queue.hpp", "CMakeLists.txt"):
        require(inputs["consumer"][name] == sha(HERE / name), "wrong consumer " + name)
    for path in ("engine/library/direct/direct.cpp", "engine/library/direct/public/nova/direct.hpp"):
        require(inputs["provider"][path] == sha(ROOT / path), "wrong producer " + path)
    games = {game: summarize_game(root, game, gpu) for game in ORIGINALS}
    files = inventory(root)
    files.pop("summary.json", None)
    return dict(schema="nova.play.inflight.v1", backend="D3D12" if gpu else "CPU",
                machine=machine, games=games, files=files, exe=build["exe"])


def verify(root, pin):
    summary = root / "summary.json"
    require(sha(summary) == pin, "summary SHA-256 mismatch")
    rebuilt = summarize(root)
    actual = json.dumps(rebuilt, sort_keys=True, ensure_ascii=False, allow_nan=False, indent=2) + "\n"
    require(summary.read_bytes() == actual.encode("utf-8") and sha(summary) == pin, "facts disagree with summary")
    if rebuilt["backend"] == "D3D12":
        for game, result in rebuilt["games"].items():
            require(result["matchedPixels"], (game, result["firstDifference"]))
    print(json.dumps(dict(ok=True, sha256=pin, backend=rebuilt["backend"])))


def run(args):
    exe = args.build / "bin/inflight.exe"
    require(not any(args.out.is_relative_to(p) for p in (ROOT, args.build, args.frames, args.original)),
            "use a fresh external output")
    require(sha(exe) == load(args.build / "build.json")["exe"], "executable drift")
    args.out.mkdir(parents=True)
    for name in ("build.json", "inputs.json"):
        shutil.copyfile(args.build / name, args.out / name)
    machine = dict(mode=args.mode, platform=platform.platform(), arch=platform.machine(),
                   startedUtc=datetime.now(timezone.utc).isoformat())
    if args.mode == "gpu":
        powershell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
        query = ("[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                 "Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion | ConvertTo-Json -Compress")
        machine["drivers"] = json.loads(subprocess.check_output(
            [str(powershell), "-NoProfile", "-NonInteractive", "-Command", query], timeout=20).decode("utf-8-sig"))
    save(args.out / "machine.json", machine)
    for game in ORIGINALS:
        run_game(args, game, exe)
    require(sha(exe) == load(args.out / "build.json")["exe"], "executable changed during run")
    save(args.out / "summary.json", summarize(args.out))
    verify(args.out, sha(args.out / "summary.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    for name in ("cpu", "gpu", "verify"):
        entry = modes.add_parser(name)
        entry.add_argument("--out", type=lambda p: Path(p).resolve(), required=True)
        if name == "verify":
            entry.add_argument("--pin", required=True)
        else:
            for option in ("--build", "--frames", "--original"):
                entry.add_argument(option, type=lambda p: Path(p).resolve(strict=True), required=True)
    args = parser.parse_args()
    if args.mode == "verify":
        verify(args.out, args.pin)
    else:
        run(args)
