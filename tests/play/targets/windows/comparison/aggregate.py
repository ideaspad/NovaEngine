"""PLPORT-01. Compare pinned, previously replayed Windows captures offline."""
import argparse
from collections import defaultdict
from datetime import datetime
from hashlib import sha256, file_digest
import json
import math
from pathlib import Path, PureWindowsPath
import re
from statistics import median
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[5]
ROUTES = {tag + "_" + suffix: (game, profile)
          for tag, game in (("fall", "starfall"), ("port", "starport"))
          for suffix, profile in (("pack", "pack"), ("play", "preview"))}
NEED = {"boot": 1, "budget": 3, "soak": 1}
STREAMS = ("presentCall", "osDisplay", "output")
MIB = 1024 ** 2


def require(value, message):
    if not value:
        raise ValueError(message)


def encode(data):
    return (json.dumps(data, ensure_ascii=False, sort_keys=True, allow_nan=False, indent=2)
            + "\n").encode("utf-8")


def pin(data):
    return sha256(data).hexdigest()


def parse(data):
    def unique(items):
        row = dict(items)
        require(len(row) == len(items), "duplicate JSON key")
        return row
    return json.loads(data, object_pairs_hook=unique)


def check_inventory(root, inventory):
    # Enumerate the actual tree. Never derive a read path from untrusted inventory keys.
    seen = set()
    for path in root.rglob("*"):
        require(path.resolve(strict=True) == path, "redirected evidence")
        if path.is_file() and path != root / "report.json":
            name = path.relative_to(root).as_posix()
            with path.open("rb") as f:
                require(file_digest(f, "sha256").hexdigest() == inventory.get(name),
                        f"extra or changed evidence: {name}")
            seen.add(name)
    require(seen == inventory.keys(), "missing evidence")


def number(x):
    return type(x) in (int, float) and math.isfinite(x) and x >= 0


def same(a, b):
    require(number(a) and number(b) and abs(a - b) < 1e-6, "inconsistent duration or coverage")


def check_stats(stats, duration):
    n, m = stats["samples"], stats["intervals"]
    require(type(n) is int and type(m) is int and n >= 0 and 0 <= m <= max(n - 1, 0)
            and stats["excludedPairs"] == max(0, n - 1 - m), "invalid sample count")
    for field in ("observedMs", "uncoveredMs", "edgeMs", "breakMs", "maxUncoveredMs"):
        require(number(stats[field]), "invalid coverage")
    same(stats["observedMs"] + stats["uncoveredMs"], duration)
    same(stats["edgeMs"] + stats["breakMs"], stats["uncoveredMs"])
    require(stats["maxUncoveredMs"] <= stats["uncoveredMs"], "impossible gap")
    percentiles = [stats[k] for k in ("p50Ms", "p95Ms", "p99Ms", "maxMs")]
    if m:
        require(all(map(number, percentiles)) and percentiles == sorted(percentiles)
                and percentiles[-1] <= stats["observedMs"], "invalid intervals")
    else:
        require(percentiles == [None] * 4 and not stats["observedMs"], "missing intervals")


