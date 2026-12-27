"""Launch the update consumer in independent processes on one desktop target."""

import argparse
import json
from pathlib import Path
import secrets
import subprocess
import sys
import time

from exercise import SCENARIOS, QA, digest, exercise, nova_trace, plans, require


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SCRIPTS = [HERE / "session.py", HERE / "exercise.py", HERE.parent / "browser.py"]
SCRIPTS += [QA / name for name in ("nova_trace.py", "trace_images.py", "trace_sources.py", "trace_catalog.py",
                                    "trace_assignments.py", "trace_suggestions.py")]


def read(path):
    return json.loads(path.read_bytes())


def write(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(value, stream, ensure_ascii=True, indent=2, allow_nan=False)
        stream.write("\n")


def inventory(root):
    return {f.relative_to(root).as_posix(): digest(f) for f in sorted(root.rglob("*")) if f.is_file()}


def fixtures(data):
    saved = read(data / "summary.json")
    require(digest(data / "argv.json") == saved["argv"] and inventory(data / "out") == saved["files"],
            "fixture bytes changed")
    table = read(data / "argv.json")
    for target in ("windows", "web"):
        for root, profile, abi, letters in (("d", "development", "1", "ABPQ"), ("s", "shipping", "3", "A")):
            for key in letters:
                name = f"{root}/{target}/{key}"
                path = data / "out" / name / "delivery.json"
                require(table[name] == [name, target, profile, abi, read(path)["compatibility"], digest(path)],
                        f"unverified input {name}")
    return table


def native(build, data, table, out, run, case, proposals):
    profile, branch = SCENARIOS[case]
    binary = build / ("build-" + profile) / "nova_trace_app.exe"
    header = read(build / "summary.json")
    pin = digest(binary)
    require(header["mode"] == "D3D12" and header["executed"] is False and
            pin == header["apps"][profile]["executable"], "wrong Windows application")
    argv = [str(binary)]
    if profile == "ship":
        argv.extend(["--play", *table["s/windows/A"]])
    else:
        argv.extend(["--update-read" if case == "readOnly" else "--update", run])
        for key in branch:
            argv.extend(table[f"d/windows/{key}"])
    cwd = data / "out"
    out.mkdir()
    launch = dict(argv=argv, cwd=str(cwd), executable=pin)
    result = {}
    with ((out / "stderr.log").open("xb") as err, (out / "wire.log").open("xb") as wire,
          (out / "stdout.log").open("xb") as raw):
        if profile == "ship":
            with subprocess.Popen(argv, cwd=cwd, stdin=subprocess.DEVNULL, stdout=raw, stderr=err) as process:
                try:
                    code = process.wait(timeout=75)
                except subprocess.TimeoutExpired:
                    process.kill()
                    raise
                launch.update(pid=process.pid, code=code)
        else:
            game = nova_trace.Local(argv, cwd=cwd, stderr=err, wire=wire, raw=raw, timeout=60)
            try:
                with game:
                    result = exercise(game, run, "windows", data, out, case, proposals)
            finally:
                launch.update(pid=game.pid, code=game.exit_code)
                write(out / "launch.json", launch)
    if profile == "ship":
        write(out / "launch.json", launch)
    require(launch["code"] == 0 and digest(binary) == pin, "game failed or executable changed")
    return dict(**result, **launch, launch=digest(out / "launch.json"),
                logs={file.name: digest(file) for file in sorted(out.glob("*.log"))})


def browser(build, data, out, run, case, proposals, chrome, port):
    sys.path.insert(0, str(HERE.parent))
    try:
        from browser import Web
    finally:
        sys.path.remove(str(HERE.parent))
    profile, branch = SCENARIOS[case]
    with Web(build, data, profile, run, chrome, port, out, timeout=360, exchange_timeout=45,
             branch=branch, read_only=case == "readOnly") as game:
        result = {} if profile == "ship" else exercise(game, run, "web", data, out, case, proposals)
    require(read(out / "results.json")["ok"], "browser failed")
    return dict(**result, browser=digest(out / "results.json"))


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
    if target == "windows" and (args.chrome or args.port is not None):
        parser.error("do not pass Web options to the native host")
    build, data = (p.resolve(strict=True) for p in (args.build, args.data))
    out = args.out.resolve()
    if not args.out.is_absolute() or out.exists() or any(out.is_relative_to(p) for p in (ROOT, build, data)):
        parser.error("--out must be a new absolute path outside the checkout and supplied inputs")
    out.mkdir(parents=True)
    package = build / ("summary.json" if target == "windows" else "results.json")

    def inputs():
        return dict(build=digest(package), data=digest(data / "argv.json"), fixtures=digest(data / "summary.json"),
                    scripts={path.name: digest(path) for path in SCRIPTS})

    report = dict(ok=False, target=target, profiles={}, python=sys.version, **inputs())
    start = time.perf_counter_ns()
    try:
        table = fixtures(data)
        proposals = plans(data, target)
        write(out / "suggestions.json", proposals)
        report.update(suggestions=digest(out / "suggestions.json"), proposalNs=time.perf_counter_ns() - start)
        seen = set()
        for case in SCENARIOS:
            run = secrets.token_hex(8)
            require(int(run, 16) and run not in seen, "invalid run ID")
            seen.add(run)
            before = time.perf_counter_ns()
            if target == "windows":
                if case == "ship":
                    run = ""
                result = native(build, data, table, out / case, run, case, proposals)
            else:
                result = browser(build, data, out / case, run, case, proposals, args.chrome, args.port)
            report["profiles"][case] = dict(ok=True, run=run, durationNs=time.perf_counter_ns() - before, **result)
            print(target, case, "commands", result.get("commands", 0), "images", result.get("images", 0), flush=True)
        require(all(report[k] == v for k, v in inputs().items()) and fixtures(data) == table, "input drift")
        report["ok"] = True
    except Exception as error:
        report["error"] = repr(error)
        raise
    finally:
        report["durationNs"] = time.perf_counter_ns() - start
        write(out / "results.json", report)


if __name__ == "__main__":
    main()
