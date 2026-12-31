"""RFEDIT-01. Hold a read-only first frame, then archive it after clean shutdown.

Reserve Windows-CoreCLR, Windows-D3D12, device:gpu-10de-24c9 and device:gpu-01.
Use 'with display(build, pin, types, out) as live:' for a bounded live observation.
A receipt identifies a displayed frame. It never grants permission to edit.
"""
import argparse
from contextlib import contextmanager, ExitStack
import json
import os
from pathlib import Path
import shutil
import sys
from threading import Timer
import uuid

HERE = Path(__file__).resolve().parent
WINDOWS = HERE.parent / "load/windows"
sys.path.insert(0, str(WINDOWS))
try:
    import drive
    import inspect_frame as frame
finally:
    sys.path.pop(0)

TASK = "RFEDIT-01-LIVE"
require, digest, inventory = drive.require, drive.digest, drive.inventory
RECORDS = ("commands.jsonl", "events.jsonl", "saves.jsonl", "processes.jsonl", "stderr.log")
RECEIPT = ("device", "target", "targetGeneration", "epoch", "value", "textureGeneration",
           "submission", "present", "presented", "submitted", "presentQpc", "runtimeGeneration",
           "id", "applicationBuild", "languageBuild")


def proof_pin(proof):
    return frame.sha(json.dumps(proof, allow_nan=False, sort_keys=True, separators=(",", ":")).encode())


def host(build, pin):
    report = drive.package(build, pin)
    raw = (build / "inputs.json").read_bytes()
    require(frame.sha(raw) == report["buildId"], "changed host inputs")
    sealed = frame.decode(raw)
    require(all(sealed[k] == report[k] for k in ("inputs", "sdk", "types")), "host inputs mismatch")
    require(all(digest(drive.ROOT / p) == h for p, h in sealed["inputs"].items()), "stale host")
    return report


def _right(proof):
    require(proof["latest"] == proof["layout"] == 1 and proof["projectDigest"] == proof["sourceDigest"],
            "not the first active view")
    for local, x in (("16", 200), ("17", 680)):
        selected = frame.locate(proof, 1, x, 258)
        item = selected["address"]
        require(not selected["reasons"] and item and item["placements"] == [local, "4"]
                and item["node"] == "9" and item["component"] == "11" and item["field"] == "opacity"
                and item["layer"] == "default" and item["authored"] == item["runtime"] == 1
                and not item["override"]["supplied"], "expected two original unmasked swords")
    return selected


def _first(session):
    """Validate the actual OPEN receipt while the process is blocked awaiting its next command."""
    root = session.out
    commands = frame.rows(root, "commands")
    require(len(commands) == 1 and not frame.rows(root, "saves"), "advanced session")
    frame.match(commands[0], dict(seq=1, command="1 OPEN", processes=1), "open")
    groups = frame.events(root, session.session)
    require(list(groups) == [1] and [kind for kind, _ in groups[1]] == ["RF_GAME", "RF_FRAME", "RF_REPLY"],
            "expected just one presentation")
    game, shown, reply = (event for _, event in groups[1])
    frame.match(reply, dict(command="OPEN", ok=True, reason=None), "reply")
    files = frame.snapshot(session.work)
    revision = frame.digest(files)
    require(revision == drive.snapshot_id(session.files), "changed project")
    frame.match(game, dict(frame=1, inputFrame=0, inputLayout=0, layout=1, drawLayout=1,
                           clicks=0, clicked=0, hit=0, consumed=False, published=True,
                           sourceDigest=revision, error=None), "first frame")
    frame.match(shown, dict(command="OPEN", pid=session.proc.pid, frame=1, gameFrames=1, layout=1,
                            input=None, inputFrame=0, inputLayout=0, drawLayout=1, qpcFrequency=session.frequency,
                            applicationBuild=session.report["buildId"], languageBuild=session.report["languageBuildId"],
                            width=frame.WIDTH, height=frame.HEIGHT, staged=True, stageAttempted=True,
                            useCandidate=True, vendor=0x10de, adapter=0x24c9), "host")
    frame.verify_reads(files, "OPEN", game)
    frame.bursts(game, 1, 1, [frame.decode(files[frame.f.FX_PATH])["emitters"][0]] * 2)
    model = frame.projection(files)
    draws, instances = (frame.bindings(game[k], model, revision, 1, revision) for k in ("draws", "instances"))
    require(draws == instances, "different displayed and active bindings")
    frame.check_draws(shown["draws"], draws)
    image = frame.check_receipt(root, shown, draws, None, commands[0])
    require(session.images == {"1.rgba": image}, "changed first frame")
    row = {k: game[k] for k in ("session", "frame", "layout", "drawLayout", "inputFrame", "inputLayout",
                               "hit", "consumed", "clicked", "clicks", "published", "error", "bursts")}
    row.update(pid=shown["pid"], input=shown["input"], activeDigest=revision, projectDigest=revision,
               draws=draws, instances=instances, readback=image, receipt={k: shown[k] for k in RECEIPT})
    proof = dict(session=session.session, frames={1: row}, latest=1, timings=[],
                 projectDigest=revision, sourceDigest=revision, layout=1)
    _right(proof)
    return proof


