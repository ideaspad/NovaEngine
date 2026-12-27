"""Only --window starts desktop Chrome. --check and --audit are fully offline."""
import argparse
import json
import math
import os
from pathlib import Path
import re
import secrets
import subprocess

from check import digest, inspect, read, recorded_path, require, same_json, valid_digest, validate, write

DRIVER = Path(__file__).with_name("window.mjs")
PHASES = ["listening", "launched", "navigation", "marker", "tail", "page-closed",
          "context-closed", "disconnected", "server-closed"]
CASES = (("native", "base"), ("managed", "base"), ("managed", "changed"), ("managed", "base"))


def setup(build, pin, receipt, mode, label):
    item = receipt["apps"][label]
    site = build / ("publish-" + label) / "wwwroot"
    common = {"index.html", "main.js", "pack/catalog.json", "pack/delivery.json",
              "pack/startup.pack", "pack/onDemand.pack"}
    if mode == "native":
        common.update(("native.mjs", "native.wasm"))
    else:
        js = "_framework/dotnet.js"
        common.add(js)
        config = (site / js).read_text(encoding="utf-8").split("/*json-start*/", 1)[1].split("/*json-end*/", 1)[0]
        boot = json.loads(config)
        require(boot["mainAssemblyName"] == "Render" and boot["linkerEnabled"] is True, "wrong game")
        for group in ("jsModuleNative", "jsModuleRuntime", "wasmNative", "coreAssembly", "assembly"):
            for asset in boot["resources"][group]:
                common.add("_framework/" + asset["name"])
    return dict(site=str(site), manifest=item["game"], receipt=pin, mode=mode, label=label,
                files={name: item["files"][name] for name in sorted(common)})


def validate_window(plan, report, delivery, build_id):
    token = plan["run"]
    origin = f"http://127.0.0.1:{plan['port']}/{token}/"
    url = origin + "index.html?game=" + plan["mode"]
    require(re.fullmatch("[0-9a-f]{32}", token) and report["url"] == url and
            all(report[k] == plan[k] for k in ("run", "manifest", "receipt")), "wrong page")
    require(report["errors"] == [], f"browser errors: {report['errors'][:2]}")
    require(re.fullmatch(r"[0-9]+(?:\.[0-9]+){3}", report["version"]) and
            re.fullmatch(r"[0-9]+(?:\.[0-9]+){2}", report["playwright"]), "invalid tool versions")
    require([row["name"] for row in report["lifecycle"]] == PHASES, "missing shutdown evidence")
    times = [row["at"] for row in report["lifecycle"]]
    require(all(type(t) in (int, float) and math.isfinite(t) and t > 0 for t in times) and times == sorted(times), "lifecycle order")
    tail = report["tail"]
    require(tail["surfaceIntact"] is True, "changed canvas or context")
    require(tail["visible"] == "visible" and tail["ready"] == "complete" and tail["href"] == url and
            tail["secure"] is True and "Headless" not in tail["userAgent"] and
            "Chrome/" + report["version"].split(".")[0] + "." in tail["userAgent"], "window state")
    witness = tail["witness"]
    require(type(witness["status"]) is int and witness["status"] == 0 and type(witness["ticks"]) is int and
            witness["mode"] == plan["mode"], "wrong result")
    frames = witness["frames"] + tail["frames"]
    require(len(witness["frames"]) == witness["ticks"] + 2 and len(tail["frames"]) == 2 and
            all(type(t) in (int, float) and math.isfinite(t) and t >= 0 for t in frames) and
            all(a < b for a, b in zip(frames, frames[1:])), "RAF progression")
    require(len(witness["contexts"]) == 1, "missing context")
    gl = witness["contexts"][0]
    renderer = gl["renderer"].strip().lower()
    vendor = gl["vendor"].strip().lower()
    # A nonempty name or a known vendor alone cannot distinguish an opaque
    # default context from an identified hardware renderer on desktop Chrome.
    require(gl["version"].startswith("WebGL 2.0") and vendor not in ("", "webkit", "default")
            and same_json([gl["width"], gl["height"]], [64, 32])
            and re.search(r"\b(nvidia|geforce|radeon|amd|intel|apple|adreno|qualcomm|mali|powervr)\b", renderer)
            and not any(s in vendor + " " + renderer for s in (
                "unknown", "unidentified", "swiftshader", "llvmpipe", "software", "warp", "basic render",
                "basic display", "softpipe", "swrast", "lavapipe")), "WebGL2 hardware required")
    types = {".html": "text/html", ".mjs": "text/javascript", ".js": "text/javascript",
             ".wasm": "application/wasm", ".pack": "application/octet-stream", ".json": "application/json"}
    expected = {f"/{token}/{name}": (value, (Path(plan["site"]) / name).stat().st_size, types[Path(name).suffix])
                for name, value in plan["files"].items()}
    for channel in ("traffic", "responses"):
        entries = list(report[channel])
        if channel == "traffic":
            icon = dict(path="/favicon.ico", status=204, bytes=0, sha256=None, contentType="text/plain")
            if icon in entries:
                entries.remove(icon)
        require(len(entries) == len(expected) and
                all(type(r["status"]) is int and r["status"] == 200 and type(r["bytes"]) is int for r in entries) and
                {r["path"]: (r["sha256"], r["bytes"], r.get("contentType")) for r in entries} == expected,
                f"wrong responses in {channel}")
    managed = plan["mode"] == "managed"
    stdout = [name for name in plan["files"] if name == "native.mjs" or
              (name.startswith("_framework/dotnet.native.") and name.endswith(".js"))]
    require(len(stdout) == 1, "ambiguous host")
    lines = []
    for msg in report["console"]:
        source = "main.js" if msg["text"].startswith(("EXIT ", "NovaHaloRender ")) else stdout[0]
        require(msg["type"] in ("log", "info") and msg["source"] == origin + source and
                msg["text"].splitlines() == [msg["text"]], "unexpected console source")
        lines.append(msg["text"])
    result = validate(lines, managed, plan["label"] == "changed", True, build_id, delivery)
    require(result["ticks"] == witness["ticks"], "different tick count")
    return dict(result=result, device=gl, version=report["version"], playwright=report["playwright"])