def scaled_binding(plan, perf, trace, read):
    """Check the driver-replayed scaled path against the same install and process."""
    proof, binding = plan.get("visible"), perf.get("visible")
    require((proof is None) == (binding is None), "missing scaled proof")
    if proof is None:
        return False
    inputs, version = plan["inputs"], plan["version"]
    profile = inputs["profile"]
    schema = {"pack": "nova.play.player.v1", "preview": "nova.play.realtime-preview.v1"}[profile]
    require(plan["route"] in ("port_pack", "port_play") and trace["profile"] == profile
            and trace["schema"] == schema and trace["divisor"] == 2
            and trace["canvas"] == [1080, 1800] and trace["size"] == [540, 900]
            and trace["argv"] == [str(PureWindowsPath(plan["app"]) / "Starport.exe")],
            "wrong scaled profile, geometry or command")
    entry, = [row for row in read("receipt.json")["entries"]
              if (row["package"]["name"], row["package"]["profile"]) == ("Starport", profile)]
    screen = read("display/report.json")
    require(screen["visible"] == binding and screen["pid"] == trace["pid"]
            and screen["version"] == version and screen.get("profile", "pack") == profile
            and (profile == "pack" or screen["playerSchema"] == schema)
            and proof == {k: binding[k] for k in ("buildPin", "pixelsPin")}
            and proof["buildPin"] == entry["build"]["pin"]
            and binding["baselinePin"] == inputs["baselinePin"] == trace["health"]["baselineSha256"]
            and binding["hostPin"] == inputs["hostPin"] and trace["exePin"] == inputs["exePin"]
            and all(trace[k] == inputs["A"][k] for k in ("modulePin", "manifestPin"))
            and binding["business"] == dict(version=version, modulePin=inputs[version]["modulePin"],
                                            manifestPin=inputs[version]["manifestPin"]),
            "wrong scaled identity or business")
    pixels = binding["pixels"]
    require(pixels["pin"] == proof["pixelsPin"] and pixels.get(profile) == proof["buildPin"]
            and set(pixels).intersection(("preview", "pack")) == {profile}
            and pixels["frames"] == 3 and pixels["checked"] == 3 * 540 * 900 and pixels["differences"] == 0,
            "wrong scaled pixels")
    modules = {"starport.exe": inputs["exePin"], "nova.desktop.dll": inputs["hostPin"],
               "novasurface.dll": binding["surfacePin"]}
    if profile == "preview":
        direct = binding.get("directPreviewPin")
        require(direct and pixels.get("directPreview") == direct
                and pixels.get("surface") == binding["surfacePin"], "wrong preview adapters")
        modules["novadirectpreview.dll"] = direct
    else:
        require("directPreviewPin" not in binding and "directPreview" not in pixels, "mixed pack adapters")
    require(trace["observations"] and all(row["modulePins"].get(k) == value
            for row in trace["observations"] for k, value in modules.items()), "wrong scaled process modules")
    return True


def measurement(result, trace, inventory, read):
    plan, perf, period = result["plan"], result["performance"], result["period"]
    kind, activity = plan["window"], result["workload"]
    require(kind in ("budget", "soak") and plan["schema"] == "nova.play.desktop.soak.v1"
            and plan["kind"] == "release" and plan["inputs"] == plan["original"]
            and plan["probePin"] is None and result["detailed"] is None, "smoke or diagnostic")
    warm, length = (30, 120) if kind == "budget" else (0, 1800)
    start = period["start"]
    begin = round(start * 1e9) + warm * 10**9
    stop = begin + length * 10**9
    require((period["warmup"], period["duration"]) == (warm, length)
            and trace["ready"] <= start <= trace["steps"][0]["start"]
            and start + warm + length <= trace["steps"][-1]["time"] <= period["end"] <= trace["closeTime"]
            and perf["windowNs"] == [begin, stop], "wrong measurement window")
    require(activity["cycles"] == len(activity["rounds"]) > 0
            and activity["restores"] == len(activity["pauses"]) > 0
            and activity["captures"] > 0 and activity["taps"] > 0, "missing play or restore")
    require(perf["schema"] == "nova.soak.metrics.v1" and perf["physicalDisplay"] is None
            and all(inventory[name] == p for name, p in perf["pins"].items())
            and perf["pins"]["play/capture.json"] == inventory["play/capture.json"]
            and (perf["game"], perf["profile"]) == ROUTES[plan["route"]]
            and perf["version"] == plan["version"] and perf["divisor"] == trace["divisor"]
            and perf["pid"] == result["processExit"]["pid"] == trace["pid"]
            and result["processExit"]["exitCode"] == 0 and trace["health"] == result["health"],
            "mixed performance source")
    spans = []
    for interval in activity["foreground"]:
        a = max(begin, round(interval["start"] * 1e9))
        b = min(stop, round(interval["end"] * 1e9))
        if a < b:
            require(not spans or spans[-1][1] <= a, "foreground overlap")
            if spans and spans[-1][1] == a:
                spans[-1][1] = b
            else:
                spans.append([a, b])
    require(spans and perf["foregroundNs"] == spans, "wrong foreground")
    active = sum(b - a for a, b in spans) / 1e6
    same(perf["nonForegroundMs"], length * 1000 - active)
    require(0 <= perf["suspensionMs"] <= perf["nonForegroundMs"], "wrong suspension")
    visible = scaled_binding(plan, perf, trace, read)
    for section, ms in (("wall", length * 1000), ("foreground", active)):
        data = perf[section]
        same(data["durationMs"], ms)
        for key in (*STREAMS, "process", "gpu", "runtime"):
            stats = data[key]
            if stats is None and key in STREAMS:
                continue
            check_stats(stats, ms)
            if key in STREAMS:
                same(stats["fps"], stats["samples"] * 1000 / ms)
        if data["osDisplay"] is not None:
            require(data["presentCall"] is not None and perf["presentMonError"] is None
                    and (trace["divisor"] == 1 or visible), "unverified display path")
        require((data["output"] is not None) == plan["output"], "output observer mismatch")
    window_actions = [(s["op"], s["name"], s.get("logical")) for s in trace["steps"]
                      if begin <= round(s["start"] * 1e9) <= stop]
    return dict(window=kind, wall=perf["wall"], foreground=perf["foreground"],
                windowActionsPin=pin(encode(window_actions)), period=period,
                nonForegroundMs=perf["nonForegroundMs"], suspensionMs=perf["suspensionMs"],
                board=perf["board"], visibleProof=plan.get("visible"), output=plan["output"],
                outputObserver=perf["outputObserver"],
                presentMonError=perf["presentMonError"], visible=perf.get("visible"),
                workload={k: activity[k] for k in ("cycles", "taps", "captures", "restores")},
                peakWorkingSetBytes=result["processExit"]["peakWorkingSetBytes"],
                peakCommitBytes=result["processExit"]["peakCommitBytes"])


