"""Deterministic offline author packet, leakage controls and full attempt ledger."""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
from time import monotonic

sys.dont_write_bytecode = True

from generate_api import (
    ensure_safe_dir,
    generate,
    parse_json_strict,
    safe_read_bytes,
    safe_read_text,
    safe_write_bytes,
    validate_safe_label,
    verify_bindings,
)
from sealed import assertions

HERE = Path(__file__).resolve().parent
SEALED = HERE / "sealed"
REFERENCE = [
    safe_read_text(SEALED / path, base_dir=SEALED)
    for path in ("reference.das", "hud.rml", "hud.rcss", "upgrade.das")
]
# Frozen before invoking any candidate. The first index is the submission,
# subsequent indexes under the same trial count as repairs.
PLAN = (("syntax", 0, False), ("syntax", 1, False), ("old_logic", 0, False),
        ("static_label", 0, False), ("clipped", 0, False), ("clipped", 1, True),
        ("budget", 0, False))
_SUBPROCESS_TIMEOUT_SECONDS = 30
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400)


def require(value, detail):
    if not value:
        raise ValueError(detail)


def _validate_candidate(candidate) -> list[str] | None:
    if candidate is None:
        return None
    if not isinstance(candidate, (list, tuple)) or len(candidate) != 4:
        raise ValueError("candidate must be None or a 4-item sequence")
    validated: list[str] = []
    for item in candidate:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError("candidate item must be a NUL-free string")
        validated.append(item)
    return validated


def _validate_command(command) -> list[str]:
    if isinstance(command, (str, bytes)) or not isinstance(command, (list, tuple)) or not command:
        raise ValueError("command must be a non-empty sequence of arguments")
    args: list[str] = []
    for part in command:
        text = os.fspath(part)
        if not isinstance(text, str) or not text or "\x00" in text:
            raise ValueError("invalid command argument")
        args.append(text)
    return args


def _isolated_python_env(temp_dir: Path) -> dict[str, str]:
    iso_env: dict[str, str] = {
        "PYTHONDONTWRITEBYTECODE": "1",
        "PYTHONUTF8": "1",
        "TEMP": str(temp_dir),
        "TMP": str(temp_dir),
    }
    for key in ("SYSTEMROOT", "WINDIR", "COMSPEC", "PATHEXT"):
        val = os.environ.get(key)
        if val:
            iso_env[key] = val
    return iso_env