def perform(folder, args, base):
    folder.mkdir()
    scratch = folder / "temp"
    scratch.mkdir()
    plan = dict(base, run=secrets.token_hex(16), chrome=str(args.chrome), playwright=str(args.playwright),
                port=args.port)
    write(folder / "plan.json", plan)
    env = dict(os.environ, TMPDIR=str(scratch), TMP=str(scratch), TEMP=str(scratch),
               UV_THREADPOOL_SIZE="1", DEBUG="pw:browser", DEBUG_COLORS="0")
    for key in ("NODE_OPTIONS", "NODE_PATH", "PWDEBUG"):
        env.pop(key, None)
    command = [str(args.node), "--v8-pool-size=1", str(DRIVER)]
    with (folder / "driver.log").open("wb") as log:
        job = subprocess.run(command, cwd=folder, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=180)
    write(folder / "process.json", dict(command=command, exit=job.returncode))
    require(job.returncode == 0, f"failed browser run in {folder}")


def replay(folder, base, delivery, build_id):
    plan = read(folder / "plan.json")
    # An offline copy may be relocated. Preserve the original variant and launch paths.
    site = recorded_path(plan["site"])
    require(site.name == "wwwroot" and site.parent.name == "publish-" + base["label"], "wrong launch site")
    require(set(plan) == set(base) | {"run", "chrome", "playwright", "port"} and
            type(plan["port"]) is int and 1024 <= plan["port"] <= 65535, "invalid plan")
    recorded_path(plan["chrome"])
    recorded_path(plan["playwright"])
    plan["site"] = base["site"]
    require(all(plan[key] == value for key, value in base.items()), "different plan")
    process = read(folder / "process.json")
    command = process["command"]
    require(set(process) == {"exit", "command"} and type(process["exit"]) is int and process["exit"] == 0 and
            isinstance(command, list) and len(command) == 3 and command[1] == "--v8-pool-size=1" and
            recorded_path(command[0]).name.lower() in ("node", "node.exe") and
            recorded_path(command[2]).name == DRIVER.name, "wrong observer or exit")
    log = (folder / "driver.log").read_text(encoding="utf-8")
    pids = re.findall(r"pw:browser <launched> pid=(\d+)", log)
    profiles = re.findall(r"--user-data-dir=(.*?) --remote-debugging-pipe", log)
    require(len(pids) == len(profiles) == 1 and f"[pid={pids[0]}] <process did exit: exitCode=0, signal=null>" in log
            and f"[pid={pids[0]}] finished temporary directories cleanup" in log and
            "pw:browser <launching> " + plan["chrome"] + " " in log and "--headless" not in log
            and "--disable-gpu " not in log and "--disable-software-rasterizer" in log, "Chrome launch or exit")
    result = validate_window(plan, read(folder / "observed.json"), delivery, build_id)
    return dict(result, profile=profiles[0], run=plan["run"], mode=plan["mode"], label=plan["label"],
                hashes={n: digest(folder / n) for n in ("plan.json", "process.json", "observed.json", "driver.log")})


