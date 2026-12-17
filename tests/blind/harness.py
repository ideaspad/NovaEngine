"""Deterministic offline author packet, leakage controls and full attempt ledger."""
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import sys
from time import monotonic

from generate_api import generate, verify_bindings
from sealed import assertions

HERE = Path(__file__).resolve().parent
SEALED = HERE / "sealed"
REFERENCE = [(SEALED / path).read_text() for path in ("reference.das", "hud.rml", "hud.rcss", "upgrade.das")]
# Frozen before invoking any candidate. The first index is the submission,
# subsequent indexes under the same trial count as repairs.
PLAN = (("syntax", 0, False), ("syntax", 1, False), ("old_logic", 0, False),
        ("static_label", 0, False), ("clipped", 0, False), ("clipped", 1, True),
        ("budget", 0, False))


def require(value, detail):
    if not value:
        raise ValueError(detail)


def leakage(packet):
    flags = []
    if set(packet) != {"brief.md", "DAS_GAME_API.md"}:
        flags.append("unexpected-file")
    prompt = "\n".join(packet.values())
    if any(x in prompt for x in ("sealed/", "private_canary", assertions.CANARY, *assertions.HASHES)):
        flags.append("private-oracle")
    compact = "".join(prompt.split())
    if any("".join(REFERENCE[i].split()) in compact for i in (0, 3)) or "letscore=" in "".join(packet.get("brief.md", "").split()):
        flags.append("reference-code")
    return flags


def prepare(out, schema):
    doc = generate(schema)
    require(doc == generate(json.loads(json.dumps(schema))), "non-deterministic API")
    verify_bindings(doc, HERE.parents[1] / "engine/modules/dascript/dascript_language.cpp")
    require("score (field 7, int)" in doc and "private_canary" not in doc, "field visibility")
    public = out / "packet"
    public.mkdir(exist_ok=True)
    (public / "DAS_GAME_API.md").write_bytes(doc.encode())
    (public / "brief.md").write_bytes((HERE / "public/brief.md").read_bytes())
    packet = {f.name: f.read_text(encoding="utf8") for f in public.iterdir() if f.is_file()}
    require(len(list(public.iterdir())) == 2, "unexpected packet contents")
    clean = leakage(packet)
    negative = leakage(dict(packet, **{"brief.md": assertions.CANARY + "\n" + REFERENCE[0]}))
    write(out / "leakage.json", dict(public=clean, deliberate=negative))
    require(not clean and negative == ["private-oracle", "reference-code"], "leakage control")
    write(out / "plan.json", dict(rounds=PLAN, timeout_seconds=30, allowed=["public packet", "local Probe"],
                                  model=None, tokens=None, source="offline replay",
                                  hashes={str(p.name): sha256(p.read_bytes()).hexdigest()
                                          for p in [*public.iterdir(), *sorted(SEALED.glob("*.*")), HERE / "attempts.py"]}))
    # The fixture gets no absolute project paths, module imports or oracle output.
    data = subprocess.check_output([sys.executable, "-I", "-B", "-c", (HERE / "attempts.py").read_text()],
                                   cwd=public, timeout=30)
    attempts = json.loads(data)
    require(len(attempts) == len(PLAN), "missing attempt")
    write(out / "attempts.json", attempts)
    examples = re.findall(r"```das\n(.*?)```", doc, re.S)
    require(len(examples) == 3, "example count")
    return attempts, examples


def write(path, data):
    path.write_bytes((json.dumps(data, indent=2, sort_keys=True) + "\n").encode())


def exercise(out, abi, command, env, prepared):
    attempts, examples = prepared
    root = out / (abi + "_rounds")
    root.mkdir(exist_ok=True)
    times, rows, traces = {}, [], {}

    def run(label, candidate):
        folder = root / label
        folder.mkdir(exist_ok=True)
        start = monotonic()
        try:
            if candidate is None:
                return {"status": "timeout", "simulated": True}
            proc = subprocess.run([*command, *candidate], env=env, cwd=folder, timeout=30, capture_output=True)
            (folder / "stderr.log").write_bytes(proc.stderr)
            (folder / "stdout.log").write_bytes(proc.stdout)
            text = proc.stdout.decode().replace("\r", "").strip()
            traces[label] = sha256(text.encode()).hexdigest()
            if proc.returncode or not text.endswith("ACTIVE count=0 bytes=0"):
                return {"status": "infrastructure", "exit": proc.returncode}
            errors = [json.loads(s[6:]) for s in text.splitlines() if s.startswith("ERROR ")]
            if errors:
                return {"status": "compile", "diagnostics": errors}
            checks = assertions.evaluate(text, folder)
            return {"status": "pass" if all(checks.values()) else "failed", "checks": checks}
        except subprocess.TimeoutExpired:
            return {"status": "timeout", "simulated": False}
        # Preserve malformed tool output (including corrupt zlib data) as a
        # failed infrastructure row. The acceptance gate checks it below.
        except Exception as error:
            return {"status": "infrastructure", "message": str(error)}
        finally:
            times[label] = round(monotonic() - start, 6)

    control = run("reference", REFERENCE)
    for i, ((trial, repair, manual), candidate) in enumerate(zip(PLAN, attempts, strict=True)):
        item = run(str(i), candidate)
        checks = item.get("checks", {})
        rows.append(dict(trial=trial, repair=repair, manual=manual,
                         intervention="restore button offset" if manual else None,
                         assertions_passed=sum(checks.values()), assertions_planned=6, **item))
        write(root / "rounds.json", rows)
    final = {row["trial"]: row for row in rows}
    summary = dict(rounds=len(rows), trials=len(final), reference=control, traces=traces,
                   assertions_passed=sum(row["assertions_passed"] for row in rows),
                   assertions_planned=sum(row["assertions_planned"] for row in rows))
    for name, group in (("attempts", rows), ("final", final.values())):
        summary[name] = {
            "autonomous": sum(r["status"] == "pass" and not r["manual"] for r in group),
            "assisted": sum(r["status"] == "pass" and r["manual"] for r in group),
            "infrastructure": sum(r["status"] == "infrastructure" for r in group),
            "unfinished": sum(r["status"] in ("failed", "compile", "timeout") for r in group)}
    write(root / "summary.json", summary)
    write(root / "seconds.json", times)
    require(control["status"] == "pass", control)
    require([r["status"] for r in rows] == ["compile", "pass", "failed", "failed", "failed", "pass", "timeout"], rows)
    require(not rows[2]["checks"]["state2"] and rows[3]["checks"]["state2"]
            and not rows[3]["checks"]["layout2"] and not rows[3]["checks"]["pixels2"]
            and not rows[4]["checks"]["layout1"], "negative oracles")
    require(summary["attempts"] == dict(autonomous=1, assisted=1, infrastructure=0, unfinished=5)
            and summary["final"] == dict(autonomous=1, assisted=1, infrastructure=0, unfinished=3), summary)
    if abi == "vm":
        for index, example in enumerate(examples):
            example_run = run("example" + str(index), [example, *REFERENCE[1:3], example])
            require("checks" in example_run, example_run)
        write(root / "seconds.json", times)
    return rows, {k: v for k, v in traces.items() if not k.startswith("example")}

