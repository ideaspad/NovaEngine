"""PLRISK-05. Expand the reviewed scope and queue new evidence without granting release."""
import argparse
from datetime import date
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
REGISTER = HERE / "scope.json"

# The task fixes targets and evidence boundaries independently of any candidate document.
COVERAGE = {
    "win": ({"internal", "store", "direct"}, "local_games", "windows"),
    "gles": ({"play"}, "probe_only", "android"),
    "vulkan": ({"play"}, "probe_only", "android"),
    "iphone": ({"appStore"}, "preparation_only", "apple"),
    "ipad": ({"appStore"}, "preparation_only", "apple"),
    "desktop": ({"site"}, "probe_only", "desktop"),
    "chrome": ({"site"}, "probe_only", "chrome"),
    "safari": ({"site"}, "preparation_only", "safari"),
}
CHANNEL_TERMS = {"internal": "手递", "store": "Microsoft Store", "direct": "自行分发",
                 "play": "Google Play", "appStore": "App Store", "site": "HTTPS"}
COMMON = ("mandate", "history", "conditions", "distribution", "audit")
OPEN = set("region team deliveryOwner submitter reviewDate actualChannel account appId currentRules "
           "userAcquisition submission authorization infeasibilityProof".split())


def require(ok, message):
    if not ok:
        raise ValueError(message)


def unique(pairs):
    require(len(pairs) == len(dict(pairs)), "重复 JSON 字段")
    return dict(pairs)


def load(path):
    data = json.loads(path.read_text(encoding="utf-8-sig"), object_pairs_hook=unique)
    require(isinstance(data, dict), "需要 JSON 对象")
    return data


def fields(obj, keys, label):
    require(isinstance(obj, dict) and obj.keys() == set(keys), f"{label} 字段不完整或多余")


def text(value):
    return isinstance(value, str) and value.strip() and value.isprintable()


def sources(records):
    """Report current line numbers even when preceding sections grow."""
    require(isinstance(records, dict), "缺依据")
    refs = {}
    for key, pair in records.items():
        require(isinstance(pair, list) and len(pair) == 2 and all(map(text, pair)), f"引用 {key} 格式错误")
        name, phrase = pair
        path = (ROOT / name).resolve()
        require(path.is_relative_to(ROOT) and path.suffix == ".md", f"引用 {key} 需为仓内文档")
        lines = path.read_text(encoding="utf-8").splitlines()
        hits = [n for n, line in enumerate(lines, 1) if phrase in line]
        require(len(hits) == 1, f"引用 {key} 缺失或不唯一，请复核原文")
        refs[key] = f"{name}#L{hits[0]}"
    return refs


def check_pending(items, rows):
    require(isinstance(items, list), "pending 应为数组")
    for item in items:
        fields(item, ("game", "target", "channel", "field", "value", "source", "recordedOn"), "待核件")
        require(all(map(text, item.values())), "待核件需逐栏填写单行文字")
        key = (item["game"], item["target"], item["channel"])
        require(key in rows, "待核件的作品、目标和路径不匹配")
        require(item["field"] in OPEN | {"technical", "device"}, "待核件类别无效")
        dates = [item["recordedOn"]]
        if item["field"] == "reviewDate":
            dates.append(item["value"])
        for stamp in dates:
            require(date.fromisoformat(stamp).isoformat() == stamp, "需要 YYYY-MM-DD 日期")
        pending = rows[key]["pending"]
        require(item not in pending, "重复待核件")
        pending.append(item)


