"""Drive the same V07 game from a local Win32 pipe or a deployed WebAssembly site."""

import argparse
import hashlib
import json
from pathlib import Path
import secrets
import subprocess
import sys
import time

from exercise import Driver, exercise, identity, nova_trace, require


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
PROFILES = ("dev", "fault", "ship")


def read(path):
    return json.loads(path.read_bytes())


def write(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(value, stream, ensure_ascii=True, indent=2, allow_nan=False)
        stream.write("\n")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def manifest(root):
    return {f.relative_to(root).as_posix(): digest(f) for f in sorted(root.rglob("*")) if f.is_file()}


def nonce():
    while True:
        value = secrets.token_hex(8)
        if int(value, 16):
            return value


def fixtures(data):
    saved = read(data / "summary.json")
    require(digest(data / "argv.json") == saved["argv"] and manifest(data / "out") == saved["files"],
            "fixture bytes changed")
    table = read(data / "argv.json")
    for target in ("windows", "web"):
        for root, profile, abi in (("d", "development", "1"), ("s", "shipping", "3")):
            for name in ("A", "M"):
                key = f"{root}/{target}/{name}"
                values = table[key]
                delivery = data / "out" / key / "delivery.json"
                require(values == [key, target, profile, abi, read(delivery)["compatibility"], digest(delivery)],
                        f"unverified input arguments {key}")
    return table


def executable(build, profile):
    header = read(build / "summary.json")
    binary = build / ("build-" + profile) / "nova_trace_app.exe"
    require(header["mode"] == "D3D12" and header["executed"] is False and
            digest(binary) == header["apps"][profile]["executable"], "unexpected build or binary")
    return str(binary)


def command(exe, mode, run, table):
    if mode == "--play":
        return [exe, mode, *table["s/windows/A"]]
    return [exe, mode, run, *table["d/windows/A"], *table["d/windows/M"]]


def record(out, metrics):
    write(out / "metrics.json", metrics)
    return {"commands": metrics["commands"], "images": metrics["images"],
            "events": digest(out / "events.jsonl"), "metrics": digest(out / "metrics.json")}


def local(out, args, data, callback):
    out.mkdir()
    cwd = data / "out"
    write(out / "launch.json", {"argv": args, "cwd": str(cwd), "executable": digest(Path(args[0]))})
    with ((out / "stderr.log").open("xb") as err, (out / "wire.log").open("xb") as wire,
          (out / "stdout.log").open("xb") as raw):
        game = nova_trace.Local(args, cwd=cwd, stderr=err, wire=wire, raw=raw, timeout=60)
        with game:
            result = callback(game)
    require(game.exit_code == 0, "game did not exit cleanly")
    return dict(result, pid=game.pid, code=game.exit_code,
                logs={p.name: digest(p) for p in sorted(out.glob("*.log"))})


def execute(out, args, data, success):
    out.mkdir()
    result = subprocess.run(args, cwd=data / "out", stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=75, check=False)
    (out / "stdout.log").write_bytes(result.stdout)
    (out / "stderr.log").write_bytes(result.stderr)
    (out / "wire.log").write_bytes(b"")
    receipt = {"argv": args, "cwd": str(data / "out"), "code": result.returncode,
               "executable": digest(Path(args[0])), "logs": {p.name: digest(p) for p in sorted(out.glob("*.log"))}}
    write(out / "launch.json", receipt)
    require(result.returncode == (0 if success else 2) and not result.stdout, f"unexpected exit: {out.name}")
    return receipt


def windows(build, data, table, out, profile, run):
    mode = {"dev": "--trace", "fault": "--trace-loss", "ship": "--play"}[profile]
    args = command(executable(build, profile), mode, run, table)
    if profile == "ship":
        return execute(out, args, data, True)

    def drive(game):
        return record(out, exercise(game, profile, run, "windows", data, out))

    return local(out, args, data, drive)


def web(build, data, out, profile, run, chrome, port):
    from browser import Web
    with Web(build, data, profile, run, chrome, port, out, expect_loss=profile == "fault",
             timeout=360, exchange_timeout=45) as game:
        if profile == "ship":
            result = {}
        else:
            result = record(out, exercise(game, profile, run, "web", data, out))
    require(read(out / "results.json")["ok"], "browser failed")
    return dict(result, browser=digest(out / "results.json"))


def extra(game, out, run, data, scenario, predecessor, target="windows"):
    with (out / "events.jsonl").open("x", encoding="utf-8", newline="\n") as stream:
        driver = Driver(game.exchange, run, target, data, out, stream)
        driver.hello("r", role="read")
        if scenario == "readOnly":
            driver.hello("blocked", expected="denied", reason="control_disabled")
            driver.call("pause", "denied", session="r", reason="read_only")
            driver.call("query", session="r")
            driver.call("detach", session="r")
        else:
            driver.hello("c")
            driver.call("pause", "expired", run=predecessor, reason="run")
            first = driver.pause()
            driver.call("inject", focus=first["focus"], code=1, kind="press")
            if scenario == "publishExit":
                driver.call("move", **driver.move)
                driver.ready()
            if scenario != "eof":
                status = driver.call("step", "failed", mode="exit", capture="off", reason="execute")
                report = status["report"]
                require(status["state"] == "stopping" and report["entered"] and report["closed"] and
                        not report["submitted"] and report["firstError"] == 8 and not status["frames"] and
                        int(status["games"]) == int(first["games"]) + 1, "exit reopened a game frame")
                if scenario == "publishExit":
                    change = status["change"]
                    require(identity(status["current"], driver.after) and change["phase"] == "published" and
                            change["effective"] == report["frame"] and change["after"] == status["current"]["mount"],
                            "lost the final publication on Game exit")
        return dict(run=run, commands=driver.events, events=digest(out / "events.jsonl"))


def native_checks(build, data, table, root, predecessor):
    results = {}
    dev = executable(build, "dev")
    ship = executable(build, "ship")
    for tag, exe, mode in (("noTrace", ship, "--trace"), ("noLoss", dev, "--trace-loss")):
        results[tag] = execute(root / tag, command(exe, mode, nonce(), table), data, False)
    for name in ("readOnly", "eof", "exit", "publishExit"):
        run = nonce()
        folder = root / name
        mode = "--trace-read" if name == "readOnly" else "--trace"
        args = command(dev, mode, run, table)
        results[name] = local(folder, args, data,
                              lambda game: extra(game, folder, run, data, name, predecessor))
        require(b"application failed" not in (folder / "stderr.log").read_bytes(), "cleanup rejected")
        predecessor = run
    return results


def web_checks(build, data, root, chrome, port, predecessor):
    from browser import Web
    results = {}
    for name in ("exit", "publishExit"):
        run, folder = nonce(), root / name
        with Web(build, data, "dev", run, chrome, port, folder, timeout=180, exchange_timeout=45) as game:
            result = extra(game, folder, run, data, name, predecessor, "web")
        require(read(folder / "results.json")["ok"], "browser failed to stop")
        results[name] = dict(result, browser=digest(folder / "results.json"))
        predecessor = run
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=("windows", "web"), required=True)
    for name in ("build", "data", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--chrome", type=Path)
    parser.add_argument("--port", type=int)
    args = parser.parse_args()
    target = args.target
    if target == "web" and not (args.chrome and args.port and 1 <= args.port <= 65535):
        parser.error("Web requires --chrome and an available reserved --port")
    if target == "windows" and (args.chrome or args.port):
        parser.error("do not pass Web options to the native host")
    build, data = (p.resolve(strict=True) for p in (args.build, args.data))
    out = args.out.resolve()
    if not args.out.is_absolute() or out.exists() or any(out.is_relative_to(p) for p in (ROOT, build, data)):
        parser.error("--out must be a new absolute path outside the checkout and supplied inputs")
    out.mkdir(parents=True)
    package = build / ("summary.json" if target == "windows" else "results.json")
    scripts = [HERE / name for name in ("session.py", "exercise.py", "browser.py")]
    scripts += [ROOT / "tools/qa_cli" / name for name in
                ("nova_trace.py", "trace_images.py", "trace_sources.py", "trace_catalog.py")]

    def inputs():
        return {"build": digest(package), "data": digest(data / "argv.json"),
                "fixtures": digest(data / "summary.json"), "scripts": {p.name: digest(p) for p in scripts}}

    report = dict(ok=False, target=target, profiles={}, python=sys.version, **inputs())
    stamp = time.perf_counter()
    try:
        table = fixtures(data)
        for profile in PROFILES:
            run = nonce()
            directory = out / profile
            if target == "windows":
                result = windows(build, data, table, directory, profile, run)
            else:
                result = web(build, data, directory, profile, run, args.chrome, args.port)
            report["profiles"][profile] = dict(ok=True, run=run if profile != "ship" else "", **result)
            print(target, profile, "commands", result.get("commands", 0), "images", result.get("images", 0), flush=True)
        if target == "windows":
            report["checks"] = native_checks(build, data, table, out, report["profiles"]["dev"]["run"])
        else:
            report["checks"] = web_checks(build, data, out, args.chrome, args.port, report["profiles"]["dev"]["run"])
        require(all(report[k] == v for k, v in inputs().items()) and table == fixtures(data), "input drift")
        report["ok"] = True
    except Exception as error:
        report["error"] = repr(error)
        raise
    finally:
        report["durationMs"] = round((time.perf_counter() - stamp) * 1000)
        write(out / "results.json", report)


if __name__ == "__main__":
    main()
