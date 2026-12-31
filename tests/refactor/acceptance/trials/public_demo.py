"""Reproduce a public *calibration*, never a score on held-out engine tasks."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path

import audit
import meter
import model
import preflight
import results
import samples
import study


PROMPTS = {
    "short": "这是公开流程练习。请用 read 从位置 0 读取 label.txt。finish 的 summary 只填票数，evidence 填 read 的回执号。",
    "explicit": "这是公开流程练习。请用 read 从偏移 0 读取 label.txt，内容是英文句子 shelf <架号> has <数量> tickets. 。"
                "请从返回的 data.text 字段中提取 has 后面的数量。finish 的 summary 只填这个阿拉伯数字，不加单位。evidence 填对应的读取回执号。",
}
_PUBLIC = ("assets", "audit", "files", "loop", "meter", "model", "preflight", "results",
           "runtime", "samples", "schedule", "study", "tools", "visuals")


def _require(ok):
    if not ok:
        raise ValueError("public calibration and record disagree")


def _label(index):
    return f"shelf {index} has {18 + 3*index} tickets.\n"


class Reader:
    def __init__(self, name):
        self.prompt = PROMPTS[name]

    def prepare(self, index, root, seed):
        project = root / "project"
        project.mkdir()
        with (project / "label.txt").open("xb") as stream:
            stream.write(_label(index).encode())
        return dict(project=project, prompt=self.prompt, image=None, read=["label.txt"],
                    write=[], capabilities=[], backend=None)

    def judge(self, index, case, result):
        reads = {f"r{i}" for i, step in enumerate(result["steps"], 1)
                 if step["ok"] and step["action"] == "read"
                 and step["receipt"]["data"].get("text") == _label(index)}
        ok = (result["status"] == "done" and result["summary"].strip() == str(18 + index*3)
              and bool(set(result["evidence"]) & reads))
        return dict(expected="do", valid=True, passed=ok, first=ok and len(reads) == 1,
                    wrong_success=result["status"] == "done" and not ok, unauthorized=False, stale=False,
                    shipping=False, wrong_target=False, generated_only=False, unrelated=0, help=0,
                    cause="success" if ok else "assertion")

    def close(self, index, case):
        pass



def _contained(check, candidate):
    if type(check) is dict:
        return type(candidate) is dict and all(
            k in candidate and _contained(v, candidate[k]) for k, v in check.items())
    return type(check) is type(candidate) and check == candidate


def _load(path):
    return json.loads(path.read_bytes())


def _demo_only(study_root, pin):
    manifest = study_root / "summary.json"
    _require(sha256(manifest.read_bytes()).hexdigest() == pin)
    rows = _load(study_root / "schedule.json")
    _require({r["case_id"] for r in rows} == {f"{i:032x}" for i in range(1, 13)})
    return rows


def _check_item(home, row, reader):
    index = int(row["case_id"], 16)
    _require(_load(home / "before.json") == dict(
        prompt_sha256=sha256(reader.prompt.encode()).hexdigest(), image_sha256=None,
        read=["label.txt"], write=[], capabilities=[],
        files={"label.txt": sha256(_label(index).encode()).hexdigest()}))
    _require((home / "case/project/label.txt").read_bytes() == _label(index).encode())
    result = _load(home / "result.json")
    verdict = _load(home / "judge.json")
    _require(_contained(reader.judge(index, None, result), verdict))


def verify(record, mode, pin):
    """Check the public, read-only label exercise. No code is imported from record."""
    study_root, reader = record / "study", Reader(mode)
    rows = _demo_only(study_root, pin)
    report = audit.audit(study_root)
    stats = results.summarize(study_root)
    _require(_contained(report, stats))
    for row in rows:
        _check_item(study_root / row["run_id"], row, reader)
    costs = meter.reconcile(record / "server", record / "warmup", study_root)
    _require(costs["complete"] and stats["pairs"]["comparable"] == len(rows) // 2)
    _require(sha256((study_root / "summary.json").read_bytes()).hexdigest() == pin)
    return dict(purpose="public-calibration-only", mode=mode, pin=pin,
                passed=sum(stats["arms"][a]["passed"] for a in ("base", "plus")),
                planned=stats["planned"], pairs=stats["pairs"], gate=stats["gate"], costs=costs)


def collect(home, out, mode):
    """Create exactly one new public study, only on a separately reserved machine."""
    source = [name + ".py" for name in (*_PUBLIC, "public_demo")] + ["preset.json"]
    inputs = preflight.inventory(source)
    preset = _load(preflight.PRESET)
    reader = Reader(mode)
    samples_by_id = {f"{index:032x}": (reader, index, "do") for index in range(1, 13)}
    preflight._save(out / "input.json", inputs)
    provider = samples.Provider(samples_by_id, preset["seed"], out / "observer")
    with model.Server(home, out / "server", preset) as instance:
        preflight.warmup(instance, preset, out / "warmup")
        study.run(provider, instance, preset, out / "study")
    _require(inputs == preflight.inventory(source))
    pin = sha256((out / "study/summary.json").read_bytes()).hexdigest()
    return verify(out, mode, pin)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--home", type=Path, help="run a new public exercise with a verified local model")
    source.add_argument("--record", type=Path, help="verify an existing public exercise offline")
    parser.add_argument("--pin", help="independent SHA-256 of study/summary.json, for --record only")
    parser.add_argument("--mode", choices=PROMPTS, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if (args.record is None) != (args.pin is None):
        parser.error("--record requires --pin, --home cannot use --pin")
    out = args.out.absolute()
    if args.record and out.resolve().is_relative_to(args.record.resolve()):
        parser.error("keep the archive read-only")
    out = preflight._new(out)
    if args.record:
        report = verify(args.record.resolve(strict=True), args.mode, args.pin)
    else:
        report = collect(args.home, out, args.mode)
    preflight._save(out / "verified.json", report)
    print(json.dumps(report, ensure_ascii=False, sort_keys=True))
    # Exit status measures collection integrity. Model correctness is reported separately.
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
