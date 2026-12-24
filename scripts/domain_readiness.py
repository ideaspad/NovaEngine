"""Read back a frozen engineering batch against the 25-domain review matrix.

python -B -X utf8 scripts/domain_readiness.py --stages full32/stages.json --archive q32/final-review

Exit 0 means the engineering records agree. It never signs off a domain or product.
The optional --reviews file is a JSON list of per-domain, per-host evidence references.
Use --example for the format. All referenced paths are relative to that file.
"""

import argparse
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import runpy
import stat
import sys


ROOT = Path(__file__).resolve().parents[1]
# The release matrix exercises these paths. In particular it does not run vfx_stress.
SUITES = {
    "01": "sust01_container_san", "02": "bud02_memory_attribution",
    "03": "check04_job_gameplay", "04": "runtime_2d", "05": "web_host android",
    "06": "soak_2d_lifecycle", "07": "rhi rhi_gles3 vulkan_android",
    "08": "wire05_shader_prewarm", "09": "wire03_rendergraph_2d",
    "10": "check01_batcher_gpu", "11": "runtime_2d", "12": "data01_cook_runtime c41_swap",
    "13": "runtime_2d", "14": "web_host", "15": "data03_ui_autobind ui",
    "16": "ui_window_stack", "18": "runtime_2d", "19": "wire07_generated_bindings",
    "20": "reload_dascript dascript_aot", "21": "sust03_compat_migration abi_compat",
    "22": "runtime_2d", "23": "sust04_crash_diag", "24": "probe08_gpu blind",
    "25": "export scripts", "26": "aggregator perf_gate wasm-2d",
}
HOSTS = ("D3D12", "GLES3", "Vulkan", "Metal", "WebGL2-desktop", "WebGL2-Android", "WebGL2-iOS")
VALID_LEVELS = ("L0", "L1", "L2", "L3", "L4", "L5")
VALID_INTEGRATIONS = frozenset({"未接入", "专项验证", "部分接入", "正式接入"})
VALID_STATUSES = frozenset({"待验", "阻塞", "就绪", "已验证"})
VALID_RELEASE_GATES = frozenset({"blocked", "fail", "approved"})
REVIEW_KEYS = frozenset({
    "domain", "task", "host", "batch_id", "revision", "vendor_sha256",
    "artifact", "evidence", "author", "reviewer",
})
FILE_REF_KEYS = frozenset({"path", "sha256"})
SHA256_RE = re.compile(r"[0-9a-f]{64}", re.ASCII)
REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))


def require(ok, message):
    if not ok:
        raise ValueError(message)


def _unique_object(pairs):
    values = {}
    for name, value in pairs:
        if name in values:
            raise ValueError(f"duplicate JSON key: {name}")
        values[name] = value
    return values


def _reject_json_constant(token):
    raise ValueError(f"non-finite JSON constant: {token}")


def _is_sha256(value) -> bool:
    return isinstance(value, str) and bool(SHA256_RE.fullmatch(value))


def _is_link_or_reparse(path: Path, st=None) -> bool:
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None and is_junction(path):
        return True
    if st is None:
        try:
            st = os.lstat(path)
        except OSError:
            return False
    return stat.S_ISLNK(st.st_mode) or getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS


def _validate_grade(key: str, level: str, integration: str, status: str) -> None:
    require(level in VALID_LEVELS, f"{key}: invalid maturity level {level!r}")
    require(integration in VALID_INTEGRATIONS, f"{key}: invalid integration status {integration!r}")
    require(status in VALID_STATUSES, f"{key}: invalid release status {status!r}")
    if level in {"L3", "L4", "L5"}:
        require(integration == "正式接入", f"{key}: {level} requires formal integration")
    if status == "就绪":
        require(level in {"L4", "L5"}, f"{key}: premature ready status for {level}")
    if status == "已验证":
        require(level == "L5", f"{key}: premature verified status for {level}")
    if level in {"L4", "L5"}:
        require(status != "阻塞", f"{key}: blocked domain cannot hold {level}")


def _safe_print(text: str, *, stream=None) -> None:
    target = sys.stdout if stream is None else stream
    try:
        print(text, file=target)
    except UnicodeEncodeError:
        encoding = getattr(target, "encoding", None) or "utf-8"
        print(text.encode(encoding, "backslashreplace").decode(encoding), file=target)


