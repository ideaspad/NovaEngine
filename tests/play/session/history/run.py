"""PLTRACE-03 CPU adapter checks. This does not open a window or advance a game."""

import argparse
from base64 import b64encode
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
BRIDGE = ROOT / "engine/bridges/dev_session"
sys.path.insert(0, str(ROOT / "tools/qa_cli"))
from observe_request import validate_reply, validate_identity  # noqa: E402


def require(valid, reason):
    if not valid:
        raise ValueError(reason)


def pin(path):
    return sha256(path.read_bytes()).hexdigest()


def verify(data, out):
    journal = data["journal"]
    identity = validate_identity(journal["identity"] | dict(protocol=2, pipe="cpu-check"))
    rows = [*journal["rows"], *journal["next"], journal["stale"], journal["evicted"],
            *data["control"]["observed"], *(data["control"][k] for k in ("denied", "absent", "none"))]
    count = 0
    for row in rows:
        if row == {"event": "disconnect"}:
            continue
        validate_reply(row, {k: row[k] for k in ("seq", "op")}, identity)
        count += 1
    original, recovery = journal["rows"][3:5]
    words = [0] * 7 + [777, 0, 0]
    draw_pin = sha256(struct.pack("<20I", *(words * 2))).hexdigest()
    require(original["receipt"]["drawSha256"] == recovery["capture"]["drawSha256"] == draw_pin,
            "drawing commands changed on the way to the observation")
    require(original["receipt"]["simulatedLoss"] and original["receipt"]["file"] is None
            and original["receipt"]["sha256"] is None and original["receipt"] == recovery["receipt"],
            "failure replaced by redraw")
    require(recovery["capture"]["sha256"] == pin(out / "images/4.rgba")
            and journal["next"][-1]["receipt"]["sha256"] == pin(out / "images/5.rgba"),
            "image digest mismatch")
    return dict(replies=count, assertions=len(data["checks"]), redraws=journal["calls"],
                latestSeq=journal["latestSeq"], images=len(list((out / "images").glob("*.rgba"))))


def witness_checks(project, clip, request, witness):
    """Keep the original synthetic pin even if both a document and its local hash change."""
    from agent_frames import Gap, convert
    denied = {}

    def reject(case, sample, supplied, expected):
        try:
            convert(project, sample, request, witness_pin=supplied)
        except Gap as error:
            require(str(error) == expected, (case, expected, str(error)))
            denied[case] = str(error)
        else:
            raise ValueError(f"accepted invalid witness: {case}")

    reject("missingPin", clip, None, "witness_pin_required")
    other = ("0" if witness[0] != "0" else "1") + witness[1:]
    reject("wrongPin", clip, other, "witness_mismatch")
    changed = deepcopy(clip)
    changed["facts"][0]["after"] = 0
    reject("changedResult", changed, witness, "witness_mismatch")
    changed = deepcopy(clip)
    raw = b'{"enabled":0}'
    changed["facts"][0]["document64"] = b64encode(raw).decode("ascii")
    reject("changedDocument", changed, witness, "document_mismatch")
    changed["facts"][0]["sha256"] = sha256(raw).hexdigest()
    reject("changedDocumentAndDigest", changed, witness, "witness_mismatch")
    return dict(pin=witness, denied=denied)


def interop(command, out):
    """Replay synthetic gesture envelopes with the real C# command journal."""
    from agent_frames import convert, witness_digest
    from agent_outcome import trace
    fixture = runpy.run_path(str(HERE.parent / "frames/test_frames.py"))
    results, checks = {}, {}
    for label in ("accepted", "rejected", "read", "lost"):
        dropped = label == "lost"
        project, clip, _ = fixture["sample"](dropped=dropped, disconnected=dropped, rejected=label == "rejected")
        release = clip["frames"][-1]
        for step in clip["frames"]:
            step.update(latestSeq=int(step is release), history=[])
        for fact in clip["facts"]:
            fact["seq"] = 1
        source = out / (label + ".fixture")
        source.write_text(json.dumps(dict(start=clip["start"], release=release, disconnect=dropped,
                                         control=label != "read")), encoding="utf8")
        data = json.loads(command(label, [out / "preview/app/History.dll", source]))
        require(data["identity"] == clip["start"]["identity"] and data["latestSeq"] == 1
                and data["redraws"] == int(dropped), "C# journal mismatch")
        expected_ops = ["query", "capture", "query"] if dropped else ["query"]
        require(not clip["queries"] and [q["op"] for q in data["queries"]] == expected_ops,
                "unexpected query sequence")
        release.update(history=data["records"], supportsCapture=data["supportsCapture"])
        # Freeze the reference once, before any read-only queries or mutations.
        witness = witness_digest(clip["start"], clip["frames"], clip["facts"][0]) if clip["facts"] else None
        require((witness is None) == (label == "rejected"), "unexpected synthetic fact")
        request = dict(fixture["QUERY"], seq=1)
        result = results[label] = []

        def evaluate(expected):
            observation, evidence, req = convert(project, clip, request, witness_pin=witness)
            decision = trace(observation, req, evidence)
            status = {"confirmed": "occurred", "game_rejected": "not_occurred",
                      "query_original": "insufficient", "readback_failed": "insufficient"}[expected]
            require(decision["replay"] is False and decision["reason"] == expected
                    and decision["status"] == status, (label, expected, decision))
            result.append([decision["status"], decision["reason"]])

        final = "game_rejected" if label == "rejected" else "confirmed"
        evaluate("query_original" if dropped else final)
        for index, reply in enumerate(data["queries"]):
            clip["queries"].append(dict(op=reply["op"], seq=1, after=release["number"], latestSeq=1,
                                        session=clip["start"]["session"], reply=reply))
            evaluate("readback_failed" if dropped and index == 0 else final)
        if witness is not None:
            checks[label] = witness_checks(project, clip, request, witness)
    return results, checks