def boot(report):
    rows = report["rows"]
    require(report["schema"] == "nova.play.desktop.boot.v1" and report["ok"] is True
            and report["runs"] == len(rows) == 20 and "failure" not in report
            and ("confirmation" in report) == (report["version"] == "B")
            and report["summary"]["requested"] == report["summary"]["observed"] == 20
            and report["summary"]["complete"] is True and len({row["local"] for row in rows}) == 1
            and all(a["end"] < b["start"] for a, b in zip(rows, rows[1:])), "incomplete boot series")
    metrics = {}
    for key in ("firstCorrectMs", "inputToFeedbackMs", "coldStartMs", "peakWorkingSetBytes",
                "peakCommitBytes"):
        values = sorted(row["counters" if key.endswith("Bytes") else "timing"][key] for row in rows)
        stats = dict(min=values[0], p50=values[9], p95=values[18], p99=values[19],
                     max=values[19], mean=round(sum(values)/20, 3))
        require(all(map(number, values)) and report["summary"]["metrics"][key] == stats,
                "boot distribution mismatch")
        metrics[key] = stats
    times = [r["timing"]["coldStartMs"] for r in rows]
    slowest = times.index(max(times)) + 1
    require(report["summary"]["slowest"] == slowest, "wrong slowest boot")
    return dict(window="boot", metrics=metrics, coldStartMs=times, slowest=slowest, cache=report["cache"])