def rows(path, columns):
    result = {}
    seen_archived = False
    for line in path.read_text(encoding="utf-8").splitlines():
        if not re.match(r"^\|\s*\d\d\s*\|", line):
            continue
        stripped = line.rstrip()
        require(stripped.endswith("|"), f"{path}: truncated row {line!r}")
        cells = [cell.strip() for cell in stripped.split("|")[1:-1]]
        key = cells[0]
        if key == "17":
            require(len(cells) == columns and all(cells) and not seen_archived, f"{path}: invalid archived row 17")
            seen_archived = True
            continue
        require(key in SUITES, f"{path}: unknown domain {key}")
        require(len(cells) == columns and all(cells) and key not in result, f"{path}: invalid row {key}")
        result[key] = cells
    require(result.keys() == SUITES.keys(), f"{path}: domain mismatch {result.keys() ^ SUITES.keys()}")
    return {key: result[key] for key in sorted(result)}


def matrix(root=ROOT):
    levels = rows(root / "docs/engineering/PRODUCTION_READINESS.md", 8)
    work = rows(root / "reports/r32-domains.md", 6)
    result = {}
    for key, (_, name, level, integration, status, task, _, _) in levels.items():
        _validate_grade(key, level, integration, status)
        _, label, primary, _, local, external = work[key]
        require((name, task) == (label, primary), f"{key}: inconsistent domain or primary task")
        result[key] = dict(name=name, task=task, recorded_level=level, recorded_status=status,
                           local=local, external=external)
    return result


def read(path):
    target = Path(path)
    try:
        st = os.lstat(target)
    except OSError as exc:
        raise ValueError(f"unreadable JSON file {target}: {exc}") from exc
    require(not _is_link_or_reparse(target, st) and stat.S_ISREG(st.st_mode), f"invalid JSON file: {target}")
    return json.loads(
        target.read_text(encoding="utf-8-sig"),
        object_pairs_hook=_unique_object,
        parse_constant=_reject_json_constant,
    )


