"""Issue a relocatable Agent kit and verify it against two opened preview workspaces."""
import argparse
from hashlib import file_digest
import json
from pathlib import Path
import shutil
import subprocess
import sys
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED


ROOT = Path(__file__).resolve().parents[4]
BUILDER = ROOT / "tools/qa_cli/install_agent.py"
PYTHON = [sys.executable, "-I", "-B", "-S", "-X", "utf8"]


def check(test, reason):
    if not test:
        raise AssertionError(reason)


def checksum(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): checksum(p) for p in root.rglob("*") if p.is_file()}


def archive(root, target):
    with ZipFile(target, mode="x") as stream:
        for name in sorted(inventory(root)):
            info = ZipInfo("NovaAgent/" + name, date_time=(1980, 1, 1, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            stream.writestr(info, (root / name).read_bytes(), compress_type=ZIP_DEFLATED, compresslevel=9)


def verify(sessions, authoring_pin, out):
    source = sessions / "RuntimeSDK/Authoring"
    check(not out.is_relative_to(ROOT) and not out.is_relative_to(sessions), "expected a new external directory")
    out.mkdir(parents=True)
    logs = out / "checks"
    logs.mkdir()
    before = inventory(source)
    cases = []

    def run(name, *args, error=None):
        command = [*PYTHON, *map(str, args)]
        child = subprocess.run(command, cwd=logs, timeout=60, capture_output=True)
        (logs / f"{name}.json").write_bytes(child.stdout)
        check(not child.stderr, (name, child.stderr))
        result = json.loads(child.stdout)
        check(child.returncode == (2 if error else 0) and result["ok"] == (not error), (name, result))
        if error:
            check(result["error"]["code"] == error, (name, result))
        cases.append(dict(name=name, exit=child.returncode, argv=command))
        return result

    kit, other = out / "NovaAgent", out / "rebuild"
    build = [BUILDER, "--authoring", source, "--authoring-pin", authoring_pin, "--out"]
    first = run("install", *build, kit)
    pin = first["installPin"]
    check(first["authoringPin"] == authoring_pin, first)
    check(run("rebuild", *build, other) == first and inventory(kit) == inventory(other), "non-reproducible build")
    check(run("verify", BUILDER, "--verify", kit, "--pin", pin, "--authoring-pin", authoring_pin) == first,
          "invalid inventory")
    archive_path = out / "NovaAgent.zip"
    archive(kit, archive_path)
    # The archive contains only the verified kit just written above.
    with ZipFile(archive_path) as stream:
        stream.extractall(out / "搬移 01")
    moved = out / "搬移 01/NovaAgent"
    entry = moved / "nova_agent.py"
    launch = [entry, "--install-pin", pin]
    check(run("doctor", *launch, "doctor") == first, "relocation changed the installation")
    seen = set()
    for game in ("Starfall", "Starport"):
        workspace = sessions / ("preview-" + game)
        index = run(game, *launch, "discover", "--project", workspace / "project")
        check(index["sdkId"] == authoring_pin and index["sessionPin"] == checksum(workspace / "session.json")
              and index["agentSDK"]["installPin"] == pin and index["mode"] == "offline", index)
        seen.add(index["namespace"])
    check(len(seen) == 2, "the two projects must be independent")

    wrong = "e" * 64
    invalid = "invalid_agent_sdk"
    run("wrong-pin", entry, "--install-pin", wrong, "doctor", error=invalid)
    run("wrong-authoring", BUILDER, "--authoring", source, "--authoring-pin", wrong,
        "--out", out / "rejected-authoring", error=invalid)
    run("existing-output", *build, kit, error=invalid)
    missing = out / "missing"
    shutil.copytree(moved, missing, ignore=shutil.ignore_patterns("agent_pick.py"))
    run("missing", missing / "nova_agent.py", "doctor", error=invalid)
    modified = out / "modified"
    shutil.copytree(moved, modified)
    (modified / "tools/qa_cli/agent_protocol.py").write_text("raise AssertionError()\n", encoding="utf-8")
    run("modified", modified / "nova_agent.py", "doctor", error=invalid)
    (other / "unexpected.py").write_bytes(b"# undeclared\n")
    run("extra", BUILDER, "--verify", other, "--pin", pin, error=invalid)
    broken = out / "missing-editor"
    shutil.copytree(source, broken, ignore=shutil.ignore_patterns("edit_transaction.py"))
    run("missing-editor", BUILDER, "--authoring", broken, "--authoring-pin", authoring_pin,
        "--out", out / "rejected-editor", error=invalid)
    check(not any((out / n).exists() for n in ("rejected-authoring", "rejected-editor")), "partial publication")
    foreign = out / "foreign"
    shutil.copytree(sessions / "preview-Starfall", foreign)
    record = foreign / "session.json"
    record.write_bytes(record.read_bytes().replace(authoring_pin.encode(), wrong.encode()))
    run("wrong-session", *launch, "discover", "--project", foreign / "project", error="authoring_mismatch")
    check(inventory(moved) == inventory(kit) and inventory(source) == before, "input or installed tree changed")
    summary = dict(sdk=first, archive=str(archive_path), sha256=checksum(archive_path), cases=cases)
    (out / "summary.json").write_bytes(json.dumps(summary, ensure_ascii=False, indent=2).encode() + b"\n")
    print(json.dumps(dict(ok=True, installPin=pin, cases=len(cases), archive=summary["archive"],
                          sha256=summary["sha256"])))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sessions", type=Path, required=True, help="RuntimeSDK + both preview-* workspaces")
    parser.add_argument("--authoring-pin", required=True, help="trusted SHA-256 of Authoring/authoring.json")
    parser.add_argument("--out", type=Path, required=True)
    options = parser.parse_args()
    verify(options.sessions.resolve(strict=True), options.authoring_pin, options.out.resolve())