def run(args):
    out = args.out
    require(not out.exists() and not out.is_relative_to(ROOT), "use a fresh external directory")
    require(args.language.name == "Nova.Language.dll", "expected installed Nova.Language.dll")
    files = [HERE / name for name in ("History.csproj", "Program.cs", "run.py")]
    files += [BRIDGE / "CommandHistory.cs", BRIDGE / "ApplicationHistory.cs", ROOT / "hosts/windows/application/Entry.cs",
              HERE.parent / "frames/test_frames.py"]
    files += [ROOT / "tools/qa_cli" / (name + ".py") for name in (
        "observe_request", "nova_observe", "agent_frames", "agent_outcome", "agent_pick", "agent_protocol")]
    inputs = {f.relative_to(ROOT).as_posix(): pin(f) for f in files}
    language = pin(args.language)
    out.mkdir(parents=True)
    (out / "tmp").mkdir()
    (out / "offline").mkdir()
    env = dict(os.environ, TMP=str(out / "tmp"), TEMP=str(out / "tmp"), TMPDIR=str(out / "tmp"),
               DOTNET_ROOT=str(args.dotnet.parent), DOTNET_CLI_HOME=str(out / "home"), DOTNET_NOLOGO="1",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_USE_MSBUILD_SERVER="0",
               DOTNET_GENERATE_ASPNET_CERTIFICATE="false", NUGET_PACKAGES=str(out / "nuget"),
               NUGET_HTTP_CACHE_PATH=str(out / "http"))

    def command(label, items, ok=True):
        cmd = list(map(str, [args.dotnet, *items]))
        (out / f"{label}.json").write_text(json.dumps(cmd, ensure_ascii=False), encoding="utf8")
        process = subprocess.run(cmd, cwd=out, env=env, capture_output=True, timeout=120)
        (out / f"{label}.stdout").write_bytes(process.stdout)
        (out / f"{label}.stderr").write_bytes(process.stderr)
        require((process.returncode == 0) == ok, f"unexpected exit {process.returncode} at {label}")
        return process.stdout

    version = command("version", ["--version"]).decode().strip()
    require(version.startswith("10."), "supply a .NET 10 SDK")
    blocked = []
    for profile in ("preview", "pack", "shipping", "disabled"):
        log = command(profile, ["build", HERE / "History.csproj", "-c", "Release", "-m:1",
                                "--disable-build-servers", "--artifacts-path", out / profile / "build",
                                "--output", out / profile / "app", "--source", out / "offline",
                                "-p:UseSharedCompilation=false", "-p:NuGetAudit=false",
                                "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                                f"-p:Language={args.language}", f"-p:Profile={profile}"], profile == "preview")
        if profile != "preview":
            require(b"CS1029" in log and b"Application history belongs" in log, "guard did not trigger")
            blocked.append(profile)
    require(pin(out / "preview/app/Nova.Language.dll") == language, "loaded wrong language library")
    evidence = command("evidence", [out / "preview/app/History.dll"])
    result = verify(json.loads(evidence), out)
    result["synthetic"], result["witnessChecks"] = interop(command, out)
    require(inputs == {f.relative_to(ROOT).as_posix(): pin(f) for f in files}, "input changed")
    report = dict(scope="CPU only", dotnet=version, inputs=inputs, language=language, blocked=blocked,
                  evidence=sha256(evidence).hexdigest(), **result)
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf8")
    return result | dict(blocked=blocked, report=pin(out / "report.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for option in ("dotnet", "language", "out"):
        parser.add_argument("--" + option, type=lambda path: Path(path).resolve(), required=True)
    print(json.dumps(run(parser.parse_args())))