class Display:
    """Only the owner of this context holds the actual process and its input pipe."""
    def __init__(self, session):
        self._session = session
        self.root = session.out
        self.project = session.work
        self._records = {n: digest(self.root / n) for n in RECORDS[:3]}
        self._ensure_open()
        self._pin = proof_pin(_first(session))

    def _ensure_open(self):
        s = self._session
        require(s is not None and s.proc.poll() is None and not s.proc.stdin.closed, "closed host")
        require(s.seq == s.frame == s.layout == s.shown == 1 and not s.saved and s.processes() == 1,
                "advanced session")

    @property
    def pin(self):
        return self._pin

    def observe(self):
        self._ensure_open()
        s = self._session
        require(all(digest(self.root / n) == h for n, h in self._records.items()), "changed host records")
        require(inventory(self.project) == s.files == inventory(self.root / "project"), "changed project")
        require(inventory(self.root / "app") == s.report["files"], "changed application")
        result = _first(s)
        require(proof_pin(result) == self.pin, "changed view")
        self._ensure_open()
        return result

    def recheck(self, proof):
        current = self.observe()
        require(proof_pin(proof) == self.pin, "stale proof")
        return current


@contextmanager
def _open(out, before, report):
    app, captures, tmp = (out / name for name in ("app", "readbacks", "temp"))
    captures.mkdir()
    tmp.mkdir()
    token = uuid.uuid4().hex
    system = os.environ["SystemRoot"]
    env = dict(SystemRoot=system, WINDIR=system, PATH=str(Path(system) / "System32"),
               NOVA_PREVIEW_ROOT=str(out / "work"), TEMP=str(tmp), TMP=str(tmp), DOTNET_CLI_HOME=str(tmp),
               USERPROFILE=str(tmp), APPDATA=str(tmp), LOCALAPPDATA=str(tmp),
               SystemDrive=Path(system).drive, ProgramData=os.environ["ProgramData"],
               DOTNET_ROOT=str(app / "dotnet"), DOTNET_ROOT_X64=str(app / "dotnet"),
               DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_EnableDiagnostics="0", DOTNET_NOLOGO="1")
    with ExitStack() as stack:
        errors = stack.enter_context((out / "stderr.log").open("xb"))
        proc = stack.enter_context(drive.launch([app / report["entry"], token], captures, env, errors))
        timer = Timer(180, proc.kill)
        timer.start()
        try:
            with drive.observed(proc, out) as processes:
                session = drive.Session(out, proc, token, before.copy(), stack, processes, report)
                session.command("OPEN", publish="open")
                try:
                    yield session
                finally:
                    if proc.poll() is None:
                        session.command("CLOSE")
                        proc.stdin.close()
                require(proc.wait(timeout=15) == 0 and not proc.stdout.read(), "unclean host shutdown")
                require(processes() == 1, "unexpected child process")
        finally:
            timer.cancel()
            if proc.poll() is None:
                proc.kill()


