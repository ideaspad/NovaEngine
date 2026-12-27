"""Offline verification of an update run's browser, site and HTTP transcript.

The caller binds results.json to its session and checks command semantics.
No path or command taken from the captured Chrome launch is executed or opened.
"""
import ast
import hashlib
import json
import math
from pathlib import Path, PureWindowsPath
import re


TRACE = Path(__file__).resolve().parents[1]
RUNNER = TRACE / "browser.py"
LAUNCHER = TRACE.parent / "resources/graphics/browser.py"
JS, WASM = "nova_trace_app.js", "nova_trace_app.wasm"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique(fields):
    obj = dict(fields)
    require(len(obj) == len(fields), "duplicate JSON key")
    return obj


def number(value):
    require(type(value) in (int, float) and math.isfinite(value), "expected finite number")
    return value


def decode(data):
    return json.loads(data, object_pairs_hook=unique, parse_float=lambda s: number(float(s)),
                      parse_constant=lambda s: number(float(s)))


def match(row, **fields):
    # Python normally considers True, 1, and 1.0 interchangeable even inside
    # dictionaries. Compare typed JSON, including the nested raw reply.
    for key, expected in fields.items():
        require(json.dumps(row[key], sort_keys=True) == json.dumps(expected, sort_keys=True),
                f"Web evidence mismatch: {key}")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def checked(path, pin):
    require(path.is_file() and not path.is_symlink(), f"expected regular file {path}")
    data = path.read_bytes()
    require(sha(data) == pin, f"changed file {path}")
    return data


def page(runner, ship):
    # Read the trusted runner's exact template without importing its server.
    templates = {s.targets[0].id: ast.literal_eval(s.value) for s in ast.parse(runner).body
                 if isinstance(s, ast.Assign) and isinstance(s.targets[0], ast.Name)
                 and s.targets[0].id in ("PAGE", "CONTROL")}
    return templates["PAGE"].replace("/*CONTROL*/", "" if ship else templates["CONTROL"])


