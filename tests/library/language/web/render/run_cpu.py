"""Run paired V05 deployments in Node or check saved CPU records offline."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import shutil

from check import digest, inspect, inventory, read, recorded_path, require, same_json, valid_digest, validate, write

# Two distinct actual mount failures. Each is immediately followed by a clean process.
CASES = (("native", "base", False), ("managed", "base", False), ("managed", "changed", False),
         ("managed", "base", False), ("native", "base", True), ("native", "base", False),
         ("managed", "base", True), ("managed", "base", False))


def alter(path):
    data = path.read_bytes()
    require(data[:1] == b"{", "expected original V05 manifest")
    path.write_bytes(bytes([data[0] ^ 1]) + data[1:])
    return digest(path)


def execute(node, src, work, mode, damaged, case):
    site = work / "wwwroot"
    shutil.copytree(src, site)
    require(inventory(site) == case["files"], "deployment drift during relocation")
    (work / "package.json").write_text('{"type":"module"}\n', encoding="utf-8")
    expected = dict(case["files"])
    if damaged:
        expected["pack/delivery.json"] = alter(site / "pack/delivery.json")
    env = dict(os.environ, HOME=str(work), TEMP=str(work), TMP=str(work), UV_THREADPOOL_SIZE="1")
    for key in ("NODE_PATH", "NODE_OPTIONS"):
        env.pop(key, None)
    cmd = [str(node), "--v8-pool-size=1", "main.js", mode]
    with (work / "console.log").open("wb") as log:
        with subprocess.Popen(cmd, cwd=site, env=env, stdout=log, stderr=subprocess.STDOUT) as process:
            try:
                code = process.wait(timeout=120)
            except subprocess.TimeoutExpired:
                process.kill()
                raise
    write(work / "process.json", dict(command=cmd, pid=process.pid, exit=code, damaged=damaged,
          manifest=expected["pack/delivery.json"]))
    require(inventory(site) == expected, "running program changed deployment")


def replay(work, receipt, delivery):
    rows = []
    node = None
    for index, (mode, label, damaged) in enumerate(CASES, 1):
        target = work / f"run-{index}"
        raw = target / "console.log"
        log = target / "process.json"
        process = read(log)
        command = process["command"]
        require(isinstance(command, list) and len(command) == 4 and isinstance(command[0], str),
                f"bad command: {target}")
        if node is None:
            node = command[0]
            require(recorded_path(node).name.lower() in ("node", "node.exe"), "expected absolute Node path")
        require(set(process) == {"exit", "damaged", "pid", "command", "manifest"} and
                type(process["exit"]) is int and process["exit"] == (11 if damaged else 0) and
                process["damaged"] is damaged and type(process["pid"]) is int and 0 < process["pid"] < 1 << 32 and
                command == [node, "--v8-pool-size=1", "main.js", mode], f"bad process: {target}")
        files = dict(receipt["apps"][label]["files"])
        if damaged:
            data = (target / "wwwroot/pack/delivery.json").read_bytes()
            original = bytes([data[0] ^ 1]) + data[1:]
            require(hashlib.sha256(original).hexdigest() == files["pack/delivery.json"], "wrong failure input")
            files["pack/delivery.json"] = process["manifest"]
        require(files["pack/delivery.json"] == process["manifest"], "wrong execution manifest")
        require(inventory(target / "wwwroot") == files, "staged artifact drift")
        rows.append(dict(mode=mode, label=label, damaged=damaged, process=digest(log), log=digest(raw),
                         result=validate(raw.read_text(encoding="utf-8").splitlines(), mode == "managed",
                                         label == "changed", False, receipt["buildId"], delivery, damaged=damaged)))
    for index in (1, 3, 5, 7):
        require(rows[index]["result"] == rows[0]["result"], "native/managed replay mismatch")
    require(rows[0]["log"] == rows[5]["log"] and rows[1]["log"] == rows[3]["log"] == rows[7]["log"],
            "baseline not restored")
    require(rows[4]["result"] == rows[6]["result"], "different mount failure")
    return rows


def verify_summary(summary, pin, runs):
    require(set(summary) == {"pin", "node", "nodeVersion", "runs"} and summary["pin"] == pin and
            valid_digest(summary["node"]) and
            re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+(?:[-+][0-9A-Za-z.-]+)?", summary["nodeVersion"]),
            "bad Node receipt")
    require(same_json(summary["runs"], runs), "different replay")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--node", type=Path)
    parser.add_argument("--summary-pin")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--work", type=Path)
    mode.add_argument("--audit", type=Path)
    args = parser.parse_args()
    build = args.build.resolve()
    receipt, delivery = inspect(build, args.pin, False)
    if args.audit:
        work = args.audit.resolve()
        require(digest(work / "summary.json") == args.summary_pin, "summary drift")
        summary = read(work / "summary.json")
        verify_summary(summary, args.pin, replay(work, receipt, delivery))
        print("verified", args.summary_pin)
        return
    if not args.node:
        parser.error("use --node with --work")
    work, node = args.work.resolve(), args.node.resolve()
    require(not work.is_relative_to(build), "external --work required")
    fingerprint = digest(node)
    version = subprocess.check_output([str(node), "--version"], text=True, timeout=30).strip()
    work.mkdir(parents=True)
    for index, (mode, label, damaged) in enumerate(CASES, 1):
        require(digest(node) == fingerprint, "Node changed before launch")
        target = work / f"run-{index}"
        src = build / ("publish-" + label) / "wwwroot"
        execute(node, src, target, mode, damaged, receipt["apps"][label])
        print(index, mode, label, damaged, read(target / "process.json")["exit"], flush=True)
    inspect(build, args.pin, False)
    require(digest(node) == fingerprint, "Node changed during execution")
    recorded = replay(work, receipt, delivery)
    summary = dict(pin=args.pin, node=fingerprint, nodeVersion=version, runs=recorded)
    verify_summary(summary, args.pin, recorded)
    write(work / "summary.json", summary)
    print("summary.json", digest(work / "summary.json"))


if __name__ == "__main__":
    main()