def verify(root, pin):
    """Recover the last displayed view from a closed recording, without acquiring a live context."""
    raw = (root / "summary.json").read_bytes()
    require(frame.sha(raw) == pin, "changed summary")
    summary = frame.decode(raw)
    frame.match(summary, dict(task=TASK, hostClosed=True, commands=2, saves=0, frames=1, clicks=0), "closed")
    require(summary["before"] == summary["after"], "changed project")
    proof = frame.inspect_trace(root, pin=pin)
    require(proof_pin(proof) == summary["livePin"], "archive differs from live view")
    opened, closed = frame.rows(root, "commands")
    require(opened["receivedQpc"] <= summary["observedQpc"] <= summary["recheckedQpc"] <= closed["sendQpc"],
            "observation outside display interval")
    _right(proof)
    return proof


@contextmanager
def display(build: Path, pin: str, types: Path, out: Path):
    require(os.name == "nt", "requires the reserved Windows host")
    build, types, out = build.resolve(strict=True), types.resolve(strict=True), out.resolve()
    require(not out.exists() and not any(out.is_relative_to(p) for p in (drive.ROOT, build, types.parent)),
            "use a new output directory outside sources, declarations and build")
    report = host(build, pin)
    scripts = [Path(__file__), Path(drive.__file__), Path(frame.__file__), Path(drive.fixture.__file__)]
    initial = {p: digest(p) for p in scripts}
    out.mkdir(parents=True)
    try:
        app, project = out / "app", out / "project"
        shutil.copytree(build / "app", app)
        require(inventory(app) == report["files"], "changed application")
        drive.project_a(project, types)
        before = inventory(project)
        shutil.copytree(project, out / "work")
        with _open(out, before, report) as s:
            live = Display(s)
            try:
                proof = live.observe()
                observed = s.now()
                yield live
                live.recheck(proof)
                rechecked = s.now()
            finally:
                live._session = None
        require(s.proc.returncode == 0 and s.seq == 2, "host did not close cleanly")
        require(inventory(out / "readbacks") == s.images, "changed images")
        require(inventory(project) == inventory(out / "work") == before, "changed project")
        require(inventory(app) == report["files"] and host(build, pin) == report, "changed application")
        require(all(digest(path) == h for path, h in initial.items()), "changed observer")
        source = drive.snapshot_id(before)
        summary = dict(task=TASK, driver=initial[Path(__file__)], build=pin, buildId=report["buildId"],
                       sdk=report["sdk"], types=report["types"], fixture=initial[Path(drive.fixture.__file__)],
                       scripts={p.relative_to(drive.ROOT).as_posix(): h for p, h in initial.items()},
                       records={n: digest(out / n) for n in RECORDS}, before=source, after=source,
                       pid=s.proc.pid, session=s.session, processes=1, qpcFrequency=s.frequency,
                       frames=s.frame, saves=s.saved, commands=s.seq, clicks=s.clicks, timings=s.timings,
                       readbacks=s.images, observedQpc=observed, recheckedQpc=rechecked,
                       hostClosed=True, livePin=live.pin)
        path = out / "summary.json"
        path.write_text(json.dumps(summary, indent=2) + "\n", "utf-8")
        verify(out, digest(path))
    except Exception as error:
        (out / "failure.json").write_text(json.dumps(dict(build=pin, error=str(error))) + "\n", "utf-8")
        raise


def run(build, pin, types, out):
    with display(build, pin, types, out) as live:
        proof = live.observe()
        live.recheck(proof)
    try:
        live.recheck(proof)
    except ValueError as error:
        require(str(error) == "closed host", "unexpected rejection")
    else:
        raise ValueError("closed host remained usable")
    return dict(out=str(live.root), pin=digest(live.root / "summary.json"), hostClosed=True,
                livePin=live.pin, source=proof["sourceDigest"], frame=proof["latest"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "types", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--pin", required=True, help="SHA-256 of RFLOAD-02 report.json")
    print(json.dumps(run(**vars(parser.parse_args()))))