def checksum(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _resolve_local_file(base: Path, rel_path: str, label: str) -> Path:
    require(isinstance(rel_path, str) and bool(rel_path.strip()), f"{label}: missing path")
    require("\x00" not in rel_path, f"{label}: invalid NUL byte in path")
    raw = Path(rel_path)
    require(not raw.is_absolute() and not raw.drive and ".." not in raw.parts,
            f"{label}: external or traversal path {rel_path!r}")
    cur = base
    parts = [part for part in raw.parts if part not in ("", ".")]
    require(bool(parts), f"{label}: empty relative path {rel_path!r}")
    for index, part in enumerate(parts):
        cur = cur / part
        try:
            st = os.lstat(cur)
        except OSError as exc:
            raise ValueError(f"{label}: missing file {rel_path!r}: {exc}") from exc
        require(not _is_link_or_reparse(cur, st), f"{label}: symlink or junction not allowed: {rel_path!r}")
        if index < len(parts) - 1:
            require(stat.S_ISDIR(st.st_mode), f"{label}: expected directory component in {rel_path!r}")
        else:
            require(stat.S_ISREG(st.st_mode) and st.st_size > 0, f"{label}: missing or empty file {rel_path!r}")
    resolved = cur.resolve(strict=True)
    require(resolved.is_relative_to(base), f"{label}: external file {rel_path!r}")
    return resolved


def engineering(stages, archive):
    # Only execute the reader in this checkout, never Python from the archive.
    require(isinstance(stages, dict), "stages must be a JSON object")
    archive = Path(archive)
    try:
        archive_st = os.lstat(archive)
    except OSError as exc:
        raise ValueError(f"missing archive directory {archive}: {exc}") from exc
    require(not _is_link_or_reparse(archive, archive_st) and stat.S_ISDIR(archive_st.st_mode),
            f"invalid archive directory: {archive}")
    archive_root = archive.resolve(strict=True)
    summary = archive / "budget_audit.json"
    try:
        summary_st = os.lstat(summary)
    except OSError as exc:
        raise ValueError(f"missing archive summary {summary}: {exc}") from exc
    require(not _is_link_or_reparse(summary, summary_st) and stat.S_ISREG(summary_st.st_mode)
            and summary.resolve(strict=True) == archive_root / "budget_audit.json",
            "missing or redirected budget_audit.json")
    digest = checksum(summary)
    directory = ROOT / "tests/final-review"
    entry = str(directory)
    sys.path.insert(0, entry)  # Same local adapter imports as verify.py --verify-archive.
    try:
        reader = runpy.run_path(str(directory / "verify.py"))
        checked = reader["verify_archive_readback"](archive)
    finally:
        if entry in sys.path:
            sys.path.remove(entry)
    require(isinstance(checked, dict), "archive readback did not return a mapping")
    require(isinstance(checked.get("batch_id"), str) and bool(checked["batch_id"].strip()),
            "archive batch_id missing")
    require(_is_sha256(checked.get("revision")), "archive revision must be 64-hex SHA-256")
    require(type(checked.get("verified")) is int and checked["verified"] > 0,
            "archive verified count must be a positive integer")
    audit = read(summary)
    require(isinstance(audit, dict), "archive summary must be a JSON object")
    require(hmac.compare_digest(checksum(summary), digest), "archive summary changed during readback")
    require(isinstance(stages.get("batch"), str) and stages["batch"] == checked["batch_id"]
            and _is_sha256(stages.get("revision"))
            and hmac.compare_digest(stages["revision"], checked["revision"]),
            "stages and archive belong to different batches or revisions")
    results = audit.get("results")
    require(isinstance(results, list), "archive results must be a list")
    stats = {}
    for item in results:
        require(isinstance(item, dict), "invalid archive suite result entry")
        name, status = item.get("name"), item.get("status")
        require(isinstance(name, str) and bool(name.strip()) and isinstance(status, str),
                "archive suite result missing name or status")
        require(name not in stats, f"duplicate archive suite result: {name}")
        require(status == "pass", f"archive suite {name} did not pass: {status!r}")
        stats[name] = status
    stage_stats = stages.get("stats")
    require(isinstance(stage_stats, dict) and stats == stage_stats and len(stats) == checked["verified"],
            "stages.stats differs from archive")
    codes = stages.get("codes")
    require(isinstance(codes, dict), "stages.codes must be a JSON object")
    required = {"archive", "base", "docs", "engineering", "integration", "inventory", "perf", "scripts"}
    require(required <= codes.keys(), f"missing stages: {sorted(required - codes.keys())}")
    for name, code in [*codes.items(), ("parity", stages.get("parity")), ("replay", stages.get("replay"))]:
        require(type(code) is int and code == 0, f"stage {name} failed or missing: {code!r}")
    evidence_files = audit.get("evidence_files")
    require(isinstance(evidence_files, dict) and _is_sha256(evidence_files.get("vendor-lock.json")),
            "archive missing valid vendor-lock.json SHA-256")
    gates = audit.get("gates")
    require(isinstance(gates, dict), "archive missing gates summary")
    gate_state = gates.get("product_release_gate")
    require(isinstance(gate_state, str) and gate_state in VALID_RELEASE_GATES,
            f"invalid product_release_gate: {gate_state!r}")
    require(gate_state != "fail", "archive product_release_gate is fail")
    blockers = gates.get("release_blocker_count")
    require(type(blockers) is int and blockers >= 0, f"invalid release_blocker_count: {blockers!r}")
    if "engineering_regression_gate" in gates:
        require(gates["engineering_regression_gate"] == "pass", "archive engineering_regression_gate is not pass")
    if "engineering_regression_gate" in audit:
        require(audit["engineering_regression_gate"] == "pass", "archive engineering_regression_gate is not pass")
    if "product_release_gate" in audit:
        require(audit["product_release_gate"] == gate_state, "inconsistent product_release_gate in archive summary")
    if "status" in audit:
        require(audit["status"] == gate_state, "inconsistent status in archive summary")
    if "release_blockers" in gates:
        require(isinstance(gates["release_blockers"], list) and len(gates["release_blockers"]) == blockers,
                "inconsistent release_blockers count")
    if gate_state == "blocked":
        require(blockers > 0, "blocked gate must report positive release_blocker_count")
    if blockers > 0:
        require(gate_state != "approved", "cannot mask positive release blockers as approved")
    checked["summary_sha256"] = digest
    checked["vendor_sha256"] = evidence_files["vendor-lock.json"]
    return checked, stats, gates


def example():
    return [dict(domain="01", task="SUST-01", host="D3D12", batch_id="<archive batch_id>",
                 revision="<archive revision>", vendor_sha256="<archive vendor_sha256>",
                 artifact=dict(path="game.zip", sha256="<sha256>"),
                 evidence=dict(path="01/d3d12.md", sha256="<sha256>"),
                 author="<executor>", reviewer="<independent reviewer>")]


def evidence_index(path, batch, domains):
    """Check local references only. Reviewers still check the actual measurements and signatures."""
    if path is None:
        return {}
    if isinstance(path, str):
        require(bool(path.strip()), "reviews path cannot be empty")
    review_path = Path(path)
    records = read(review_path)
    base = review_path.resolve(strict=True).parent
    index, digests, artifacts = {}, {}, {}
    require(isinstance(records, list), "reviews must be a JSON array")
    for row in records:
        require(isinstance(row, dict) and row.keys() == REVIEW_KEYS, "invalid review entry schema")
        key, host, task = row["domain"], row["host"], row["task"]
        require(isinstance(key, str) and key in domains
                and isinstance(host, str) and host in HOSTS
                and isinstance(task, str) and task == domains[key]["task"],
                f"unknown domain, task or host: {key}/{host}")
        require((key, host) not in index, f"duplicate review: {key}/{host}")
        require(isinstance(row["batch_id"], str) and row["batch_id"] == batch["batch_id"],
                f"{key}/{host}: mismatched batch_id")
        for field in ("revision", "vendor_sha256"):
            require(_is_sha256(row[field]) and hmac.compare_digest(row[field], batch[field]),
                    f"{key}/{host}: mismatched {field}")
        author, reviewer = row["author"], row["reviewer"]
        require(all(isinstance(person, str) and person.strip() for person in (author, reviewer))
                and author.strip().casefold() != reviewer.strip().casefold(),
                f"{key}/{host}: missing independent reviewer")
        for field in ("artifact", "evidence"):
            ref = row[field]
            require(isinstance(ref, dict) and ref.keys() == FILE_REF_KEYS,
                    f"{key}/{host}: invalid {field} schema")
            require(_is_sha256(ref["sha256"]), f"{key}/{host}: invalid {field} digest")
            item = _resolve_local_file(base, ref["path"], f"{key}/{host}: {field}")
            if item not in digests:
                digests[item] = checksum(item)
            require(hmac.compare_digest(digests[item], ref["sha256"]), f"{key}/{host}: wrong {field} digest")
        target = host.split("-")[0]  # One Web package, three distinct host measurements.
        digest = row["artifact"]["sha256"]
        expected_target = artifacts.setdefault(target, digest)
        require(hmac.compare_digest(expected_target, digest), f"mixed artifacts for {target}")
        index[key, host] = row
    return index


def report(stages, archive, reviews=None):
    for label, value in (("stages", stages), ("archive", archive)):
        if isinstance(value, str):
            require(bool(value.strip()), f"{label} path cannot be empty")
    if reviews is not None and isinstance(reviews, str):
        require(bool(reviews.strip()), "reviews path cannot be empty")
    domains = matrix()
    recorded_grades = {key: (row["recorded_level"], row["recorded_status"]) for key, row in domains.items()}
    batch, stats, gates = engineering(read(stages), archive)
    has_unready_domain = any(
        level not in {"L4", "L5"} or status in {"待验", "阻塞"}
        for level, status in recorded_grades.values()
    )
    if has_unready_domain:
        require(gates["product_release_gate"] == "blocked",
                "cannot mask blocked product release gate while domains remain unready or blocked")
    index = evidence_index(reviews, batch, domains)
    for key, row in domains.items():
        row["engineering"] = {name: stats.get(name, "not_run") for name in SUITES[key].split()}
        row["references"] = [index[key, host] for host in HOSTS if (key, host) in index]
        row["missing_hosts"] = [host for host in HOSTS if (key, host) not in index]
        row["review_required"] = ["DEFINITION_OF_DONE.md 01–15", "independent review"]
        if key == "24":
            row["review_required"].append("BLIND-03 / PILOT-03 independent authors and full trial denominator")
        require((row["recorded_level"], row["recorded_status"]) == recorded_grades[key],
                f"{key}: recorded grade mutated")
    return dict(batch=batch, archive_gates=gates, domains=domains,
                scope="Engineering coverage and file references only. No domain promotion or release approval.")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--example", action="store_true", help="print a --reviews entry template and exit")
    parser.add_argument("--stages", type=Path)
    parser.add_argument("--archive", type=Path)
    parser.add_argument("--reviews", type=Path)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)
    if args.example:
        _safe_print(json.dumps(example(), indent=2))
        return 0
    if not args.stages or not args.archive:
        parser.error("--stages and --archive are required")
    try:
        data = report(args.stages, args.archive, args.reviews)
    except (OSError, ValueError, TypeError, KeyError, AttributeError, IndexError) as exc:
        _safe_print(f"domain audit failed: {exc}", stream=sys.stderr)
        return 1
    if args.json:
        _safe_print(json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False, sort_keys=True))
    else:
        batch, gates = data["batch"], data["archive_gates"]
        lines = [
            f"批次 {batch['batch_id']}  冻结摘要 {batch['revision']}",
            f"工程回读 {batch['verified']} 项，归档发布判定 {gates['product_release_gate']}，"
            f"阻塞 {gates['release_blocker_count']} 项。仅核对专项及文件引用，领域等级与发布授权不变。",
        ]
        for key, row in data["domains"].items():
            coverage = " ".join(f"{name}={status}" for name, status in row["engineering"].items())
            lines.append(f"{key} {row['name']} {row['task']} {row['recorded_level']} {row['recorded_status']}  {coverage}")
            lines.append(f"   本机 {row['local']}\n   外部 {row['external']}")
            lines.append("   缺宿主引用 " + (", ".join(row["missing_hosts"]) or "无，仍须逐项独立复核"))
        _safe_print("\n".join(lines))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