def load(path, expected, public, origins, launches):
    raw = path.read_bytes()
    require(path.name == "report.json" and pin(raw) == expected, "report pin or filename mismatch")
    data, root = parse(raw), path.parent
    inventory = data["inventory"]
    is_boot = "result" not in data
    plan = data if is_boot else data["result"]["plan"]
    route, version, inputs = plan["route"], plan["version"], plan["inputs"]
    require(route in ROUTES and version in ("A", "B") and public == plan["publicPin"]
            == inventory["public.json"] and (inputs["application"], inputs["profile"]) == ROUTES[route],
            "wrong batch, game, profile or version")
    require(origins.setdefault(route, inputs) == inputs
            and origins.setdefault("oracle", plan["oracle"]) == plan["oracle"], "changed inputs")
    check_inventory(root, inventory)

    def read(name):
        b = (root / name).read_bytes()
        require(pin(b) == inventory[name], "changed evidence during review")
        return parse(b)

    cfg = read("public.json")
    game, profile = ROUTES[route]
    product = read("matrix.json")[game.capitalize()][profile]
    require(inventory["receipt.json"] == cfg["receiptPin"] and inventory["matrix.json"] == cfg["matrixPin"]
            and inputs["sdkPin"] == cfg["sdkPin"] and inputs["trustPin"] == cfg["trustPin"]
            and product["app"] == plan["app"]
            and product["aManifestPin"] == inputs["A"]["manifestPin"] == inventory["manifest.json"]
            and product["manifestPin"] == inputs["B"]["manifestPin"], "mixed sealed packages")
    capture_keys = set()
    view = None

    def capture(folder, row=None):
        nonlocal view
        key = folder + "/capture.json"
        trace = read(key)
        h = trace["health"]
        generation = 0 if version == "A" else (3 if is_boot and folder != "confirm" else 2)
        require(trace["ok"] is True and trace["exitCode"] == 0 and trace["app"] == plan["app"]
                and trace["pid"] == h["pid"] and h["version"] == version and h["generation"] == generation
                and (h["application"], h["profile"]) == (game, profile)
                and h["moduleSha256"] == inputs[version]["modulePin"]
                and h["manifestSha256"] == inputs[version]["manifestPin"]
                and h["recovery"] is None and h == read(folder + "/health.json"), "wrong process")
        if row is not None:
            require((row["capturePin"], row["pid"], row["start"], row["end"], row["birth"])
                    == (inventory[key], trace["pid"], trace["start"], trace["end"], h["startUtc"]),
                    "wrong cold launch")
            if folder != "confirm":
                same(row["timing"]["coldStartMs"], round((row["visible"]["feedback"] - trace["start"])*1000, 3))
        start, end = (datetime.fromisoformat(trace[k]) for k in ("startedUtc", "endedUtc"))
        require(start <= datetime.fromisoformat(h["startUtc"]) <= end, "birth outside capture")
        launches.append((start, end))
        layout = {k: trace[k] for k in ("canvas", "size", "divisor", "dpi", "clock", "input", "capture", "focusMode")}
        require(view is None or view == layout, "mixed views in launch series")
        view = layout
        if folder != "confirm":
            actions = [[s["op"], s["name"], s.get("logical")] for s in trace["steps"]
                       if s["op"] != "capture" or not is_boot]
            require(actions, "no workload")
            capture_keys.add(pin(encode(actions)))
        return trace

    if is_boot:
        result = boot(data)
        if version == "B":
            capture("confirm", data["confirmation"])
        for i, row in enumerate(data["rows"], 1):
            capture(f"{i:02}", row)
    else:
        require(read("plan.json") == plan, "wrong plan")
        result = measurement(data["result"], capture("play"), inventory, read)
    require(len(capture_keys) == 1, "mixed actions")
    return dict(result, route=route, version=version, view=view, actionsPin=capture_keys.pop(),
                baselinePin=inputs["baselinePin"], activeModulePin=inputs[version]["modulePin"],
                reportPin=expected)


def compare(rows):
    keys = ("view", "actionsPin", "windowActionsPin", "workload", "board", "visibleProof", "output", "cache")
    return [k for k in keys if len({pin(encode(r.get(k))) for r in rows}) > 1]


def field(row, path, divisor=1):
    for key in path.split("."):
        if row is None:
            return None
        row = row.get(key)
    return row / divisor if row is not None and divisor != 1 else row


def across(rows):
    if len(rows) != 3 or compare(rows):
        return {}
    metrics = {}
    for key in ("presentCall.p99Ms", "osDisplay.p99Ms", "output.p99Ms",
                "process.cpuNs", "runtime.allocatedBytes", "runtime.pauseMs"):
        values = [field(r["foreground"], key) for r in rows]
        if None not in values:
            metrics[key] = dict(low=min(values), median=median(values), high=max(values))
    return metrics


