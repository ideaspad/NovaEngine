"""Read back a frozen engineering batch against the 25-domain review matrix.

python -B -X utf8 scripts/domain_readiness.py --stages full32/stages.json --archive q32/final-review

Exit 0 means the engineering records agree. It never signs off a domain or product.
The optional --reviews file is a JSON list of per-domain, per-host evidence references.
Use --example for the format. All referenced paths are relative to that file.
"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import runpy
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


def require(ok, message):
    if not ok:
        raise ValueError(message)


def rows(path, columns):
    result = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if not re.match(r"^\|\s*\d\d\s*\|", line):
            continue
        cells = [cell.strip() for cell in line.split("|")[1:-1]]
        key = cells[0]
        if key == "17":
            continue
        require(len(cells) == columns and all(cells) and key not in result, f"{path}: invalid row {key}")
        result[key] = cells
    require(result.keys() == SUITES.keys(), f"{path}: domain mismatch {result.keys() ^ SUITES.keys()}")
    return result


def matrix(root=ROOT):
    levels = rows(root / "docs/engineering/PRODUCTION_READINESS.md", 8)
    work = rows(root / "reports/r32-domains.md", 6)
    result = {}
    for key, (_, name, level, _, status, task, _, _) in levels.items():
        _, label, primary, _, local, external = work[key]
        require((name, task) == (label, primary), f"{key}: inconsistent domain or primary task")
        result[key] = dict(name=name, task=task, recorded_level=level, recorded_status=status,
                           local=local, external=external)
    return result


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def checksum(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def engineering(stages, archive):
    # Only execute the reader in this checkout, never Python from the archive.
    summary = archive / "budget_audit.json"
    digest = checksum(summary)
    directory = ROOT / "tests/final-review"
    sys.path.insert(0, str(directory))  # Same local adapter imports as verify.py --verify-archive.
    try:
        reader = runpy.run_path(str(directory / "verify.py"))
        checked = reader["verify_archive_readback"](archive)
    finally:
        sys.path.pop(0)
    audit = read(summary)
    require(checksum(summary) == digest, "archive summary changed during readback")
    require(stages["batch"] == checked["batch_id"] and stages["revision"] == checked["revision"],
            "stages and archive belong to different batches or revisions")
    stats = {item["name"]: item["status"] for item in audit["results"]}
    require(stats == stages["stats"] and len(stats) == checked["verified"], "stages.stats differs from archive")
    codes = stages["codes"]
    required = {"archive", "base", "docs", "engineering", "integration", "inventory", "perf", "scripts"}
    require(required <= codes.keys(), f"missing stages: {sorted(required - codes.keys())}")
    for name, code in [*codes.items(), ("parity", stages["parity"]), ("replay", stages["replay"])]:
        require(type(code) is int and code == 0, f"stage {name} failed or missing: {code!r}")
    checked["summary_sha256"] = digest
    checked["vendor_sha256"] = audit["evidence_files"]["vendor-lock.json"]
    return checked, stats, audit["gates"]


def example():
    return [dict(domain="01", task="SUST-01", host="D3D12", batch_id="<archive batch_id>",
                 revision="<archive revision>", vendor_sha256="<archive vendor_sha256>",
                 artifact=dict(path="game.zip", sha256="<sha256>"),
                 evidence=dict(path="01/d3d12.md", sha256="<sha256>"),
                 author="<executor>", reviewer="<independent reviewer>")]


def evidence_index(path, batch, domains):
    """Check local references only. Reviewers still check the actual measurements and signatures."""
    if not path:
        return {}
    base = path.resolve().parent
    index, digests, artifacts = {}, {}, {}
    records = read(path)
    require(isinstance(records, list), "reviews must be a JSON array")
    for row in records:
        key, host = row["domain"], row["host"]
        require(key in domains and host in HOSTS and row["task"] == domains[key]["task"],
                f"unknown domain, task or host: {key}/{host}")
        require((key, host) not in index, f"duplicate review: {key}/{host}")
        for field in ("batch_id", "revision", "vendor_sha256"):
            require(row[field] == batch[field], f"{key}/{host}: mismatched {field}")
        author, reviewer = row["author"], row["reviewer"]
        require(all(isinstance(person, str) and person.strip() for person in (author, reviewer))
                and author.strip().casefold() != reviewer.strip().casefold(),
                f"{key}/{host}: missing independent reviewer")
        for field in ("artifact", "evidence"):
            ref = row[field]
            item = (base / ref["path"]).resolve()
            require(item.is_relative_to(base) and item.is_file() and item.stat().st_size,
                    f"{key}/{host}: missing or external {field}")
            if item not in digests:
                digests[item] = checksum(item)
            require(digests[item] == ref["sha256"], f"{key}/{host}: wrong {field} digest")
        target = host.split("-")[0]  # One Web package, three distinct host measurements.
        digest = row["artifact"]["sha256"]
        require(artifacts.setdefault(target, digest) == digest, f"mixed artifacts for {target}")
        index[key, host] = row
    return index


def report(stages, archive, reviews=None):
    domains = matrix()
    batch, stats, gates = engineering(read(stages), archive)
    index = evidence_index(reviews, batch, domains)
    for key, row in domains.items():
        row["engineering"] = {name: stats.get(name, "not_run") for name in SUITES[key].split()}
        row["references"] = [index[key, host] for host in HOSTS if (key, host) in index]
        row["missing_hosts"] = [host for host in HOSTS if (key, host) not in index]
        row["review_required"] = ["DEFINITION_OF_DONE.md 01–15", "independent review"]
        if key == "24":
            row["review_required"].append("BLIND-03 / PILOT-03 independent authors and full trial denominator")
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
        print(json.dumps(example(), indent=2))
        return 0
    if not args.stages or not args.archive:
        parser.error("--stages and --archive are required")
    try:
        data = report(args.stages, args.archive, args.reviews)
    except (OSError, ValueError, TypeError, KeyError, AttributeError, IndexError) as exc:
        print(f"domain audit failed: {exc}", file=sys.stderr)
        return 1
    if args.json:
        print(json.dumps(data, ensure_ascii=False, indent=2))
    else:
        batch, gates = data["batch"], data["archive_gates"]
        print(f"批次 {batch['batch_id']}  冻结摘要 {batch['revision']}")
        print(f"工程回读 {batch['verified']} 项，归档发布判定 {gates['product_release_gate']}，"
              f"阻塞 {gates['release_blocker_count']} 项。仅核对专项及文件引用，领域等级与发布授权不变。")
        for key, row in data["domains"].items():
            coverage = " ".join(f"{name}={status}" for name, status in row["engineering"].items())
            print(f"{key} {row['name']} {row['task']} {row['recorded_level']} {row['recorded_status']}  {coverage}")
            print(f"   本机 {row['local']}\n   外部 {row['external']}")
            print("   缺宿主引用 " + (", ".join(row["missing_hosts"]) or "无，仍须逐项独立复核"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
