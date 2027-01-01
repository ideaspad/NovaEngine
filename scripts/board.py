"""Build an offline snapshot from the validated NovaEngine Markdown registry."""
import argparse
from collections import Counter
from datetime import datetime
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile

from check_docs import ROOT, check
from work_plan import GAME, INDUSTRIAL, LIBRARY, MILESTONES, PHASES, REFACTOR, REVIEWED_PHASES

ACTION_GATES = frozenset({"可准备", "待核环境", "Ready", "Blocked", "Active", "Review", "资源占用"})
UNIT_STR_FIELDS = ("id", "phase", "status", "gate", "title", "resource", "owner")
READINESS_STR_FIELDS = ("level", "integration", "release")
REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))


def _unique_object(pairs):
    values = {}
    for name, value in pairs:
        if name in values:
            raise ValueError(f"duplicate JSON key: {name}")
        values[name] = value
    return values


def _reject_json_constant(token):
    raise ValueError(f"invalid JSON constant: {token}")


def _is_link_or_reparse(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None and is_junction(path):
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    return stat.S_ISLNK(st.st_mode) or getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS


def _safe_print(text: str, *, stream=None) -> None:
    target = sys.stdout if stream is None else stream
    try:
        print(text, file=target)
    except UnicodeEncodeError:
        encoding = getattr(target, "encoding", None) or "utf-8"
        print(text.encode(encoding, "backslashreplace").decode(encoding), file=target)


def _require_nonempty_str(value, label: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise ValueError(f"invalid {label}")
    return value


def _validate_board(board, *, require_readiness: bool = False):
    if not isinstance(board, dict):
        raise ValueError("board payload must be a mapping")
    units = board.get("units")
    if not isinstance(units, list):
        raise ValueError("board payload missing units list")
    seen_units = set()
    for index, unit in enumerate(units, 1):
        if not isinstance(unit, dict):
            raise ValueError(f"invalid unit at row {index}")
        for field in UNIT_STR_FIELDS:
            _require_nonempty_str(unit.get(field), f"unit.{field} at row {index}")
        uid = unit["id"]
        if uid in seen_units:
            raise ValueError(f"duplicate unit ID: {uid}")
        seen_units.add(uid)
        if unit["phase"] not in PHASES:
            raise ValueError(f"unknown phase {unit['phase']!r} for unit {uid}")

    readiness = board.get("readiness")
    if require_readiness or "readiness" in board:
        if not isinstance(readiness, list):
            raise ValueError("board payload missing readiness list")
        seen_domains = set()
        for index, domain in enumerate(readiness, 1):
            if not isinstance(domain, dict):
                raise ValueError(f"invalid readiness entry at row {index}")
            for field in READINESS_STR_FIELDS:
                _require_nonempty_str(domain.get(field), f"readiness.{field} at row {index}")
            if "id" in domain:
                did = _require_nonempty_str(domain["id"], f"readiness.id at row {index}")
                if did in seen_domains:
                    raise ValueError(f"duplicate domain ID: {did}")
                seen_domains.add(did)

    if "packages" in board and not isinstance(board["packages"], dict):
        raise ValueError("board packages must be a mapping")
    if "phase" in board:
        phase = board["phase"]
        if not isinstance(phase, str) or (phase and phase not in PHASES):
            raise ValueError(f"invalid board focus phase: {phase!r}")
    return units, ([] if readiness is None else readiness)


def render(board, *, built_at=None):
    _validate_board(board, require_readiness=False)
    template = Path(__file__).with_name("board.html").read_text(encoding="utf-8")
    if template.count("@BUILD@") != 1 or template.count("@REGISTRY@") != 1:
        raise ValueError("corrupt or truncated board.html template")
    stamp = datetime.now().astimezone().isoformat(timespec="minutes") if built_at is None else built_at
    _require_nonempty_str(stamp, "built_at timestamp")
    if any(token in stamp for token in ("@BUILD@", "@REGISTRY@", "<", ">")):
        raise ValueError("invalid built_at timestamp")
    payload = json.dumps(
        board, ensure_ascii=False, separators=(",", ":"), sort_keys=True, allow_nan=False,
    )
    for raw, escaped in (("<", r"\u003c"), (">", r"\u003e"), ("&", r"\u0026"),
                         ("\u2028", r"\u2028"), ("\u2029", r"\u2029")):
        payload = payload.replace(raw, escaped)
    return template.replace("@BUILD@", stamp, 1).replace("@REGISTRY@", payload, 1)


def show_claims():
    """Read the same local and legacy reservations as the collaboration CLI."""
    script = Path(__file__).with_name("agent_claims.py").resolve()
    try:
        result = subprocess.run(
            [sys.executable, "-B", "-X", "utf8", str(script), "list", "--legacy"],
            cwd=ROOT, encoding="utf-8", capture_output=True, timeout=30,
        )
        if result.returncode:
            raise ValueError(result.stderr.strip() or f"exit {result.returncode}")
        records = json.loads(
            result.stdout,
            object_pairs_hook=_unique_object,
            parse_constant=_reject_json_constant,
        )
        if not isinstance(records, list):
            raise ValueError("expected a list of reservations")
        validated = []
        seen = set()
        for index, record in enumerate(records, 1):
            if not isinstance(record, dict):
                raise ValueError(f"invalid reservation at row {index}")
            if not all(isinstance(record.get(key), str) and record[key].strip()
                       for key in ("task", "state", "owner")):
                raise ValueError(f"invalid reservation at row {index}")
            if "source" in record and (not isinstance(record["source"], str) or not record["source"].strip()):
                raise ValueError(f"invalid reservation source at row {index}")
            if not all(isinstance(record.get(key), list)
                       and all(isinstance(item, str) and item.strip() for item in record[key])
                       for key in ("paths", "resources")):
                raise ValueError(f"invalid reservation at row {index}")
            source = record.get("source", "本地")
            dedup_key = (record["task"].strip().casefold(), source.strip().casefold())
            if dedup_key in seen:
                raise ValueError(f"duplicate reservation {record['task']} ({source}) at row {index}")
            seen.add(dedup_key)
            validated.append((record, source))
        validated.sort(key=lambda pair: (
            pair[0]["task"].casefold(),
            pair[1].casefold(),
            pair[0]["state"],
            pair[0]["owner"],
        ))
        lines = [f"未释放登记共 {len(validated)} 项。写入前仍需核对任务表并成功认领。"]
        for record, source in validated:
            lines.append(f"{record['task']} [{record['state']}] 负责人 {record['owner']} ({source})")
            for key, label in (("paths", "路径"), ("resources", "资源")):
                if record[key]:
                    lines.append(f"  {label} {json.dumps(sorted(record[key]), ensure_ascii=False)}")
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        _safe_print(f"agent_claims.py list --legacy 查询失败：{exc}", stream=sys.stderr)
        return 1
    _safe_print("\n".join(lines))
    return 0


def _write_html_atomic(destination: Path, html: str) -> None:
    if _is_link_or_reparse(destination) or (destination.exists() and destination.is_dir()):
        raise ValueError(f"invalid .html output target: {destination}")
    parent = destination.parent
    if not parent.is_dir():
        raise ValueError(f"output directory does not exist: {parent}")
    tmp_path = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w", encoding="utf-8", dir=parent, prefix=".board-", suffix=".tmp", delete=False,
        ) as handle:
            tmp_path = Path(handle.name)
            handle.write(html)
        os.replace(tmp_path, destination)
        tmp_path = None
    finally:
        if tmp_path is not None:
            try:
                tmp_path.unlink()
            except OSError:
                pass


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--phase", choices=PHASES, help="initial focus")
    parser.add_argument("--html", type=Path, help="write a standalone offline .html snapshot")
    parser.add_argument("--claims", action="store_true",
                        help="only list current local and legacy reservations (read-only)")
    args = parser.parse_args()
    if args.claims:
        if args.phase or args.html:
            parser.error("--claims cannot be combined with --phase or --html")
        return show_claims()
    template_path = Path(__file__).with_name("board.html").resolve()
    if args.html:
        try:
            resolved_html = args.html.resolve()
        except OSError:
            parser.error("choose a .html output separate from the board template")
        if (args.html.suffix.lower() != ".html"
                or _is_link_or_reparse(args.html)
                or resolved_html == template_path):
            parser.error("choose a .html output separate from the board template")
    board = {}
    try:
        issues, summary = check(ROOT, board=board)
    except (OSError, UnicodeError, ValueError, TypeError, KeyError, AttributeError) as exc:
        _safe_print(f"registry check failed: {exc}", stream=sys.stderr)
        return 1
    if not isinstance(issues, (list, tuple)) or not all(isinstance(i, str) for i in issues) or not isinstance(summary, str):
        _safe_print("registry check returned malformed diagnostics", stream=sys.stderr)
        return 1
    if issues:
        _safe_print("\n".join(issues), stream=sys.stderr)
        return 1
    try:
        board["phase"] = args.phase or ""
        units, readiness = _validate_board(board, require_readiness=True)
        lines = [
            summary,
            "实施项交付数仅用于调度。二维产品验收请核对 GAME、REG、AUD 和设备预算。",
        ]
        for name, stages in (("M0–M5", MILESTONES), ("IA–IE、IG", INDUSTRIAL),
                             ("LIB", LIBRARY), ("REF", REFACTOR), ("PLAY", GAME)):
            items = [u for u in units if u["phase"] in stages]
            lines.append(f"{name} 研发交付 {sum(u['status'] == 'Done' for u in items)}/{len(items)}")
        if args.phase in REVIEWED_PHASES:
            folder = REVIEWED_PHASES[args.phase][1]
            name = "PLAY 星潮与星港双游戏重构" if args.phase == "PLAY" else args.phase
            lines.append(f"{name} 接手见 {folder}plan.md。可准备只核对登记表，写入前另查预约和工作区。")
            if args.phase == "PLAY":
                lines.append(f"工程入口见 games/README.md，双工程验收见 {folder}contracts/dual-project.md，目录与迁移见 {folder}contracts/layout.md。")
        if readiness:
            lines.append("以下领域评级来自原实施基线，不能据此判定 LIB、REF 或 PLAY 已集成或已放行。")
        for key, name in (("level", "成熟度初判"), ("integration", "正式集成"), ("release", "生产验收")):
            counts = Counter(domain[key] for domain in readiness)
            summary_parts = " / ".join(f"{k} {v}" for k, v in sorted(counts.items()))
            lines.append(f"{name} {summary_parts}" if summary_parts else name)
        for phase in PHASES:
            if args.phase and args.phase != phase:
                continue
            items = sorted((u for u in units if u["phase"] == phase), key=lambda u: u["id"])
            counts = Counter(u["gate"] for u in items)
            gate_summary = " / ".join(f"{k} {v}" for k, v in sorted(counts.items()))
            lines.append(f"{phase} {len(items)} {gate_summary}" if gate_summary else f"{phase} {len(items)}")
            for u in items:
                if u["gate"] in ACTION_GATES:
                    lines.append(f"  {u['id']} {u['gate']} {u['title']} {u['resource']} {u['owner']}")
        if args.html:
            html = render(board)
            _write_html_atomic(args.html, html)
            lines.append(str(args.html.resolve()))
    except (OSError, ValueError, TypeError) as exc:
        _safe_print(f"board render failed: {exc}", stream=sys.stderr)
        return 1
    _safe_print("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