def replay_report(path, row, oracle, visible):
    """Replay only with the repository's original drivers, never an executable from the index."""
    booting = row["window"] == "boot"
    driver = ROOT / "tests/play/desktop" / ("boot_times" if booting else "soak") / "run.py"
    cmd = [sys.executable, "-I", "-B", "-S"]
    if sys.flags.optimize:
        cmd.append("-O")
    cmd += ["-X", "utf8", str(driver), "replay", "--out", str(path.parent), "--pin", row["reportPin"]]
    if not booting:
        require(oracle is not None, "supply --oracle to replay a continuous run")
        cmd += ["--oracle", str(oracle.resolve(strict=True))]
        proof = row.get("visibleProof")
        if proof:
            profile = ROUTES[row["route"]][1]
            require(visible.get(profile), f"supply --visible-{profile} BUILD PIXELS for this capture")
            build, pixels = visible[profile]
            cmd += ["--visible-build", str(build.resolve(strict=True)), "--build-pin", proof["buildPin"],
                    "--pixels", str(pixels.resolve(strict=True)), "--pixels-pin", proof["pixelsPin"]]
    result = subprocess.run(cmd, cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE)
    require(result.returncode == 0, f"{driver.parent.name} replay exited with {result.returncode}")
    reply = parse(result.stdout)
    require(reply["pin"] == row["reportPin"] and reply["route"] == row["route"]
            and reply["version"] == row["version"] and reply["ok" if booting else "verified"] is True,
            "driver did not verify this report")


def aggregate(index, partial, out, *, index_pin=None, replay=None):
    raw = index.read_bytes()
    if index_pin is not None:
        require(pin(raw) == index_pin, "index pin mismatch")
    obj = parse(raw)
    require(set(obj) <= {"publicPin", "reports", "uncovered"} and re.fullmatch("[0-9a-f]{64}", obj["publicPin"])
            and type(obj["reports"]) is list and len(obj["reports"]) <= 40, "invalid index")
    notes = obj.get("uncovered", [])
    require(type(notes) is list and all(type(t) is str and t.strip() and "\n" not in t and "\r" not in t
                                       for t in notes), "invalid uncovered notes")
    groups = defaultdict(list)
    seen, origins, launches = set(), {}, []
    for item in obj["reports"]:
        require(set(item) == {"report", "pin"} and item["pin"] not in seen, "bad or repeated report")
        path = (index.parent / item["report"]).resolve(strict=True)
        require(not out.is_relative_to(path.parent), "output inside original evidence")
        seen.add(item["pin"])
        try:
            row = load(path, item["pin"], obj["publicPin"], origins, launches)
            if replay is not None:
                replay(path, row)
        except (KeyError, TypeError, ValueError, OSError) as exc:
            raise ValueError(f"{path}: {exc}") from exc
        group = groups[row["route"], row["version"], row["window"]]
        require(len(group) < NEED[row["window"]], "too many trials")
        group.append(row)
    launches.sort()
    require(all(a.tzinfo and b.tzinfo and a < b for a, b in launches)
            and all(p[1] < q[0] for p, q in zip(launches, launches[1:])), "duplicate or overlapping processes")
    matrix = []
    for route in ROUTES:
        for version in ("A", "B"):
            batches = {k: groups[route, version, k] for k in NEED}
            missing = {k: n-len(batches[k]) for k, n in NEED.items() if len(batches[k]) < n}
            checks = {}
            for k, n in NEED.items():
                pair = groups[route, "A", k] + groups[route, "B", k]
                checks[k] = compare(pair) if len(pair) == 2*n else None
            missing_streams = []
            for k in ("budget", "soak"):
                for i, r in enumerate(batches[k], 1):
                    for source in STREAMS:
                        if not field(r["foreground"], source + ".intervals"):
                            missing_streams.append(f"{k}{i}/{source}")
            matrix.append(dict(route=route, version=version, missing=missing, trials=batches,
                               missingForegroundStreams=missing_streams,
                               budgetDifferences=compare(batches["budget"]), abDifferences=checks,
                               budgetRange=across(batches["budget"])))
    complete = not any(g["missing"] for g in matrix)
    require(partial or complete, "incomplete 40-report matrix, use --partial for gaps")
    return dict(schema="nova.play.windows.comparison.v1", publicPin=obj["publicPin"], indexPin=pin(raw),
                reports=len(seen), completeMatrix=complete, matrix=matrix, uncovered=notes,
                physicalDisplay=None, releaseApproval=None)


