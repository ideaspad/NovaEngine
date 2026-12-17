"""Build an offline snapshot from the validated NovaEngine Markdown registry."""
import argparse
import json
import sys
from collections import Counter
from datetime import datetime
from pathlib import Path

from check_docs import ROOT, check
from work_plan import INDUSTRIAL, MILESTONES, PHASES


def render(board):
    template = Path(__file__).with_name("board.html").read_text(encoding="utf-8")
    payload = json.dumps(board, ensure_ascii=False, separators=(",", ":")).replace("<", r"\u003c")
    return template.replace("@BUILD@", datetime.now().astimezone().isoformat(timespec="minutes")).replace(
        "@REGISTRY@", payload)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--phase", choices=PHASES, help="initial focus")
    parser.add_argument("--html", type=Path, help="write a standalone offline .html snapshot")
    args = parser.parse_args()
    board = {}
    issues, summary = check(ROOT, board=board)
    if issues:
        print("\n".join(issues), file=sys.stderr)
        return 1
    print(summary)
    print("实施项交付数仅用于调度。二维产品验收请核对 GAME、REG、AUD 和设备预算。")
    board["phase"] = args.phase or ""
    for name, stages in (("M0–M5", MILESTONES), ("IA–IE、IG", INDUSTRIAL)):
        items = [u for u in board["units"] if u["phase"] in stages]
        print(f"{name} 研发交付 {sum(u['status'] == 'Done' for u in items)}/{len(items)}")
    for key, name in (("level", "成熟度初判"), ("integration", "正式集成"), ("release", "生产验收")):
        counts = Counter(domain[key] for domain in board["readiness"])
        print(name, " / ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    for phase in PHASES:
        if args.phase and args.phase != phase:
            continue
        items = [u for u in board["units"] if u["phase"] == phase]
        counts = Counter(u["gate"] for u in items)
        print(phase, len(items), " / ".join(f"{k} {v}" for k, v in counts.items()))
        for u in items:
            if u["gate"] in {"可准备", "待核环境", "Ready", "Blocked", "Active", "Review", "资源占用"}:
                print(" ", u["id"], u["gate"], u["title"], u["resource"], u["owner"])
    if args.html:
        if (args.html.suffix.lower() != ".html"
                or args.html.resolve() == Path(__file__).with_name("board.html").resolve()):
            parser.error("choose a .html output separate from the board template")
        args.html.write_text(render(board), encoding="utf-8")
        print(args.html.resolve())
    return 0


if __name__ == "__main__":
    sys.exit(main())