def deployment(folder, build, fixtures, summary):
    profile, branch = summary["profile"], summary["branch"]
    ship = profile == "ship"
    result = decode(checked(build / "results.json", summary["build"]))
    match(result, mode="WebGL2", executed=False)
    for key in ("inputs", "tools", "sdk"):
        checked(build / (key + ".json"), result[key])
    app = result["applications"][profile]
    require(set(app) == {JS, WASM}, "wrong Web application")
    for name in app:
        body = checked(build / ("build-" + profile) / name, app[name])
        if name == WASM:
            require(body.startswith(b"\0asm\1\0\0\0"), "wrong Wasm header")
        else:
            for marker in (b"novaReceive", b"novaReply"):
                require((marker in body) == (not ship), "unexpected control bridge configuration")

    inputs = decode(checked(fixtures / "summary.json", summary["fixtures"]))
    groups = decode(checked(fixtures / "argv.json", inputs["argv"]))
    args = ["--play"] if ship else ["--update-read" if summary["readOnly"] else "--update", summary["run"]]
    files = {}
    for name in branch:
        key = ("s/web/" if ship else "d/web/") + name
        root = fixtures / "out" / key
        delivery = decode(checked(root / "delivery.json", inputs["files"][key + "/delivery.json"]))
        match(delivery, target="web", profile="shipping" if ship else "development", abi=3 if ship else 1)
        group = [key, "web", delivery["profile"], str(delivery["abi"]),
                 delivery["compatibility"], inputs["files"][key + "/delivery.json"]]
        require(group == groups[key], f"wrong arguments for {key}")
        args.extend(group)
        items = {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"}
        entries = [delivery["catalog"], *delivery["packs"].values()]
        require(("sourceMap" in delivery) != ship, "wrong source-map profile")
        if not ship:
            items.add("sources.json")
            entries.append(delivery["sourceMap"])
        require({e["file"] for e in entries} == items - {"delivery.json"} and
                {p.name for p in root.iterdir()} == items, f"incomplete delivery {key}")
        for item in items:
            path = key + "/" + item
            files[path] = inputs["files"][path]
            checked(root / item, files[path])
        for entry in entries:
            require(files[key + "/" + entry["file"]] == entry["sha256"], "wrong delivery entry digest")

    match(summary, argv=args, artifacts=app)
    runner = checked(RUNNER, summary["runner"])
    checked(LAUNCHER, summary["launcher"])
    site = folder / "site"
    manifest = decode(checked(folder / "site.json", summary["site"]))
    expected = {**app, **files}
    require(set(manifest) == {*expected, "index.html", "plan.json"}, "wrong deployment file set")
    paths = {site / name for name in manifest}
    paths.update(site / parent for name in manifest for parent in Path(name).parents)
    require(set(site.rglob("*")) == paths - {site} and all(not p.is_symlink() for p in paths),
            "missing, linked or unexpected deployed entry")
    contents = {name: checked(site / name, pin) for name, pin in manifest.items()}
    require(all(manifest[k] == v for k, v in expected.items()), "deployment differs from build or fixtures")
    require(decode(contents["plan.json"]) == dict(argv=args, files=files, artifacts=app), "unexpected startup plan")
    require(contents["index.html"].decode().replace("\r\n", "\n") == page(runner, ship), "wrong browser entry page")
    return contents


def lifecycle(summary, command, process, raw):
    port = summary["port"]
    chrome = PureWindowsPath(summary["chromePath"])
    profile = PureWindowsPath(summary["userDataDir"])
    require(type(port) is int and 1 <= port <= 65535, "invalid local port")
    require(chrome.is_absolute() and chrome.name.lower() == "chrome.exe" and
            profile.is_absolute() and profile.name == "profile" and
            re.fullmatch("[a-f0-9]{64}", summary["chrome"]) and int(summary["chrome"], 16),
            "invalid browser identity")
    args = [str(chrome), "--enable-gpu", "--use-angle=d3d11", "--disable-software-rasterizer",
            "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
            "--disable-extensions", "--disable-background-timer-throttling", "--disable-backgrounding-occluded-windows",
            "--window-size=640,480", "--user-data-dir=" + str(profile),
            "--disable-features=CalculateNativeWinOcclusion", f"--app=http://127.0.0.1:{port}/index.html"]
    match(command, argv=args, chrome=summary["chrome"], showWindow=4)
    match(process, pid=summary["pid"], forced=False, exit=0)
    handles = process["closedWindows"]
    require(type(process["pid"]) is int and 0 < process["pid"] < 2**32 and type(handles) is list and
            handles and all(type(h) is int and 0 < h < 2**64 for h in handles) and len(set(handles)) == len(handles),
            "missing process or window close evidence")
    timeout = number(command["timeoutSeconds"])
    duration = number(summary["durationMs"])
    reported = number(process["reportedMs"])
    require(1 <= timeout <= 540 and 0 < reported <= timeout * 1000 + 200 and
            reported <= number(process["elapsedMs"]) <= duration + 1, "invalid Chrome exit sequence")
    require(type(raw["start"]) is int and type(raw["end"]) is int and
            0 < number(summary["started"]) * 1000 <= raw["start"] + 1 and
            0 < raw["end"] - raw["start"] <= reported + 1, "invalid page lifetime")


def application(raw, summary):
    require("error" not in raw, "browser reported an error")
    match(raw, **{k: summary[k] for k in ("agent", "start", "end", "code", "argv", "stdout", "stderr",
                                         "contexts", "events", "replies", "artifacts")})
    agent = raw["agent"]
    require("Windows NT" in agent and re.search(r"\bChrome/[1-9][0-9]*(?:\.\d+){3}\b", agent)
            and not re.search("Headless|Edg/|OPR/", agent),
            "expected desktop Chrome")
    renderer = summary["renderer"]
    require(raw["contexts"] and renderer.startswith("ANGLE (") and "D3D11" in renderer and
            not re.search("swiftshader|llvmpipe|lavapipe|software|warp|basic render|softpipe|swrast", renderer, re.I),
            "expected hardware ANGLE D3D11")
    for context in raw["contexts"]:
        match(context, width=64, height=32, renderer=renderer)
        require(context["version"].startswith("WebGL 2.0"), "expected WebGL2")
    lines = raw["stdout"]
    require(type(lines) is list and len(lines) >= 3 and
            [line for line in lines if line.startswith("browser=start")] == ["browser=start raf=1"] and
            sum(line.startswith("browser=exit") for line in lines) == 1, "missing or repeated launch")
    end = re.fullmatch(r"browser=exit status=0 raf=([1-9]\d*)", lines[-1])
    stats = re.fullmatch(r"statistics ticks=(\d+) games=(\d+) submitted=(\d+) presented=(\d+)", lines[-2])
    require(end and stats and stats[1] == end[1] and int(stats[2]) > 0 and
            0 < int(stats[4]) <= int(stats[3]), "missing application stop or frame evidence")
    count = raw["replies"]
    require(type(count) is int and 0 <= count <= int(end[1]) and
            (count == 0) == (summary["profile"] == "ship"), "unexpected exchange count")


def exchange_rows(body):
    rows = []
    for serial, line in enumerate(body.splitlines(), 1):
        row = decode(line)
        match(row, id=serial)
        command = row["request"]
        require(type(command) is str and 0 < len(command) <= 2048 and command.isascii() and command.isprintable()
                and number(row["elapsedMs"]) >= 0, f"invalid Web command {serial}")
        wire = row["responseRaw"].encode("utf-8")
        require(0 < len(wire) <= 65536 and b"\n" not in wire and b"\r" not in wire and
                type(row["response"]) is dict, f"invalid Web reply {serial}")
        match(row, response=decode(wire))
        rows.append(row)
    return rows


def traffic(summary, entries, files, rows, raw):
    # Chrome may request its icon at any point. The in-page loader fetches
    # everything else before callMain and never overlaps two exchanges.
    downloads = {"/" + name: data for name, data in files.items()}
    pending = None
    received = 0
    complete = False
    start = summary["started"]
    previous = start
    for entry in entries:
        at = number(entry["at"])
        require(previous <= at <= start + (summary["durationMs"] + 1) / 1000, "invalid HTTP chronology")
        previous = at
        url = entry["url"]
        if entry["method"] == "GET":
            if url == "/favicon.ico":
                match(entry, status=204, bytes=0, sha256=sha(b""))
            else:
                require(url in downloads, f"unexpected or duplicate download {url}")
                data = downloads.pop(url)
                match(entry, status=200, bytes=len(data), sha256=sha(data))
            continue

        require(not downloads and not complete and at * 1000 + 1 >= summary["start"], "POST outside active page")
        request, response = b"", b""
        if url == "/receive":
            require(pending is None and summary["profile"] != "ship", "unexpected receive")
            if entry["sha256"] == sha(b"null"):
                response = b"null"
            else:
                require(received < len(rows), "unmatched receive")
                pending = rows[received]
                response = json.dumps({"id": pending["id"], "line": pending["request"]}).encode("ascii")
        elif url == "/complete":
            require(pending is None and received == len(rows) and at * 1000 + 1 >= summary["end"],
                    "premature browser completion")
            request = raw
            complete = True
        else:
            require(pending is not None and url == f"/reply/{pending['id']}", f"unexpected response {url}")
            request = pending["responseRaw"].encode("utf-8")
            received += 1
            pending = None
        match(entry, method="POST", status=200 if url == "/receive" else 204,
              bytes=len(response), sha256=sha(response), bodyBytes=len(request), bodySha256=sha(request))
    require(complete and received == summary["replies"], "incomplete Web exchange log")


def verify(folder, build, fixtures, profile, run, branch, *, read_only=False):
    """Return the checked browser summary and exchanges in original HTTP order."""
    folder = Path(folder)
    ship = profile == "ship"
    require(profile in ("dev", "fault", "ship") and branch in (("A",) if ship else ("AB", "PQ")) and
            type(read_only) is bool and not (ship and read_only), "invalid update profile")
    require(re.fullmatch("[a-f0-9]{16}", run) and int(run, 16), "invalid run")
    try:
        summary = decode((folder / "results.json").read_bytes())
        match(summary, target="web", mode="window", profile=profile, branch=branch, readOnly=read_only,
              run=run, expectLoss=False, browserExit=0, ok=True, hardware=True, errors=[], stderr=[], events=[], code=0)

        def load(key, suffix=".json"):
            return checked(folder / (key + suffix), summary[key])

        body = load("raw")
        raw = decode(body)
        lifecycle(summary, decode(load("command")), decode(load("lifecycle")), raw)
        application(raw, summary)
        files = deployment(folder, Path(build), Path(fixtures), summary)
        rows = exchange_rows(load("exchanges", ".jsonl"))
        traffic(summary, decode(load("requests")), files, rows, body)
        return summary, rows
    except (KeyError, TypeError, AttributeError, IndexError, OSError, OverflowError, RecursionError) as exc:
        raise ValueError(f"invalid Web evidence in {folder}: {exc}") from exc