def markdown(result):
    lines = ["# Windows 双游戏实测 / Windows game measurements", "",
             f"publicPin `{result['publicPin']}` · {result['reports']}/40 份记录 / reports", "",
             "空白表示缺测。仅统计采样范围，未设发布门槛。 / Blanks mean unavailable. No release thresholds.",
             "pack 为玩家档，play 为零参数开发档。 / pack = player, play = zero-argument preview.",
             "A 和 B 分开采集，B 冷启样本不含首次确认。 / B cold starts exclude its confirmation launch.", ""]
    def table(title, columns, rows):
        lines.extend(["## " + title, "", "| " + columns + " |", "|" + "---|" * (columns.count("|")+1)])
        for row in rows:
            values = ["" if x is None else f"{x:.3f}" if type(x) is float else str(x) for x in row]
            lines.append("| " + " | ".join(values) + " |")
        lines.append("")

    coverage, boots, ranges, times, resources, sampling = [], [], [], [], [], []
    for g in result["matrix"]:
        group = g["route"] + " " + g["version"]
        runs = g["trials"]
        ab = [None if diff is None else ", ".join(diff) or "同 / same"
              for diff in g["abDifferences"].values()]
        coverage.append([group, len(runs["boot"])*20, len(runs["budget"]), len(runs["soak"]), *ab])
        for b in runs["boot"]:
            cold = b["metrics"]["coldStartMs"]
            boots.append([group, b["metrics"]["firstCorrectMs"]["p50"],
                          b["metrics"]["inputToFeedbackMs"]["p50"], cold["p50"], cold["p95"],
                          cold["p99"], cold["max"], b["slowest"]])
        span = g["budgetRange"]
        ranges.append([group, ", ".join(g["budgetDifferences"]),
                       *(span[k]["median"]/d if k in span else None
                         for k, d in (("presentCall.p99Ms", 1), ("osDisplay.p99Ms", 1), ("output.p99Ms", 1),
                                      ("process.cpuNs", 1e6), ("runtime.allocatedBytes", MIB), ("runtime.pauseMs", 1)))])
        for i, row in enumerate(runs["budget"] + runs["soak"], 1):
            label = group + (" #" + str(i) if row["window"] == "budget" else " 30min")
            wall, fg = row["wall"], row["foreground"]
            sampling.append([label, row["workload"]["taps"], row["workload"]["captures"],
                             field(fg, "process.uncoveredMs"), field(fg, "runtime.uncoveredMs"),
                             field(wall, "gpu.uncoveredMs"), field(wall, "gpu.failedQueries"),
                             field(wall, "gpu.hwThermalUs.delta", 1000), field(wall, "gpu.swThermalUs.delta", 1000),
                             ", ".join(k for k in STREAMS if not field(fg, k + ".intervals"))])
            for key in STREAMS:
                stat = fg[key]
                if stat is not None:
                    times.append([label, key, stat["intervals"], stat["p50Ms"], stat["p95Ms"],
                                  stat["p99Ms"], stat["maxMs"], stat["uncoveredMs"],
                                  stat.get("dropped"), field(wall, key + ".p99Ms")])
            resources.append([label, row["workload"]["cycles"], row["workload"]["restores"],
                              fg["durationMs"]/1000, row["suspensionMs"], field(fg, "process.cpuNs", 1e6),
                              field(fg, "runtime.allocatedBytes", MIB), field(fg, "runtime.pauseMs"),
                              row["peakWorkingSetBytes"]/MIB, row["peakCommitBytes"]/MIB,
                              field(wall, "gpu.temperatureC.first"), field(wall, "gpu.temperatureC.max"),
                              field(wall, "gpu.temperatureC.last")])
    table("覆盖与 A/B 差异 / Coverage and A/B differences",
          "组 Group | 冷启 Starts /20 | 短测 Short /3 | 长稳 Soak /1 | 冷启 Boot | 短测 Short | 长稳 Soak", coverage)
    table("冷启 / Cold starts (ms)",
          "组 Group | 首图 Image P50 | 输入反馈 Response P50 | P50 | P95 | P99 | 最慢 Max | 轮次 Run", boots)
    lines += ["每组 3 轮短测取各轮前台指标中位数，条件不同或缺轮时留空。"
              " / Median of three foreground summaries with matching recorded conditions only.", ""]
    table("短测中位数 / Short trial medians",
          "组 Group | 差异 Changes | Present P99 ms | OS P99 ms | Output P99 ms | CPU ms | 分配 Alloc MiB | GC ms", ranges)
    lines += ["井号标记 30 秒预热后的 120 秒短测。CPU、分配及暂停统计前台，峰值取进程全程，板温取全窗。"
              " / # marks 120 s after 30 s warmup. Foreground costs, process peaks and wall-window board temperatures.", ""]
    table("工作量与资源 / Work and resources",
          "轮 Run | 局 Cycles | 恢复 Restores | 前台 FG s | 暂停 Suspend ms | CPU ms | 分配 Alloc MiB | GC ms | WS MiB | Commit MiB | 初 Start °C | 峰 Peak °C | 末 End °C",
          resources)
    table("采样缺口与板卡降频 / Sampling gaps and thermal throttling (ms)",
          "轮 Run | 点击 Taps | 取图 Images | 进程 FG gap | 托管 CLR gap | 板卡 GPU gap | 查询失败 Failed | HW ms | SW ms | 无区间 Absent streams",
          sampling)
    lines += ["提交、系统显示和输出更新分列。均不证明物理出光。缺少整条观测时省略该行。"
              " / Present calls, OS display and output updates are distinct. No physical scanout proof. Missing streams omitted.", ""]
    table("前台间隔及全窗 P99 / Foreground intervals and wall P99 (ms)",
          "轮 Run | 来源 Stream | 区间 Pairs | P50 | P95 | P99 | 最大 Max | 缺口 Gaps | 丢弃 Drops | 全窗 Wall P99", times)
    if result["uncovered"]:
        lines.extend(["## 另记缺口 / Additional gaps", "", *["- " + t for t in result["uncovered"]], ""])
    return "\n".join(lines).encode("utf-8")