def _read_packet_dir(public: Path) -> dict[str, str]:
    packet: dict[str, str] = {}
    entries = sorted(os.scandir(public), key=lambda e: e.name)
    for entry in entries:
        entry_path = public / entry.name
        is_junction = getattr(entry_path, "is_junction", None)
        if callable(is_junction) and is_junction():
            raise ValueError(f"junction inside packet directory: {entry.name}")
        st = os.lstat(entry_path)
        if stat.S_ISLNK(st.st_mode) or (getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError(f"symlink or reparse point inside packet directory: {entry.name}")
        if not stat.S_ISREG(st.st_mode):
            raise ValueError(f"non-regular entry inside packet directory: {entry.name}")
        packet[entry.name] = safe_read_text(entry_path, base_dir=public)
    return packet


def leakage(packet):
    if not isinstance(packet, dict):
        raise ValueError("packet must be a dict")
    for name, content in packet.items():
        if not isinstance(name, str) or not isinstance(content, str) or "\x00" in name or "\x00" in content:
            raise ValueError("packet keys and values must be NUL-free strings")
    flags = []
    if set(packet) != {"brief.md", "DAS_GAME_API.md"}:
        flags.append("unexpected-file")
    prompt = "\n".join(packet[k] for k in sorted(packet))
    prompt_lower = prompt.lower()
    oracle_tokens = ("sealed/", "sealed\\", "private_canary", assertions.CANARY, *assertions.HASHES)
    if any(token in prompt or token.lower() in prompt_lower for token in oracle_tokens):
        flags.append("private-oracle")
    compact = "".join(prompt.split())
    if any("".join(REFERENCE[i].split()) in compact for i in (0, 3)) or "letscore=" in "".join(packet.get("brief.md", "").split()):
        flags.append("reference-code")
    return flags


def prepare(out, schema):
    out_dir = ensure_safe_dir(out)
    doc = generate(schema)
    roundtrip = parse_json_strict(json.dumps(schema, allow_nan=False), expect_object=True)
    require(doc == generate(roundtrip), "non-deterministic API")
    permuted = deepcopy(roundtrip)
    permuted["types"][0]["properties"].reverse()
    permuted["types"][0]["methods"].reverse()
    require(doc == generate(permuted), "order-dependent API generation")
    verify_bindings(doc, HERE.parents[1] / "engine/modules/dascript/dascript_language.cpp")
    require("score (field 7, int)" in doc and "private_canary" not in doc, "field visibility")
    public = ensure_safe_dir(out_dir / "packet", base_dir=out_dir)
    safe_write_bytes(public / "DAS_GAME_API.md", doc.encode("utf-8"), base_dir=public)
    brief_bytes = safe_read_bytes(HERE / "public/brief.md", base_dir=HERE / "public")
    safe_write_bytes(public / "brief.md", brief_bytes, base_dir=public)
    packet = _read_packet_dir(public)
    require(len(packet) == 2, "unexpected packet contents")
    clean = leakage(packet)
    negative = leakage(dict(packet, **{"brief.md": assertions.CANARY + "\n" + REFERENCE[0]}))
    write(out_dir / "leakage.json", dict(public=clean, deliberate=negative), base_dir=out_dir)
    require(not clean and negative == ["private-oracle", "reference-code"], "leakage control")

    sealed_files = sorted(
        p for p in SEALED.glob("*.*")
        if p.name != "__pycache__" and p.suffix != ".pyc"
    )
    hashes: dict[str, str] = {}
    for p in sorted(public.iterdir(), key=lambda item: item.name):
        hashes[p.name] = sha256(safe_read_bytes(p, base_dir=public)).hexdigest()
    for p in sealed_files:
        hashes[p.name] = sha256(safe_read_bytes(p, base_dir=SEALED)).hexdigest()
    attempts_path = HERE / "attempts.py"
    attempts_bytes = safe_read_bytes(attempts_path, base_dir=HERE)
    hashes[attempts_path.name] = sha256(attempts_bytes).hexdigest()

    write(
        out_dir / "plan.json",
        dict(
            rounds=PLAN,
            timeout_seconds=_SUBPROCESS_TIMEOUT_SECONDS,
            allowed=["public packet", "local Probe"],
            model=None,
            tokens=None,
            source="offline replay",
            hashes=hashes,
        ),
        base_dir=out_dir,
    )
    # The fixture gets no absolute project paths, module imports or oracle output.
    attempts_source = attempts_bytes.decode("utf-8", errors="strict").replace("\r\n", "\n").replace("\r", "\n")
    require("\x00" not in attempts_source, "NUL byte in attempts.py")
    proc = subprocess.run(
        [sys.executable, "-I", "-B", "-c", attempts_source],
        cwd=public,
        env=_isolated_python_env(out_dir),
        shell=False,
        timeout=_SUBPROCESS_TIMEOUT_SECONDS,
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        err_tail = proc.stderr.decode("utf-8", errors="replace")[-1000:]
        raise RuntimeError(f"attempts fixture failed (exit {proc.returncode}): {err_tail}")
    attempts_raw = parse_json_strict(proc.stdout.decode("utf-8", errors="strict"))
    require(isinstance(attempts_raw, list) and len(attempts_raw) == len(PLAN), "missing attempt")
    attempts = [_validate_candidate(item) for item in attempts_raw]
    write(out_dir / "attempts.json", attempts, base_dir=out_dir)
    examples = re.findall(r"```das\n(.*?)```", doc, re.S)
    require(len(examples) == 3, "example count")
    return attempts, examples


def write(path, data, *, base_dir: Path | None = None):
    payload = (json.dumps(data, indent=2, sort_keys=True, allow_nan=False) + "\n").encode("utf-8")
    safe_write_bytes(path, payload, base_dir=base_dir)


def exercise(out, abi, command, env, prepared):
    out_dir = ensure_safe_dir(out)
    safe_abi = validate_safe_label(abi)
    cmd_args = _validate_command(command)
    run_env = dict(os.environ if env is None else env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    attempts, examples = prepared
    require(isinstance(attempts, list) and len(attempts) == len(PLAN), "invalid prepared attempts")
    require(isinstance(examples, list) and all(isinstance(ex, str) and "\x00" not in ex for ex in examples),
            "invalid prepared examples")

    root = ensure_safe_dir(out_dir / (safe_abi + "_rounds"), base_dir=out_dir)
    times, rows, traces = {}, [], {}

    def run(label, candidate):
        safe_label = validate_safe_label(label)
        folder = ensure_safe_dir(root / safe_label, base_dir=root)
        start = monotonic()
        try:
            validated = _validate_candidate(candidate)
            if validated is None:
                return {"status": "timeout", "simulated": True}
            proc = subprocess.run(
                [*cmd_args, *validated],
                env=run_env,
                cwd=folder,
                shell=False,
                timeout=_SUBPROCESS_TIMEOUT_SECONDS,
                capture_output=True,
                check=False,
            )
            safe_write_bytes(folder / "stderr.log", proc.stderr, base_dir=folder)
            safe_write_bytes(folder / "stdout.log", proc.stdout, base_dir=folder)
            text = proc.stdout.decode("utf-8", errors="strict").replace("\r", "").strip()
            require("\x00" not in text, "NUL byte in candidate stdout")
            traces[safe_label] = sha256(text.encode("utf-8")).hexdigest()
            if proc.returncode or not text.endswith("ACTIVE count=0 bytes=0"):
                return {"status": "infrastructure", "exit": proc.returncode}
            errors = [
                parse_json_strict(s[6:], expect_object=True)
                for s in text.splitlines()
                if s.startswith("ERROR ")
            ]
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
            times[safe_label] = round(monotonic() - start, 6)

    control = run("reference", REFERENCE)
    for i, ((trial, repair, manual), candidate) in enumerate(zip(PLAN, attempts, strict=True)):
        item = run(str(i), candidate)
        checks = item.get("checks", {})
        rows.append(dict(trial=trial, repair=repair, manual=manual,
                         intervention="restore button offset" if manual else None,
                         assertions_passed=sum(checks.values()), assertions_planned=6, **item))
        write(root / "rounds.json", rows, base_dir=root)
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
    write(root / "summary.json", summary, base_dir=root)
    write(root / "seconds.json", times, base_dir=root)
    require(control["status"] == "pass", control)
    require([r["status"] for r in rows] == ["compile", "pass", "failed", "failed", "failed", "pass", "timeout"], rows)
    require(not rows[2]["checks"]["state2"] and rows[3]["checks"]["state2"]
            and not rows[3]["checks"]["layout2"] and not rows[3]["checks"]["pixels2"]
            and not rows[4]["checks"]["layout1"], "negative oracles")
    require(summary["attempts"] == dict(autonomous=1, assisted=1, infrastructure=0, unfinished=5)
            and summary["final"] == dict(autonomous=1, assisted=1, infrastructure=0, unfinished=3), summary)
    if safe_abi == "vm":
        for index, example in enumerate(examples):
            example_run = run("example" + str(index), [example, *REFERENCE[1:3], example])
            require("checks" in example_run, example_run)
        write(root / "seconds.json", times, base_dir=root)
    return rows, {k: v for k, v in traces.items() if not k.startswith("example")}