def tool_hashes(args):
    return dict(node=digest(args.node), chrome=digest(args.chrome), driver=digest(DRIVER),
                playwright=digest(args.playwright / "package.json"))


def verify_invocations(work):
    tools = read(work / "tools.json")
    require(set(tools) == {"node", "chrome", "driver", "playwright"} and
            all(valid_digest(v) for v in tools.values()) and tools["driver"] == digest(DRIVER),
            "unexpected tool receipt")
    launches = set()
    for index in range(1, len(CASES) + 1):
        folder = work / f"run-{index}"
        plan = read(folder / "plan.json")
        command = read(folder / "process.json")["command"]
        site = recorded_path(plan["site"])
        launches.add((plan["port"], plan["chrome"], plan["playwright"], *command, site.parents[1]))
    require(len(launches) == 1, "different tool or build roots across windows")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--check", action="store_true")
    action.add_argument("--audit", type=Path)
    action.add_argument("--window", type=Path, help="new external output. Requires reserved GPU, Chrome and port")
    parser.add_argument("--summary-pin")
    parser.add_argument("--port", type=int)
    for name in ("chrome", "node", "playwright"):
        parser.add_argument("--" + name, type=Path)
    args = parser.parse_args()
    for name, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, name, value.resolve())
    receipt, delivery = inspect(args.build, args.pin, True)
    plans = [setup(args.build, args.pin, receipt, *case) for case in CASES]
    if args.check:
        print(json.dumps(plans, indent=2))
        return
    work = args.window or args.audit
    if args.window:
        if not (args.chrome and args.node and args.playwright and args.port and 1024 <= args.port <= 65535):
            parser.error("--window needs --node, --chrome, --playwright and --port")
        require(not work.is_relative_to(args.build) and not work.is_relative_to(DRIVER.parent), "external output")
        work.mkdir(parents=True)
        tools = tool_hashes(args)
        write(work / "tools.json", tools)
    else:
        require(digest(work / "summary.json") == args.summary_pin, "summary drift")
    runs = []
    for index, base in enumerate(plans, 1):
        folder = work / f"run-{index}"
        if args.window:
            perform(folder, args, base)
            require(tool_hashes(args) == tools, "tool changed")
        runs.append(replay(folder, base, delivery, receipt["buildId"]))
    verify_invocations(work)
    require(len({r["profile"] for r in runs}) == len({r["run"] for r in runs}) == 4, "profile reuse")
    require(all(r["device"] == runs[0]["device"] and r["version"] == runs[0]["version"] and
                r["playwright"] == runs[0]["playwright"] for r in runs),
            "hardware drift")
    for key in ("draws", "images"):
        require(runs[0]["result"][key] == runs[1]["result"][key] == runs[3]["result"][key], "frame drift")
    result = dict(pin=args.pin, tools=digest(work / "tools.json"), runs=runs)
    inspect(args.build, args.pin, True)
    if args.window:
        write(work / "summary.json", result)
    else:
        require(same_json(read(work / "summary.json"), result), "replay disagreement")
    print("summary.json", digest(work / "summary.json"))


if __name__ == "__main__":
    main()