def run(index, out, partial=False, verify_pin=None, *, index_pin=None, replay=None):
    out = out.resolve()
    require(not out.is_relative_to(ROOT), "use external output")
    result = aggregate(index.resolve(strict=True), partial, out, index_pin=index_pin, replay=replay)
    md = markdown(result)
    data = encode(dict(result, markdownPin=pin(md)))
    if verify_pin is None:
        out.mkdir(parents=True, exist_ok=False)
        (out / "comparison.md").write_bytes(md)
        (out / "comparison.json").write_bytes(data)
    else:
        require(pin(data) == verify_pin and data == (out / "comparison.json").read_bytes()
                and md == (out / "comparison.md").read_bytes(), "comparison mismatch")
    return dict(comparisonPin=pin(data), reports=result["reports"], completeMatrix=result["completeMatrix"])


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    cli.add_argument("--index", type=Path, required=True)
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--partial", action="store_true")
    cli.add_argument("--verify-pin")
    cli.add_argument("--index-pin")
    cli.add_argument("--replay", action="store_true", help="invoke each original CPU replay before comparing")
    cli.add_argument("--oracle", type=Path)
    for profile in ("pack", "preview"):
        cli.add_argument("--visible-" + profile, type=Path, nargs=2, metavar=("BUILD", "PIXELS"))
    args = cli.parse_args()
    evidence = dict(pack=args.visible_pack, preview=args.visible_preview)
    if not args.replay and (args.oracle or any(evidence.values())):
        cli.error("use --replay with --oracle or visible evidence")

    def replay_one(path, row):
        replay_report(path, row, args.oracle, evidence)

    try:
        receipt = run(args.index, args.out, args.partial, args.verify_pin,
                      index_pin=args.index_pin, replay=replay_one if args.replay else None)
        if args.replay:
            receipt["replayed"] = receipt["reports"]
        print(json.dumps(receipt))
    except (ValueError, KeyError, TypeError, OSError, OverflowError) as error:
        cli.error(str(error))