def report(path):
    base = load(REGISTER)
    fields(base, ("task", "historicalReview", "games", "unresolved", "responsibility", "review",
                  "sources", "channels", "targets", "pending"), "登记表")
    require(base["task"] == "PLRISK-05" and base["historicalReview"] == "2026-12-30", "任务或历史核查日错误")
    require(base["games"] == {"Starfall": "星潮", "Starport": "星港"}, "两作必须分别登记")
    fields(base["unresolved"], OPEN, "未定事项")
    require(all(v is None for v in base["unresolved"].values()), "未定事项只能补录到 pending")
    require(text(base["responsibility"]) and text(base["review"]), "缺责任或复核点")
    candidate = load(path) if path != REGISTER else base
    fields(candidate, base, "候选")
    # Never resolve file names from a submitted register.
    for name in base.keys() - {"pending"}:
        require(candidate[name] == base[name], f"候选不得改写 {name}，请在 pending 补证")
    refs = sources(base["sources"])
    for game, title in base["games"].items():
        require(game in refs and title in base["sources"][game][1], f"{game} 实测引用错配")
    for key, route in (("windows", "store"), ("android", "play"), ("apple", "appStore"), ("web", "site")):
        require(key in refs and CHANNEL_TERMS[route] in base["sources"][key][1], f"{key} 历史渠道引用错配")
    used = set(COMMON) | set(base["games"])
    fields(base["targets"], COVERAGE, "目标")
    fields(base["channels"], CHANNEL_TERMS, "路径")
    for channel, rule in base["channels"].items():
        fields(rule, ("candidate", "missing", "next"), channel)
        require(all(map(text, rule.values())) and CHANNEL_TERMS[channel] in rule["candidate"],
                f"{channel} 候选错配或缺重评条件")
    rows = {}
    for target, (channels, scope, anchor) in COVERAGE.items():
        record = base["targets"][target]
        fields(record, ("device", "channels", "scope", "observed", "failure", "deviceGap", "sources"), target)
        routes, links = record["channels"], record["sources"]
        require(isinstance(routes, list) and all(map(text, routes)) and len(routes) == len(channels)
                and set(routes) == channels, f"{target} 路径错配")
        require(record["scope"] == scope and text(record["device"]) and text(record["observed"]),
                f"{target} 技术范围有误")
        required = {anchor}
        if scope == "local_games":
            required.update(("local", "offline", "hand", "winTarget", "signing", "toolchain"))
        elif "site" in channels:
            required.update(("web", "browser"))
        elif "appStore" in channels:
            required.update(("iosBuild", "iosTarget"))
        elif "play" in channels:
            required.update(("field", "graphics", target + "Target"))
        require(isinstance(links, list) and all(map(text, links)) and len(links) == len(required)
                and set(links) == required, f"{target} 证据错配")
        used.update(links)
        for field in ("failure", "deviceGap"):
            require(record[field] is None or text(record[field]), f"{target} 缺口类型错误")
        if scope == "preparation_only":
            require(record["deviceGap"], f"{target} 缺真机条件")
        if "play" in channels:
            require(record["failure"], f"{target} 缺原失败")
        for game, title in base["games"].items():
            ids = [*COMMON, *links] + ([game] if target == "win" else [])
            require(all(k in refs for k in ids), f"{target} 缺原件索引")
            for channel in routes:
                rows[game, target, channel] = {
                    "game": game, "title": title, "target": target, "channel": channel,
                    **{k: v for k, v in record.items() if k not in ("channels", "sources")},
                    **base["channels"][channel], **base["unresolved"],
                    "sources": [refs[k] for k in ids], "pending": [],
                    "distribution": "closed", "release": False,
                }
    require(used == refs.keys(), "存在未绑定的原件引用")
    check_pending(candidate["pending"], rows)
    return dict(valid=True, task=base["task"], historicalReview=base["historicalReview"],
                responsibility=base["responsibility"], review=base["review"], release=False,
                rowCount=len(rows), pendingCount=len(candidate["pending"]), rows=list(rows.values()))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--register", type=Path, default=REGISTER)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        result = report(args.register)
    except (OSError, ValueError, RecursionError) as error:
        result = dict(valid=False, release=False, error=str(error))
    if args.json:
        print(json.dumps(result, ensure_ascii=True, indent=2))
    elif not result["valid"]:
        print("登记表无效，保持关闭。", result["error"], file=sys.stderr)
    else:
        print(f"PLRISK-05 核表通过，共 {result['rowCount']} 行，待核 {result['pendingCount']} 件。未放行，下发关闭。")
        print("历史规则核查日", result["historicalReview"], "地区、责任人、交付复核日与实际获取路径未定。")
        print(result["responsibility"], result["review"])
        for row in result["rows"]:
            print(row["title"], row["device"], row["candidate"], row["scope"], row["next"],
                  f"待核 {len(row['pending'])} 件")
    return 0 if result["valid"] else 1


if __name__ == "__main__":
    sys.exit(main())
