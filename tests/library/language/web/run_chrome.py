"""Check a frozen browser-wasm tree, run two independent desktop Chrome instances, or audit their receipts."""
import argparse
import base64
import json
import math
import os
from pathlib import Path
import re
import secrets
import subprocess

from verify import digest, inventory, read, require, validate, expected_lines


DRIVER = Path(__file__).with_name("chrome.mjs").resolve()
LIFECYCLE = ["listening", "launched", "navigation", "marker", "tail", "page-closed",
             "context-closed", "disconnected", "server-closed"]
EVIDENCE = ("plan.json", "observed.json", "console.log", "process.json", "driver.log")


def hashes(folder):
    return {name: digest(folder / name) for name in EVIDENCE}


def write(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def inspect(app, pin):
    require(digest(app / "published.json") == pin, "unexpected publication receipt")
    record = read(app / "published.json")
    require(record["strict"] is True, "use a strict publication")
    game = app / "consumer/Game.cs"
    require(digest(game) == record["game"], "game mismatch")
    site = app / "publish/wwwroot"
    manifest = app / "manifest.json"
    require(digest(manifest) == record["manifest"], "manifest mismatch")
    files = read(manifest)
    require(inventory(site) == files, "deployed bytes differ")
    # Read the boot graph emitted by .NET 10, not file names from an older run.
    boot = (site / "_framework/dotnet.js").read_text(encoding="utf-8")
    config = json.loads(boot.split("/*json-start*/", 1)[1].split("/*json-end*/", 1)[0])
    require(config["mainAssemblyName"] == "Browser" and config["linkerEnabled"] is True, "unexpected boot")
    public = {"index.html", "main.js", "_framework/dotnet.js"}
    resources = config["resources"]
    require(all(len(resources[group]) == 1 for group in ("jsModuleNative", "jsModuleRuntime", "wasmNative"))
            and any(row["virtualPath"] == "Browser.wasm" for row in resources["assembly"]), "incomplete boot")
    for kind in ("jsModuleNative", "jsModuleRuntime", "wasmNative", "coreAssembly", "assembly"):
        for item in resources[kind]:
            name = "_framework/" + item["name"]
            require(name in files and name not in public, "missing or duplicate boot resource")
            if name.endswith(".wasm"):
                sri = "sha256-" + base64.b64encode(bytes.fromhex(files[name])).decode("ascii")
                require(item["hash"] == sri, "boot resource mismatch: " + name)
            if kind == "wasmNative":
                require(record["native"] == files[name], "native image mismatch")
            public.add(name)
    require({name + suffix for name in public for suffix in ("", ".gz", ".br")} == set(files),
            "unexpected published file set")
    return dict(receipt=pin, manifest=record["manifest"], site=str(site), native=record["native"],
                build=record["buildId"], lines=expected_lines(game), files={name: files[name] for name in sorted(public)})


def validate_page(plan, report):
    run = plan["run"]
    require(type(plan["port"]) is int and 1024 <= plan["port"] <= 65535, "invalid port")
    require(re.fullmatch(r"[a-f0-9]{32}", run) and report["run"] == run, "wrong run")
    base = f"http://127.0.0.1:{plan['port']}/{run}/"
    require(report["url"] == base + "index.html" and report["receipt"] == plan["receipt"] and
            report["manifest"] == plan["manifest"], "receipt mismatch")
    require(report["errors"] == [], "page errors: " + str(report["errors"])[:500])
    require([r["name"] for r in report["lifecycle"]] == LIFECYCLE, "incomplete lifecycle")
    stamps = [r["at"] for r in report["lifecycle"]]
    require(all(type(n) is int and n > 0 for n in stamps) and stamps == sorted(stamps), "event order")
    tail = report["tail"]
    require(tail["href"] == report["url"] and tail["ready"] == "complete" and tail["secure"] is True
            and tail["visible"] == "visible", "bad terminal state")
    require(re.fullmatch(r"\d+(?:\.\d+){3}", report["version"]) and
            "Chrome/" + report["version"].split(".")[0] + "." in tail["userAgent"], "browser identity")
    frames = tail["frames"]
    require(len(frames) == 2 and all(type(n) in (int, float) and math.isfinite(n) for n in frames)
            and 0 <= frames[0] < frames[1], "tail frames")
    expected = {f"/{run}/{name}": (pin, (Path(plan["site"]) / name).stat().st_size)
                for name, pin in plan["files"].items()}
    for channel in ("traffic", "responses"):
        seen = set()
        favicon = False
        for row in report[channel]:
            path = row["path"]
            if channel == "traffic" and path == "/favicon.ico" and row["status"] == 204:
                require(not favicon and row["bytes"] == 0 and row["sha256"] is None, "unexpected icon")
                favicon = True
                continue
            require(path in expected and path not in seen and row["status"] == 200 and
                    type(row["bytes"]) is int and (row["sha256"], row["bytes"]) == expected[path],
                    f"{channel} mismatch: {path}")
            seen.add(path)
        require(seen == set(expected), channel + " incomplete")
    messages = report["console"]
    native = [name for name in plan["files"] if name.startswith("_framework/dotnet.native.")
              and name.endswith(".js")]
    require(len(native) == 1, "wrong native script count")
    for row in messages:
        require(row["type"] in ("log", "info") and isinstance(row["text"], str), "unexpected console event")
        require(row["text"].strip() and row["text"].splitlines() == [row["text"]], "not a single log line")
        require(type(row["time"]) in (int, float) and math.isfinite(row["time"]) and row["time"] > 0,
                "invalid event time")
        source = "main.js" if row["text"].startswith(("RESULT ", "NovaWebPreflight ")) else native[0]
        require(row["source"] == base + source, "wrong console source")
    text = "\n".join(row["text"] for row in messages) + "\n"
    result = validate(text, plan["build"], plan["lines"])
    return result, text


def execute(settings, base, folder):
    folder.mkdir()
    run = secrets.token_hex(16)
    plan = dict(base, run=run, chrome=str(settings.chrome), playwright=str(settings.playwright), port=settings.port)
    write(folder / "plan.json", plan)
    scratch = folder / "temp"
    scratch.mkdir()
    env = dict(os.environ, TMPDIR=str(scratch), TEMP=str(scratch), TMP=str(scratch), UV_THREADPOOL_SIZE="1",
               DEBUG="pw:browser", DEBUG_COLORS="0")
    for key in ("NODE_OPTIONS", "NODE_PATH", "PWDEBUG"):
        env.pop(key, None)
    command = [str(settings.node), "--v8-pool-size=1", str(DRIVER)]
    with (folder / "driver.log").open("wb") as log:
        job = subprocess.run(command, env=env, cwd=folder, stdout=log, stderr=subprocess.STDOUT, timeout=180)
    write(folder / "process.json", dict(command=command, exit=job.returncode))
    require(job.returncode == 0, f"Chrome run failed, see {folder}")
    result, text = validate_page(plan, read(folder / "observed.json"))
    (folder / "console.log").write_text(text, encoding="utf-8", newline="\n")
    return {"run": run, "result": result, "hashes": hashes(folder)}


def check_process(plan, process, log):
    require(type(process["exit"]) is int and process["exit"] == 0, "driver exit")
    candidates = re.findall(r"pw:browser <launched> pid=(\d+)", log)
    require(len(candidates) == 1 and "pw:browser <launching> " + plan["chrome"] + " " in log,
            "expected one Chrome launch")
    pid = "[pid=" + candidates[0] + "] "
    require(log.count(pid + "<process did exit: exitCode=0, signal=null>") == 1 and
            pid + "finished temporary directories cleanup" in log, "Chrome exit or cleanup incomplete")
    require("--headless " in log and "--disable-gpu " in log and "--remote-debugging-pipe" in log,
            "browser flags changed")
    profiles = re.findall(r"--user-data-dir=(.*?) --remote-debugging-pipe", log)
    require(len(profiles) == 1 and "playwright_chromiumdev_profile-" in profiles[0], "missing fresh profile")
    return profiles[0]


def audit(base, folder, pin):
    require(digest(folder / "summary.json") == pin, "summary changed")
    summary = read(folder / "summary.json")
    require(all(summary[key] == base[key] for key in ("receipt", "manifest", "native")), "wrong deployment")
    require(len(summary["runs"]) == 2 and len({r["run"] for r in summary["runs"]}) == 2, "reused or absent run")
    profiles, identities = set(), set()
    for index, row in enumerate(summary["runs"], 1):
        current = folder / f"run-{index}"
        require(row["hashes"] == hashes(current), "raw evidence drift")
        plan = read(current / "plan.json")
        # A transferred receipt can point to the old location. Use only the independently pinned local tree.
        plan["site"] = base["site"]
        require({key: plan[key] for key in base} == base and plan["run"] == row["run"], "input mismatch")
        process = read(current / "process.json")
        profiles.add(check_process(plan, process, (current / "driver.log").read_text(encoding="utf-8")))
        report = read(current / "observed.json")
        result, text = validate_page(plan, report)
        identities.add((plan["chrome"], plan["playwright"], plan["port"], report["version"],
                        report["playwright"], row["hashes"]["console.log"]))
        require(row["result"] == result and (current / "console.log").read_bytes() == text.encode(), "replay mismatch")
    require(len(profiles) == 2 and len(identities) == 1, "profile reused or different execution")
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", required=True, type=Path)
    parser.add_argument("--pin", required=True, help="pinned SHA256 of published.json")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="no browser or network")
    mode.add_argument("--audit", type=Path, help="offline review of an existing complete run")
    mode.add_argument("--out", type=Path, help="new directory for two real Chrome launches")
    parser.add_argument("--summary-pin")
    for key in ("node", "chrome", "playwright"):
        parser.add_argument("--" + key, type=Path)
    parser.add_argument("--port", type=int)
    args = parser.parse_args()
    for name, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, name, value.resolve())
    base = inspect(args.app, args.pin)
    if args.check:
        print(json.dumps(base, indent=2))
        return
    if args.audit:
        if not args.summary_pin:
            parser.error("--audit needs --summary-pin from the original run")
        print(json.dumps(audit(base, args.audit, args.summary_pin), indent=2))
        return
    if not (args.node and args.chrome and args.playwright and args.port and 1024 <= args.port <= 65535):
        parser.error("--out needs --node, --chrome, --playwright (playwright-core folder) and a reserved --port")
    require(not args.out.is_relative_to(args.app) and not args.out.is_relative_to(DRIVER.parent), "external --out required")
    tools = {"chrome": digest(args.chrome), "node": digest(args.node), "driver": digest(DRIVER),
             "playwright": digest(args.playwright / "package.json"), "validator": digest(Path(__file__))}
    args.out.mkdir(parents=True)
    runs = []
    for number in (1, 2):
        runs.append(execute(args, base, args.out / f"run-{number}"))
        require(inspect(args.app, args.pin) == base, "publication changed")
        require(digest(args.chrome) == tools["chrome"], "browser changed")
    summary = args.out / "summary.json"
    write(summary, dict(receipt=base["receipt"], manifest=base["manifest"], native=base["native"], tools=tools, runs=runs))
    pin = digest(summary)
    audit(base, args.out, pin)
    print("summary.json", pin)


if __name__ == "__main__":
    main()
